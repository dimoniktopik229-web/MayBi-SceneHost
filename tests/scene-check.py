"""Run MayBi.SceneHost.exe on small generated scenes and check the frames it sends.

The scenes are made here from scratch: no Wallpaper Engine assets, no Workshop files.
The base scene follows the synthetic fixtures of WPE Baker (MIT, see LICENSE-WPE-Baker-MIT.txt).
On Linux pass --wine; Vulkan then runs on any installed driver, a software one is enough.
"""
from __future__ import annotations

import argparse
import base64
import dataclasses
import json
import math
import os
import pathlib
import queue
import struct
import subprocess
import sys
import tempfile
import threading
import time

ROOT = pathlib.Path(__file__).resolve().parents[1]
WIDTH, HEIGHT, FPS = 128, 64, 30
# Colours of the four quarters of the base layer, as BGR.
RED, GREEN, BLUE, YELLOW = (0, 0, 255), (0, 255, 0), (255, 0, 0), (0, 255, 255)

VERTEX = """attribute vec3 a_Position;
attribute vec2 a_TexCoord;
uniform mat4 g_ModelViewProjectionMatrix;
varying vec2 v_TexCoord;
void main() {
    v_TexCoord = a_TexCoord;
    gl_Position = mul(g_ModelViewProjectionMatrix, vec4(a_Position, 1.0));
}
"""
FRAGMENT = """uniform float g_Time;
uniform float g_Alpha;
uniform sampler2D g_Texture0;
varying vec2 v_TexCoord;
void main() {
    vec2 p = v_TexCoord;
    vec3 c = p.y < 0.5
        ? (p.x < 0.5 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0))
        : (p.x < 0.5 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 1.0, 0.0));
    // A moving mark: two frames in a row are never the same.
    if (abs(p.x - fract(g_Time)) < 0.04 && abs(p.y - 0.5) < 0.1) c = vec3(1.0);
    gl_FragColor = vec4(c * g_Alpha, 1.0) * texSample2D(g_Texture0, p);
}
"""


# ---- scenes ---------------------------------------------------------------------------------------

def write_json(path: pathlib.Path, value: object) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2), encoding="utf-8")


def write_white_texture(path: pathlib.Path) -> None:
    header = b"TEXV0005\0TEXI0001\0" + struct.pack("<7I", 0, 2, 1, 1, 1, 1, 0)
    path.write_bytes(header + b"TEXB0001\0" + struct.pack("<5I", 1, 1, 1, 1, 4) + b"\xff" * 4)


def add_layer(root: pathlib.Path, scene: dict, name: str, size: tuple[int, int], origin: str,
              fragment: str = FRAGMENT, texture: str = "white", script: str = "") -> dict:
    layer = {"id": len(scene["objects"]) + 1, "name": name, "image": f"models/{name}.json",
             "origin": origin, "angles": "0 0 0", "scale": "1 1 1", "size": f"{size[0]} {size[1]}",
             "visible": True, "alpha": {"value": 1.0, "script": script} if script else 1.0}
    scene["objects"].append(layer)
    write_json(root / f"models/{name}.json",
               {"material": f"materials/{name}.json", "width": size[0], "height": size[1], "autosize": False})
    write_json(root / f"materials/{name}.json", {"passes": [{
        "shader": name, "textures": [texture], "blending": "normal", "cullmode": "nocull",
        "depthtest": "disabled", "depthwrite": "disabled"}]})
    (root / "shaders").mkdir(exist_ok=True)
    (root / f"shaders/{name}.vert").write_text(VERTEX, encoding="utf-8")
    (root / f"shaders/{name}.frag").write_text(fragment, encoding="utf-8")
    return layer


def new_scene(root: pathlib.Path, script: str = "", height: int = 128) -> dict:
    """One layer over the whole canvas, 256x128."""
    scene = {
        "camera": {"center": "0 0 0", "eye": "0 0 1", "up": "0 1 0"},
        "general": {"clearcolor": "0.125 0.25 0.5", "clearenabled": True, "cameraparallax": False,
                    "camerashake": False, "bloom": False, "ambientcolor": "1 1 1", "skylightcolor": "1 1 1",
                    "orthogonalprojection": {"width": 256, "height": height}},
        "objects": [],
    }
    add_layer(root, scene, "base", (256, height), f"128 {height // 2} 0", script=script)
    write_white_texture(root / "materials/white.tex")
    write_json(root / "project.json", {"title": root.name, "type": "scene", "file": "scene.json"})
    return scene


# ---- the program ----------------------------------------------------------------------------------

class Host:
    """Reads frames the way MayBi does: when nobody reads, the pipe fills up and the program waits."""

    def __init__(self, command: list[str], root: pathlib.Path, wine: bool, live: bool, *extra: str):
        def path(value: pathlib.Path) -> str:
            return "Z:" + str(value).replace("/", "\\") if wine else str(value)
        self.process = subprocess.Popen(
            [*command, "--scene", path(root / "scene.json"), "--assets", path(root), "--width", str(WIDTH),
             "--height", str(HEIGHT), "--fps", str(FPS), *(["--properties-stdin"] if live else []), *extra],
            stdin=subprocess.PIPE if live else subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            bufsize=0, env={**os.environ, "MAYBI_SCENE_LIVE": "1"} if live else None)
        self.errors: list[str] = []
        threading.Thread(target=self._read_errors, daemon=True).start()
        self.requests: queue.Queue = queue.Queue()
        self.frames: queue.Queue = queue.Queue()
        threading.Thread(target=self._read_frames, daemon=True).start()
        if live:
            self.send("{}")

    def _read_errors(self) -> None:
        for line in self.process.stderr:
            self.errors.append(line.decode("utf-8", "replace").rstrip())

    def _read_frames(self) -> None:
        size = WIDTH * HEIGHT * 4
        while self.requests.get():
            data = bytearray()
            while len(data) < size:
                part = self.process.stdout.read(size - len(data))
                if not part:
                    self.frames.put(None)
                    return
                data += part
            self.frames.put(bytes(data))

    def send(self, *lines: str) -> None:
        self.process.stdin.write("".join(line + "\n" for line in lines).encode())

    def expect_line(self, line: str) -> None:
        for _ in range(50):
            if line in self.errors:
                return
            time.sleep(0.1)
        raise AssertionError(f"the program did not say {line!r}")

    def frame(self, timeout: float = 10.0) -> bytes:
        """The next frame; MayBi gives up after the same 10 seconds."""
        self.requests.put(True)
        try:
            data = self.frames.get(timeout=timeout)
        except queue.Empty:
            raise AssertionError(f"no frame in {timeout:.0f} s") from None
        if data is None:
            raise AssertionError(f"the program ended with code {self.process.wait(10)}")
        return data

    def play(self, count: int) -> bytes:
        for _ in range(count):
            data = self.frame(45.0 if not self.started else 10.0)
            self.started = True
        return data

    started = False

    def close(self) -> None:
        self.process.kill()
        self.requests.put(False)
        self.process.wait(10)


def pixel(frame: bytes, x: float, y: float) -> tuple[int, int, int]:
    at = (int(y * HEIGHT) * WIDTH + int(x * WIDTH)) * 4
    return tuple(frame[at:at + 3])


def expect_base_layer(frame: bytes) -> None:
    got = [pixel(frame, x, y) for y in (0.2, 0.8) for x in (0.1, 0.9)]
    assert got == [RED, GREEN, BLUE, YELLOW], f"the base layer looks wrong: {got}"


# ---- checks ---------------------------------------------------------------------------------------

@dataclasses.dataclass
class Bench:
    command: list[str]
    wine: bool
    root: pathlib.Path

    def start(self, scene: dict, *extra: str, live: bool = False) -> Host:
        write_json(self.root / "scene.json", scene)
        self.host = Host(self.command, self.root, self.wine, live, *extra)
        return self.host

    host: Host | None = None


def check_moving_layer(bench: Bench) -> None:
    host = bench.start(new_scene(bench.root))
    first = host.play(1)
    last = host.play(29)
    expect_base_layer(last)
    assert first != last, "the picture does not move"


def check_two_layers(bench: Bench) -> None:
    scene = new_scene(bench.root)
    add_layer(bench.root, scene, "second", (64, 64), "128 64 0")
    expect_base_layer(bench.start(scene).play(30))


def check_missing_texture(bench: Bench) -> None:
    scene = new_scene(bench.root)
    add_layer(bench.root, scene, "second", (64, 64), "128 64 0", texture="not-there")
    expect_base_layer(bench.start(scene).play(30))


# One broken layer: the others must keep playing.

def check_broken_shader(bench: Bench) -> None:
    scene = new_scene(bench.root)
    add_layer(bench.root, scene, "second", (64, 64), "128 64 0", FRAGMENT.replace("vec3(1.0);", "vec3(nonsense);"))
    expect_base_layer(bench.start(scene).play(60))


def check_missing_model(bench: Bench) -> None:
    scene = new_scene(bench.root)
    add_layer(bench.root, scene, "second", (64, 64), "128 64 0")
    (bench.root / "models/second.json").unlink()
    expect_base_layer(bench.start(scene).play(60))


def check_missing_effect(bench: Bench) -> None:
    scene = new_scene(bench.root)
    layer = add_layer(bench.root, scene, "second", (64, 64), "128 64 0")
    layer["effects"] = [{"file": "effects/none/effect.json", "id": 5, "visible": True, "passes": []}]
    expect_base_layer(bench.start(scene).play(60))


def check_corrupt_texture(bench: Bench) -> None:
    scene = new_scene(bench.root)
    data = (bench.root / "materials/white.tex").read_bytes()
    for name, size in (("header", 40), ("pixels", len(data) - 2)):
        add_layer(bench.root, scene, name, (64, 64), "128 64 0", texture="cut-" + name)
        (bench.root / f"materials/cut-{name}.tex").write_bytes(data[:size])
    expect_base_layer(bench.start(scene).play(60))


def check_missing_sound(bench: Bench) -> None:
    scene = new_scene(bench.root)
    scene["objects"].append({"id": 9, "name": "sound", "sound": ["sounds/none.mp3"], "volume": 1.0,
                             "playbackmode": "loop", "visible": True, "startsilent": False, "origin": "0 0 0",
                             "angles": "0 0 0", "scale": "1 1 1"})
    expect_base_layer(bench.start(scene).play(60))


def check_script_that_throws(bench: Bench) -> None:
    host = bench.start(new_scene(bench.root, """
        let n = 0;
        export function update(value) { if (++n == 20) throw new Error('boom'); return 1.0; }"""))
    expect_base_layer(host.play(60))


def check_unsupported_script_call(bench: Bench) -> None:
    host = bench.start(new_scene(bench.root, """
        export function init(value) { fetch('https://example.com'); }
        export function update(value) { return 1.0; }"""))
    expect_base_layer(host.play(60))


def check_nothing_to_draw(bench: Bench) -> None:
    """MayBi shows the cover when the program ends, so an empty scene must end it."""
    scene = new_scene(bench.root)
    (bench.root / "shaders/base.frag").write_text("void main() { nonsense }", encoding="utf-8")
    host = bench.start(scene)
    try:
        host.play(1)
    except AssertionError as error:
        assert "ended with code 1" in str(error), str(error)
    else:
        raise AssertionError("an empty scene is shown instead of the cover")


def base_brightness(frame: bytes) -> float:
    """What the script of the base layer returned, 0..1."""
    return pixel(frame, 0.1, 0.2)[2] / 255


def check_clock_after_pause(bench: Bench) -> None:
    """MayBi pauses a wallpaper by not reading. The scene must not stay behind afterwards."""
    host = bench.start(new_scene(bench.root, """
        export function update(value) { return (Date.now() % 20000) / 20000; }"""))
    for label, pause in (("at the start", 0), ("after a pause", 6)):
        host.play(30)
        time.sleep(pause)
        late = (time.time() - base_brightness(host.play(30)) * 20) % 20
        late = min(late, 20 - late)
        assert late < 1.2, f"the scene clock is {late:.1f} s off {label}"


def check_local_time(bench: Bench) -> None:
    host = bench.start(new_scene(bench.root, """
        export function update(value) {
            const now = new Date(), hours = now.getHours() + now.getMinutes() / 60;
            const same = Math.abs(engine.timeOfDay * 24 - hours) < 0.1 && now.toLocaleTimeString().length > 0;
            return same ? (now.getHours() + 1) / 25 : 0;
        }"""))
    before = time.localtime().tm_hour
    shown = round(base_brightness(host.play(30)) * 25) - 1
    assert shown in (before, time.localtime().tm_hour), f"the scene shows {shown} h, the computer {before} h"


# A script out of control: it is stopped, frames keep coming.

def check_endless_script(bench: Bench) -> None:
    host = bench.start(new_scene(bench.root, """
        let n = 0;
        export function update(value) { if (++n == 10) for (;;) {} return 1.0; }"""))
    expect_base_layer(host.play(60))


def check_hungry_script(bench: Bench) -> None:
    host = bench.start(new_scene(bench.root, """
        const all = [];
        export function update(value) {
            for (let i = 0; i < 200; i++) all.push(new Array(20000).fill(i));
            return 1.0;
        }"""))
    expect_base_layer(host.play(60))


def check_recursive_script(bench: Bench) -> None:
    host = bench.start(new_scene(bench.root, """
        let n = 0;
        const deeper = value => 1 + deeper(value);
        export function update(value) { if (++n == 10) deeper(0); return 1.0; }"""))
    expect_base_layer(host.play(60))


# What MayBi sends while a scene plays.

def expect_brightness(host: Host, expected: float, what: str) -> None:
    # Frames already in the pipe are older than the line just sent.
    got = base_brightness(host.play(20))
    assert abs(got - expected) < 0.03, f"{what}: expected {expected:.2f}, got {got:.2f}"


def check_mouse_moves(bench: Bench) -> None:
    host = bench.start(new_scene(bench.root, """
        export function update(value) {
            return input.inWindow ? input.cursorWorldPosition.x / 256 : 0.1;
        }"""), live=True)
    expect_brightness(host, 0.1, "before the first mouse line")
    host.expect_line("MayBi live: mouse 1")
    host.send(*(f"mouse {step / 100} 0.5 1 0" for step in range(76)))
    expect_brightness(host, 0.75, "pointer at three quarters")
    host.send("mouse nonsense", "mouse 0.5 0.5 1 0", '{"speed": 2}')
    expect_brightness(host, 0.5, "pointer in the middle")
    host.expect_line("MayBi live: applied 1")
    host.send("mouse 0.5 0.5 0 0")
    expect_brightness(host, 0.1, "pointer on another display")


def check_mouse_on_cut_scene(bench: Bench) -> None:
    """A square scene on a wide display shows only its middle half."""
    host = bench.start(new_scene(bench.root, """
        export function update(value) { return input.cursorWorldPosition.y / 256; }""", height=256), live=True)
    host.play(5)
    host.send("mouse 0.5 0 1 0")
    expect_brightness(host, 0.75, "pointer at the top")


def check_mouse_click(bench: Bench) -> None:
    host = bench.start(new_scene(bench.root, """
        let shown = 0.25;
        export function cursorDown(event) { shown = 0.5; }
        export function cursorUp(event) { if (shown == 0.5) shown = 1.0; }
        export function update(value) { return shown; }"""), live=True)
    host.play(5)
    host.send("mouse 0.5 0.5 1 0", "mouse 0.5 0.5 1 1", "mouse 0.5 0.5 1 0")
    expect_brightness(host, 1.0, "a click shorter than a frame")


def sound(first: int, frames: int) -> str:
    """A loud 200 Hz tone, the same on the left and on the right."""
    values = [round(26000 * math.sin(2 * math.pi * 200 * (first + i) / 48000)) for i in range(frames)]
    return "audio " + base64.b64encode(b"".join(struct.pack("<hh", v, v) for v in values)).decode()


def expect_reaction_to_sound(host: Host) -> None:
    host.play(5)
    host.expect_line("MayBi live: audio 1")
    quiet = base_brightness(host.play(1))
    for step in range(60):
        host.send(sound(step * 1600, 1600))
        frame = host.play(1)
    loud = base_brightness(frame)
    host.play(60)
    after = base_brightness(host.play(1))
    assert quiet < 0.03 and loud > 0.1 and after < 0.03, f"quiet {quiet:.2f}, loud {loud:.2f}, after {after:.2f}"


def check_sound_in_script(bench: Bench) -> None:
    expect_reaction_to_sound(bench.start(new_scene(bench.root, """
        const audio = engine.registerAudioBuffers(16);
        export function update(value) { return Math.min(1, Math.max(...audio.average)); }"""), live=True))


def check_sound_in_shader(bench: Bench) -> None:
    scene = new_scene(bench.root)
    shader = FRAGMENT.replace("uniform float g_Alpha;", "uniform float g_Alpha;\nuniform float g_AudioSpectrum16Left[16];")
    shader = shader.replace("    gl_FragColor", """    float loud = 0.0;
    for (int i = 0; i < 16; i++) loud = max(loud, g_AudioSpectrum16Left[i]);
    c *= min(loud, 1.0);
    gl_FragColor""")
    (bench.root / "shaders/base.frag").write_text(shader, encoding="utf-8")
    expect_reaction_to_sound(bench.start(scene, live=True))


def check_sound_not_wanted(bench: Bench) -> None:
    host = bench.start(new_scene(bench.root), live=True)
    host.play(5)
    host.expect_line("MayBi live: audio 0")
    host.send(sound(0, 1600), "audio ???", "audio ")
    expect_base_layer(host.play(20))


def cover(red: int, green: int = 0, size: int = 256) -> str:
    return f"cover {size} {size} " + base64.b64encode(bytes((0, green, red, 255)) * (size * size)).decode()


def check_song(bench: Bench) -> None:
    host = bench.start(new_scene(bench.root, """
        let title = 0, state = 0, picture = 0;
        export function mediaPropertiesChanged(event) {
            title = event.title == 'Песня' && event.artist == 'Группа' && event.albumArtist == 'Все' ? 0.25 : 0;
        }
        export function mediaPlaybackChanged(event) { state = event.state == 1 ? 0.25 : 0; }
        export function mediaThumbnailChanged(event) {
            const main = event.primaryColor, text = event.textColor;
            picture = event.hasThumbnail && main.x > 0.9 && main.y < 0.1 && text.x > 0.9 && text.y > 0.9 ? 0.25 : 0;
        }
        export function update(value) { return 0.25 + title + state + picture; }"""), live=True)
    host.play(5)
    host.expect_line("MayBi live: media 1")
    expect_brightness(host, 0.25, "before any song")
    host.send('media {"state":"playing","title":"Песня","artist":"Группа","album":"","albumArtist":"Все"}')
    expect_brightness(host, 0.75, "a song without a cover")
    host.send(cover(255))
    expect_brightness(host, 1.0, "a red cover")
    host.send("media broken", "media [1]", "cover 9999 9999 AAAA", "cover 2 2 AAAA", "cover none")
    host.send('media {"state":"stopped"}')
    expect_brightness(host, 0.25, "the music stopped")


def check_cover_on_layer(bench: Bench) -> None:
    scene = new_scene(bench.root)
    material = json.loads((bench.root / "materials/base.json").read_text())
    material["passes"][0]["usertextures"] = [{"type": "system", "name": "$mediaThumbnail"}]
    write_json(bench.root / "materials/base.json", material)
    host = bench.start(scene, live=True)
    expect_base_layer(host.play(5))
    # More covers than the program keeps at once.
    for step in range(1, 8):
        host.send(cover(step * 32, size=64 + step))
        expect_brightness(host, step * 32 / 255, f"cover {step}")
    host.send("cover none")
    expect_base_layer(host.play(20))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=pathlib.Path, default=ROOT / "dist/SceneHost/MayBi.SceneHost.exe")
    parser.add_argument("--wine", help="run the program through this wine64")
    parser.add_argument("checks", nargs="*", help="names without check_, all by default")
    options = parser.parse_args()
    command = ([options.wine] if options.wine else []) + [str(options.host.resolve())]
    os.environ.setdefault("WINEDEBUG", "-all")
    if options.wine:
        # Not UTC, so that a scene showing UTC as local time is caught.
        os.environ["TZ"] = "Asia/Dushanbe"
        time.tzset()
        # The first start creates the Wine profile and is slow.
        subprocess.run([*command, "--help"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=300)
    checks = {name[6:].replace("_", "-"): function for name, function in globals().items()
              if name.startswith("check_")}
    failed = []
    for name in options.checks or checks:
        started = time.monotonic()
        with tempfile.TemporaryDirectory(prefix="scene-") as folder:
            bench = Bench(command, bool(options.wine), pathlib.Path(folder).resolve())
            try:
                checks[name](bench)
                print(f"ok      {name} ({time.monotonic() - started:.1f} s)", flush=True)
            except AssertionError as error:
                failed.append(name)
                print(f"FAILED  {name}: {error}", flush=True)
                for line in (bench.host.errors[:12] if bench.host else []):
                    print("        " + line[:300], flush=True)
            finally:
                if bench.host:
                    bench.host.close()
    if failed:
        print("Failed: " + ", ".join(failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
