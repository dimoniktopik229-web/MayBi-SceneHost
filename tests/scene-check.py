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
import zlib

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
    gl_Position = mul(vec4(a_Position, 1.0), g_ModelViewProjectionMatrix);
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
COLOUR = """uniform vec4 g_Color4;
uniform sampler2D g_Texture0;
varying vec2 v_TexCoord;
void main() { gl_FragColor = g_Color4 * texSample2D(g_Texture0, v_TexCoord); }
"""
KEEP = """uniform sampler2D g_Texture0; // {"hidden":true}
varying vec2 v_TexCoord;
void main() { gl_FragColor = texSample2D(g_Texture0, v_TexCoord); }
"""
PASSTHROUGH_VERTEX = VERTEX.replace("void main() {", """uniform mat4 g_EffectModelViewProjectionMatrix;
varying vec4 v_Place;
void main() {
    v_Place = mul(vec4(a_Position, 1.0), g_EffectModelViewProjectionMatrix);""")
PASSTHROUGH = """// [COMBO] {"combo":"BLENDMODE","type":"imageblending","default":0}
uniform vec4 g_Color4;
uniform sampler2D g_Texture0; // {"hidden":true}
#if BLENDMODE
uniform sampler2D g_Texture1; // {"hidden":true,"default":"_rt_FullFrameBuffer"}
#endif
varying vec2 v_TexCoord;
varying vec4 v_Place;
void main() {
    vec4 c = texSample2D(g_Texture0, v_TexCoord) * g_Color4;
#if BLENDMODE
    c.rgb *= texSample2D(g_Texture1, v_Place.xy / v_Place.w * vec2(0.5, -0.5) + 0.5).rgb;
#endif
    gl_FragColor = c;
}
"""
# A font made for these checks. An em is 1000 units; H is a box as wide as an em from the base line to 800,
# p is half as wide, from -200 to 300. Lines are one em apart.
FONT = zlib.decompress(base64.b64decode(
    "eNqFUTEvBEEU/mZnHc6FExQSxUo4Com4QjYhIYdEIZGgZ3PWXbFrL7hkdUqhkWj8AKVCKQr1JXqJQpAoVKJYnVjf7C6XI+JNZt77"
    "vjfv5Zs3EADS2IOEsbg8mp/D0zkghsmuFV2rMm0/DhGfEC+UnN2NvuuZK+JX4nzZttazuUOT8Rn3eJlEc1oOMn7iHii7O37bBSOI"
    "fR5Zxyta6EWGWOXTruVXkOKCaCE2Ni3Xfu3oOgC0AeKVire9Q100zVd5KK3cE2L2drVj8g1SPqvszfEp6j405bM0GEhoiI010gip"
    "M77PU6DR9IjRE4/vyrpJ7UUcoYk3/rE9NHafoin1Ri7RYKD2o8SIlYmg7hMN6vXdPEXkdZjRb7Uwp7FqHhUjF4ZRhyQOH8PL8Pj+"
    "7tcLwbn3ItEWTYi9xzr7O1X8/qD40BSBGFF8D3kR1ETwkfmaz3jSUUSavqbUTER1eiuZFJXFsYZ2ZAuev2SXqo61hQI8+FiCjRKq"
    "cGBhK/7Xv+0TXhpZgQ=="))
PUPPET_VERTEX = """uniform mat4 g_ModelViewProjectionMatrix;
attribute vec3 a_Position;
attribute vec2 a_TexCoord;
varying vec2 v_TexCoord;
#if SKINNING
uniform mat4x3 g_Bones[BONECOUNT];
attribute uvec4 a_BlendIndices;
attribute vec4 a_BlendWeights;
#endif
void main() {
    vec3 place = a_Position;
#if SKINNING
    place = mul(vec4(a_Position, 1.0), g_Bones[a_BlendIndices.x] * a_BlendWeights.x);
#endif
    v_TexCoord = a_TexCoord;
    gl_Position = mul(vec4(place, 1.0), g_ModelViewProjectionMatrix);
}
"""


# ---- scenes ---------------------------------------------------------------------------------------

def write_json(path: pathlib.Path, value: object) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2), encoding="utf-8")


def write_white_texture(path: pathlib.Path) -> None:
    header = b"TEXV0005\0TEXI0001\0" + struct.pack("<7I", 0, 2, 1, 1, 1, 1, 0)
    path.write_bytes(header + b"TEXB0001\0" + struct.pack("<5I", 1, 1, 1, 1, 4) + b"\xff" * 4)


def write_strip_texture(path: pathlib.Path) -> None:
    """Three white pictures side by side in 64x4, each a third wide."""
    header = b"TEXV0005\0TEXI0001\0" + struct.pack("<7I", 0, 2 | 4, 64, 4, 64, 4, 0)
    frames = b"".join(struct.pack("<I7f", 0, 0.1, i * 64 / 3, 0, 64 / 3, 0, 0, 4) for i in range(3))
    path.write_bytes(header + b"TEXB0001\0" + struct.pack("<5I", 1, 1, 64, 4, 1024) + b"\xff" * 1024 +
                     b"TEXS0002\0" + struct.pack("<I", 3) + frames)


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


@dataclasses.dataclass
class Clip:
    """A puppet animation at 30 frames a second. `x` moves each bone, `order` is its place in the pile."""
    id: int
    x: list[list[float]]
    order: list[list[float]] | None = None


def add_puppet(root: pathlib.Path, scene: dict, colours: list[str], rest: list[float], clips: list[Clip],
               playing: list[dict], origin: str = "128 64 0", newest: bool = False) -> None:
    """A puppet of 64x64 squares, each on its own bone that rests at x. `newest` writes MDLV 26 with MDLA 7."""
    def text(value: str) -> bytes:
        return value.encode() + b"\0"

    def block(tag: str, body: bytes) -> bytes:
        return text(tag) + struct.pack("<I", len(model) + len(tag) + 5 + len(body)) + body

    vertices, indices, parts = b"", b"", b""
    for bone, x in enumerate(rest):
        for corner in ((-32, -32), (32, -32), (32, 32), (-32, 32)):
            vertices += struct.pack("<3f4I4f2f", x + corner[0], corner[1], 0, bone, 0, 0, 0, 1, 0, 0, 0,
                                    (bone + 0.5) / len(rest), 0.5)
        indices += struct.pack("<6H", *(bone * 4 + i for i in (0, 1, 2, 0, 2, 3)))
        parts += struct.pack("<4I", bone, 0, bone * 6, 6)
    mesh = text("materials/puppet.json") + struct.pack("<I6fI", 0, -128, -64, 0, 128, 64, 0, 0x01800008)
    mesh += struct.pack("<I", len(vertices)) + vertices + struct.pack("<I", len(indices)) + indices
    mesh += b"\0\1" + struct.pack("<I", len(parts)) + parts + struct.pack("<I", 0)
    model = text("MDLV0026" if newest else "MDLV0023") + struct.pack("<3I", 1, 1, 1) + mesh
    if newest:
        model += struct.pack("<2I", 0, 0)  # model flags, mesh groups

    bones = b"".join(text(f"bone{i}") + struct.pack("<iII16f", 0, 0xffffffff, 64, 1, 0, 0, 0, 0, 1, 0, 0,
                                                    0, 0, 1, 0, x, 0, 0, 1) + text("{}")
                     for i, x in enumerate(rest))
    model += block("MDLS0004", struct.pack("<2H", len(rest), 0) + bones + struct.pack("<HB2I", 0, 0, 0, 0)
                   + b"\0\0\0")  # no pivots, bone indices or bone depths

    body = struct.pack("<I", len(clips))
    for number, clip in enumerate(clips):
        length = len(clip.x[0]) - 1
        body += struct.pack("<iI", clip.id, 0) + text(f"clip{clip.id}") + text("loop")
        body += struct.pack("<fiII", 30, length, 0, len(rest))
        for track in clip.x:
            body += struct.pack("<iI", 0, 36 * len(track))
            body += b"".join(struct.pack("<9f", x, 0, 0, 0, 0, 0, 1, 1, 1) for x in track)
        body += struct.pack("<I2B6fB", 0, 0, 0, -128, -64, 0, 128, 64, 0, clip.order is not None)
        for curve in clip.order or []:
            body += struct.pack(f"<2I{len(curve)}f", 0, 4 * len(curve), *curve)
        body += struct.pack("<I", 0)  # events
        if newest:
            body += struct.pack("<4I", 1, 2, 0, 4) + b"\1\2\3\4"  # an extension nobody knows
        elif number + 1 < len(clips):
            body += struct.pack("<I", 0)
    model += block("MDLA0007" if newest else "MDLA0006", body + (b"\0" * 12 if newest else b"")) + b"\0"
    (root / "models/puppet.mdl").write_bytes(model)

    pick = "".join(f"if (v_TexCoord.x * {len(rest)}.0 > {i}.0) c = vec3({colour}); "
                   for i, colour in enumerate(colours))
    layer = add_layer(root, scene, "puppet", (256, 128), origin, fragment=f"""varying vec2 v_TexCoord;
uniform sampler2D g_Texture0;
void main() {{ vec3 c = vec3(0.0); {pick} gl_FragColor = vec4(c, 1.0) * texSample2D(g_Texture0, v_TexCoord); }}
""")
    (root / "shaders/puppet.vert").write_text(PUPPET_VERTEX, encoding="utf-8")
    write_json(root / "models/puppet.json", {"material": "materials/puppet.json", "puppet": "models/puppet.mdl",
                                             "width": 256, "height": 128, "autosize": False})
    layer["animationlayers"] = [{"id": 100 + i, "rate": 1.0, "visible": True, "blend": 1.0, **one}
                                for i, one in enumerate(playing)]


def add_effect(root: pathlib.Path, layer: dict, visible: object = True, name: str = "keep") -> None:
    """An effect that hands its input on unchanged, and the engine's own last pass, which mixes a layer in."""
    for shader, vertex, fragment in ((f"effects/{name}", VERTEX, KEEP),
                                   ("util/effectpassthrough", PASSTHROUGH_VERTEX, PASSTHROUGH)):
        write_json(root / f"materials/{shader}.json", {"passes": [{
            "shader": shader, "textures": [None], "blending": "normal", "cullmode": "nocull",
            "depthtest": "disabled", "depthwrite": "disabled"}]})
        (root / f"shaders/{shader}.vert").parent.mkdir(parents=True, exist_ok=True)
        (root / f"shaders/{shader}.vert").write_text(vertex, encoding="utf-8")
        (root / f"shaders/{shader}.frag").write_text(fragment, encoding="utf-8")
    write_json(root / f"effects/{name}/effect.json",
               {"version": 1, "name": name, "passes": [{"material": f"materials/effects/{name}.json"}]})
    layer.setdefault("effects", []).append({"file": f"effects/{name}/effect.json", "id": 50, "visible": visible,
                                            "passes": [{"id": 51}]})


def add_text(root: pathlib.Path, scene: dict, text: str, pixels: float, origin: str, **more: object) -> dict:
    """Text in the font of the checks, an em `pixels` high in the scene."""
    (root / "fonts").mkdir(exist_ok=True)
    (root / "fonts/box.ttf").write_bytes(FONT)
    layer = {"id": len(scene["objects"]) + 1, "name": "text", "text": {"value": text}, "font": "fonts/box.ttf",
             "pointsize": pixels * 6 / 25, "origin": origin, "angles": "0 0 0", "scale": "1 1 1", "visible": True,
             "alpha": 1.0, "color": "1 1 1", "horizontalalign": "center", "verticalalign": "center", "padding": 0,
             "size": f"{pixels * len(text)} {pixels}", **more}
    scene["objects"].append(layer)
    return layer


def add_particles(root: pathlib.Path, scene: dict, emitter: dict, operators: tuple[dict, ...] = (),
                  texture: str = "white", **more: object) -> dict:
    """Black squares 16 wide that start around the middle of the canvas and live on."""
    write_json(root / "particles/dots.json", {
        "emitter": [{"id": 1, "name": "sphererandom", "directions": "1 0 0", "origin": "0 0 0", "distancemin": 0,
                     "distancemax": 0, "rate": 0, **emitter}],
        "initializer": [{"name": "lifetimerandom", "min": 100, "max": 100}],
        "operator": [{"name": "movement", "drag": 0, "gravity": "0 0 0"}, *operators],
        "renderer": [{"name": "sprite"}], "material": "materials/dots.json", "maxcount": 200, "starttime": 0})
    write_json(root / "materials/dots.json", {"passes": [{
        "shader": "genericparticle", "textures": [texture], "blending": "normal", "cullmode": "nocull",
        "depthtest": "disabled", "depthwrite": "disabled"}]})
    (root / "shaders/genericparticle.vert").write_text("""attribute vec3 a_Position;
varying vec4 v_Color;
void main() { v_Color = vec4(0.0, 0.0, 0.0, 1.0); gl_Position = vec4(a_Position, 1.0); }
""", encoding="utf-8")
    corners = "".join(f"""
    v.gl_Position = mul(vec4(IN[0].gl_Position.xyz + vec3({x}.0, {y}.0, 0.0), 1.0), g_ModelViewProjectionMatrix);
    v.v_Color = IN[0].v_Color;
    OUT.Append(v);""" for x in (-8, 8) for y in (-8, 8))
    (root / "shaders/genericparticle.geom").write_text(f"""uniform mat4 g_ModelViewProjectionMatrix;
in vec4 v_Color;
out vec4 v_Color;
[maxvertexcount(4)]
void main() {{
    PS_INPUT v;{corners}
}}
""", encoding="utf-8")
    # The engine tells the shader which part of the texture the pictures fill; all 64 pixels are right here.
    (root / "shaders/genericparticle.frag").write_text("""varying vec4 v_Color;
uniform vec4 g_Texture0Resolution;
uniform sampler2D g_Texture0;
void main() {
    gl_FragColor = g_Texture0Resolution.x > 1.0 && abs(g_Texture0Resolution.z - 64.0) > 0.5
        ? vec4(1.0, 1.0, 1.0, 1.0) : v_Color;
}
""", encoding="utf-8")
    layer = {"id": len(scene["objects"]) + 1, "name": "dots", "particle": "particles/dots.json",
             "origin": "128 64 0", "angles": "0 0 0", "scale": "1 1 1", "visible": True, **more}
    scene["objects"].append(layer)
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

    def __init__(self, command: list[str], root: pathlib.Path, wine: bool, live: bool, *extra: str,
                 env: dict[str, str] | None = None):
        def path(value: pathlib.Path) -> str:
            return "Z:" + str(value).replace("/", "\\") if wine else str(value)
        self.process = subprocess.Popen(
            [*command, "--scene", path(root / "scene.json"), "--assets", path(root), "--width", str(WIDTH),
             "--height", str(HEIGHT), "--fps", str(FPS), *(["--properties-stdin"] if live else []), *extra],
            stdin=subprocess.PIPE if live else subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            bufsize=0, env={**os.environ, **(env or {}), **({"MAYBI_SCENE_LIVE": "1"} if live else {})})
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
        self.last = data
        return data

    started = False
    last: bytes | None = None

    def close(self) -> None:
        self.process.kill()
        self.requests.put(False)
        self.process.wait(10)


def write_picture(path: pathlib.Path, frame: bytes) -> None:
    """A frame as PNG, to look at."""
    rows = b"".join(b"\0" + b"".join(bytes((frame[i + 2], frame[i + 1], frame[i])) for i in
                                     range(y * WIDTH * 4, (y + 1) * WIDTH * 4, 4)) for y in range(HEIGHT))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + b"".join(
        struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body)) for kind, body in
        ((b"IHDR", struct.pack(">2I5B", WIDTH, HEIGHT, 8, 2, 0, 0, 0)), (b"IDAT", zlib.compress(rows)), (b"IEND", b""))))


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

    def start(self, scene: dict, *extra: str, live: bool = False, env: dict[str, str] | None = None) -> Host:
        write_json(self.root / "scene.json", scene)
        self.host = Host(self.command, self.root, self.wine, live, *extra, env=env)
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


def leave_without_texture(root: pathlib.Path, name: str, **more: object) -> None:
    path = root / f"materials/{name}.json"
    material = json.loads(path.read_text())
    del material["passes"][0]["textures"]
    material["passes"][0].update(more)
    write_json(path, material)


def check_layer_without_texture(bench: Bench) -> None:
    """A shader reads a texture its material names none for: it gets zeros, and the scene plays on."""
    scene = new_scene(bench.root)
    add_layer(bench.root, scene, "second", (64, 64), "128 64 0", KEEP.replace(
        "= texSample2D(g_Texture0, v_TexCoord)", "= vec4(1.0) - texSample2D(g_Texture0, v_TexCoord)"))
    leave_without_texture(bench.root, "second")
    frame = bench.start(scene).play(30)
    expect_base_layer(frame)
    assert pixel(frame, 0.5, 0.5) == (255, 255, 255), f"it read {pixel(frame, 0.5, 0.5)} instead of zeros"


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


# The GPU says no: tests/gpu-faults.c stands between the program and the driver. Linux only.

def faulty_gpu(folder: pathlib.Path, **faults: int) -> dict[str, str]:
    subprocess.run(["cc", "-shared", "-fPIC", "-fvisibility=hidden", "-o", str(folder / "gpu-faults.so"),
                    str(ROOT / "tests/gpu-faults.c")], check=True)
    write_json(folder / "gpu-faults.json", {"file_format_version": "1.0.0", "layer": {
        "name": "VK_LAYER_MAYBI_faults", "type": "GLOBAL", "library_path": str(folder / "gpu-faults.so"),
        "api_version": "1.3.0", "implementation_version": "1", "description": "refuses calls"}})
    before = lambda name: os.environ[name] + ":" if os.environ.get(name) else ""
    return {"VK_LAYER_PATH": before("VK_LAYER_PATH") + str(folder),
            "VK_INSTANCE_LAYERS": before("VK_INSTANCE_LAYERS") + "VK_LAYER_MAYBI_faults",
            **{name: str(number) for name, number in faults.items()}}


def check_gpu_refuses_shader(bench: Bench) -> None:
    """The driver can't take the shader of the second layer: the first one plays on."""
    scene = new_scene(bench.root)
    add_layer(bench.root, scene, "second", (64, 64), "128 64 0")
    host = bench.start(scene, env=faulty_gpu(bench.root, FAIL_PIPELINE=2))
    expect_base_layer(host.play(30))
    host.expect_line("MayBi live: part of the scene has errors, the rest keeps playing")


def check_gpu_has_no_room(bench: Bench) -> None:
    """No video memory for one picture: its layer is clear, the others play on."""
    for fault in range(1, 12):
        scene = new_scene(bench.root)
        write_white_texture(bench.root / "materials/plain.tex")
        add_layer(bench.root, scene, "second", (64, 64), "128 64 0", texture="plain")
        host = bench.start(scene, env=faulty_gpu(bench.root, FAIL_IMAGE=fault))
        try:
            frame = host.play(10)
        except AssertionError:
            # An image of the program itself: nothing to play with, but a plain exit and not a crash.
            if host.process.poll() != 1:
                raise
            continue
        if any("no room on the GPU for texture plain" in line for line in host.errors):
            return expect_base_layer(frame)
        host.close()
    raise AssertionError("the picture of the second layer never met a full GPU")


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


def check_mouse_drag(bench: Bench) -> None:
    """A dragged layer keeps up with a pointer that jumps off it, and hears the button come up."""
    scene = new_scene(bench.root)
    plate = add_layer(bench.root, scene, "plate", (32, 32), "32 64 0", KEEP)
    plate["origin"] = {"value": "32 64 0", "script": """
        let held = false, x = 32;
        export function cursorDown(event) { held = true; }
        export function cursorMove(event) { if (held) x = event.worldPosition.x; }
        export function cursorUp(event) { held = false; }
        export function update(value) { value.x = x; return value; }"""}
    host = bench.start(scene, live=True)
    host.play(5)

    def expect_plate(x: float, what: str) -> None:
        frame = host.play(20)
        seen = [at for at in (0.125, 0.375, 0.625, 0.875) if pixel(frame, at, 0.39) == (255, 255, 255)]
        assert seen == [x], f"{what}: the plate is at {seen}, not {x}"
    expect_plate(0.125, "at first")
    host.send("mouse 0.125 0.5 1 1")
    host.play(20)
    host.send("mouse 0.625 0.5 1 1")
    expect_plate(0.625, "after a jump")
    host.send("mouse 0.625 0.5 1 0")
    host.play(20)
    host.send("mouse 0.875 0.5 1 0")
    expect_plate(0.625, "after the button came up")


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


def check_cover_only_layer(bench: Bench) -> None:
    """A layer made for the song's cover and nothing else, before, during and after the song."""
    scene = new_scene(bench.root)
    add_layer(bench.root, scene, "cover", (64, 64), "128 64 0", KEEP.replace(
        "gl_FragColor", "gl_FragColor.a = 1.0; gl_FragColor.rgb").replace("v_TexCoord);", "v_TexCoord).rgb;"))
    leave_without_texture(bench.root, "cover", usertextures=[{"type": "system", "name": "$mediaThumbnail"}])
    host = bench.start(scene, live=True)
    frame = host.play(5)
    expect_base_layer(frame)
    assert pixel(frame, 0.5, 0.5) == (0, 0, 0), f"before any song it shows {pixel(frame, 0.5, 0.5)}"
    host.send(cover(200))
    frame = host.play(30)
    assert pixel(frame, 0.5, 0.5) == (0, 0, 200), f"the cover looks like {pixel(frame, 0.5, 0.5)}"
    host.send("cover none")
    frame = host.play(30)
    expect_base_layer(frame)
    assert pixel(frame, 0.5, 0.5) == (0, 0, 0), f"after the song it shows {pixel(frame, 0.5, 0.5)}"


def check_blend_after_effect(bench: Bench) -> None:
    """A half dark layer that multiplies the picture under it darkens it by half, not to a quarter."""
    scene = new_scene(bench.root)
    layer = add_layer(bench.root, scene, "shade", (256, 128), "128 64 0", COLOUR)
    layer.update(color="0.5 0.5 0.5", colorBlendMode=2)
    add_effect(bench.root, layer)
    seen = pixel(bench.start(scene).play(10), 0.1, 0.2)
    assert abs(seen[2] - 128) < 6 and seen[:2] == (0, 0), f"half of red looks like {seen}"


def check_linked_layer_keeps_colour(bench: Bench) -> None:
    """A layer that shows another one gets its own colours, without what that one is mixed with."""
    scene = new_scene(bench.root)
    layer = add_layer(bench.root, scene, "shade", (64, 64), "32 96 0", COLOUR)
    layer.update(color="0.5 0.5 0.5", colorBlendMode=2)
    add_effect(bench.root, layer)
    add_layer(bench.root, scene, "copy", (64, 64), "224 96 0", KEEP, texture="_rt_imageLayerComposite_2_a")
    frame = bench.start(scene).play(10)
    mixed, copy = pixel(frame, 0.1, 0.3), pixel(frame, 0.9, 0.3)
    assert abs(mixed[2] - 128) < 6 and mixed[:2] == (0, 0), f"the layer itself looks like {mixed}"
    assert all(abs(channel - 128) < 6 for channel in copy), f"its copy looks like {copy}"


def check_text_mixed_in(bench: Bench) -> None:
    """Text that multiplies the picture under it, like an image does."""
    scene = new_scene(bench.root)
    add_effect(bench.root, {})  # writes the last pass that text shares with images
    add_text(bench.root, scene, "HH", 64, "64 96 0", color="0.5 0.5 0.5", colorBlendMode=2)
    seen = pixel(bench.start(scene).play(10), 0.25, 0.25)
    assert abs(seen[2] - 128) < 6 and seen[:2] == (0, 0), f"half of red looks like {seen}"


def black_box(frame: bytes) -> tuple[int, int, int, int]:
    """Left, top, right and bottom edge of everything black, in scene units from the lower left corner."""
    places = [divmod(at, WIDTH) for at in range(WIDTH * HEIGHT) if not any(frame[at * 4:at * 4 + 3])]
    assert places, "nothing black in the picture"
    rows, columns = zip(*places)
    return 2 * min(columns), 128 - 2 * min(rows), 2 * max(columns) + 2, 126 - 2 * max(rows)


def check_text_wraps(bench: Bench) -> None:
    """A long line goes on in the next row inside the width given for it, and rows past the limit are left out."""
    scene = new_scene(bench.root)
    for text, x in (("HH HH HH HH", 64), ("HHHHHH", 192)):
        add_text(bench.root, scene, text, 32, f"{x} 64 0", color="0 0 0", size="32 32", limitwidth=True, maxwidth=80,
                 limitrows=True, maxrows=3)
    frame = bench.start(scene).play(10)
    for x in (64, 192):
        seen = ["#" if pixel(frame, x / 256, (y + 0.5) / HEIGHT) == (0, 0, 0) else "." for y in range(HEIGHT)]
        rows = "".join(seen).replace(".", " ").split()
        assert len(rows) == 3, f"the text at {x} has {len(rows)} rows"
    left, top, right, bottom = black_box(frame)
    assert left >= 24 and right <= 232, f"the text runs from {left} to {right}"


def check_text_carries_layer(bench: Bench) -> None:
    """A layer tied to text stands at the place of the text, whichever edge of the text is at that place."""
    scene = new_scene(bench.root)
    text = add_text(bench.root, scene, "HHH", 32, "160 96 0", horizontalalign="right", verticalalign="top")
    add_layer(bench.root, scene, "tied", (32, 32), "0 -64 0", COLOUR)["parent"] = text["id"]
    scene["objects"][-1]["color"] = "0 0 0"
    seen = black_box(bench.start(scene).play(10))
    assert seen == (144, 48, 176, 16), f"the layer stands at {seen}"


def check_text_same_height(bench: Bench) -> None:
    """Text drawn at once and text with an effect stand equally high, by any edge."""
    for edge in ("top", "center", "bottom"):
        scene = new_scene(bench.root)
        for x in (64, 192):
            text = add_text(bench.root, scene, "H", 40, f"{x} 64 0", color="0 0 0", verticalalign=edge, size="40 40")
        add_effect(bench.root, text)
        frame = bench.start(scene).play(10)
        seen = [[y for y in range(HEIGHT) if pixel(frame, x / 256, (y + 0.5) / HEIGHT) == (0, 0, 0)]
                for x in (64, 192)]
        bench.host.close()
        assert seen[0] == seen[1], f"by the {edge} edge the rows are {seen}"


def check_text_keeps_picture_behind(bench: Bench) -> None:
    """An effect on text gets the picture behind the text the right way up."""
    scene = new_scene(bench.root)
    text = add_text(bench.root, scene, "p", 32, "128 64 0", color="0 0 0", size="128 96")
    add_effect(bench.root, text)
    (bench.root / "shaders/effects/keep.frag").write_text(
        KEEP.replace("texSample2D(g_Texture0, v_TexCoord)", "vec4(texSample2D(g_Texture0, v_TexCoord).rgb, 1.0)"),
        encoding="utf-8")
    frame = bench.start(scene).play(10)
    got = [pixel(frame, x, y) for y in (0.2, 0.49, 0.51, 0.8) for x in (0.42, 0.65)]
    assert got == [RED, GREEN] * 2 + [BLUE, YELLOW] * 2, f"the picture behind the text looks wrong: {got}"


def check_particles_picture_strip(bench: Bench) -> None:
    """Particles whose texture holds pictures of a broken width, 21 and a third."""
    scene = new_scene(bench.root)
    write_strip_texture(bench.root / "materials/strip.tex")
    add_particles(bench.root, scene, {"instantaneous": 1}, texture="strip")
    seen = black_box(bench.start(scene).play(5))
    assert seen == (120, 72, 136, 56), f"the particle stands at {seen}"


def check_particles_too_many(bench: Bench) -> None:
    """A system that asks for four billion particles at once gets as many as it may have."""
    scene = new_scene(bench.root)
    add_particles(bench.root, scene, {"instantaneous": 4294967295})
    seen = black_box(bench.start(scene).play(5))
    assert seen == (120, 72, 136, 56), f"the particles stand at {seen}"


# The left half red, the right half blue: half clear in the still pictures, red at first in the moving ones,
# which change after 0.3 s and start over after 0.7 s more.
PICTURES = {
    "webp": (35, (
        "UklGRiYAAABXRUJQVlA4TBkAAAAvD8ABEA8Q+z//D/yPCmLBZP7SnSlE9D90AA==")),
    "webp-photo": (35, (
        "UklGRoAAAABXRUJQVlA4WAoAAAAQAAAAHwAADwAAQUxQSBQAAAABD/DA/4iIIBBI8pceYIGI/gf1AlZQOCBGAAAA"
        "kAMAnQEqIAAQAADAEiWgAnTKEcDeAfgB+wH9A5ALsB+wAFMPAAD++iGX/3czR/sa3/9aGHUFTuH/h93MKSNGQrF6"
        "xGfQAA==")),
    "webp-moving": (35, (
        "UklGRoQAAABXRUJQVlA4WAoAAAACAAAADwAABwAAQU5JTQYAAAAAAAAAAABBTk1GKAAAAAAAAAAAAA8AAAcAACwB"
        "AAJWUDhMDwAAAC8PwAEABxD9j/4HIqL/AQBBTk1GKAAAAAQAAAAAAAcAAAcAALwCAABWUDhMDwAAAC8HwAEABxDR"
        "//4HIqL/AQA=")),
    "gif-moving": (25, (
        "R0lGODlhEAAIAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQAHgAAACwAAAAAEAAIAAAIFQAB"
        "CBxIsKDBgwgTKlzIsKHDhwgDAgAh+QQBRgACACwIAAAACAAIAIH/AAAAAP8AAAAAAAAIDwADCBxIsKDBgwgTKkwY"
        "EAA7")),
}


def picture_scene(bench: Bench, name: str, size: tuple[int, int] = (16, 8), kind: int | None = None) -> dict:
    """The whole canvas shows a texture that holds a picture file as it was imported."""
    declared, text = PICTURES[name]
    body = base64.b64decode(text)
    header = b"TEXV0005\0TEXI0001\0" + struct.pack("<7I", 0, 2, *size, *size, 0)
    scene = new_scene(bench.root)
    (bench.root / "materials/picture.tex").write_bytes(
        header + b"TEXB0003\0" + struct.pack("<2i", 1, declared if kind is None else kind) +
        struct.pack("<6I", 1, *size, 0, 0, len(body)) + body)
    add_layer(bench.root, scene, "picture", (256, 128), "128 64 0", fragment=KEEP, texture="picture")
    material = json.loads((bench.root / "materials/picture.json").read_text())
    material["passes"][0]["blending"] = "translucent"
    write_json(bench.root / "materials/picture.json", material)
    return scene


def near(got: tuple[int, int, int], expected: tuple[int, int, int]) -> bool:
    return all(abs(a - b) <= 12 for a, b in zip(got, expected))


def check_webp_picture(bench: Bench) -> None:
    """Half clear blue lets half of the layer behind through."""
    for name, size in (("webp", (16, 8)), ("webp-photo", (32, 16))):
        frame = bench.start(picture_scene(bench, name, size)).play(5)
        got = [pixel(frame, x, y) for x in (0.2, 0.8) for y in (0.2, 0.8)]
        expected = [RED, RED, (128, 128, 0), (128, 128, 128)]
        assert all(map(near, got, expected)), f"{name} looks wrong: {got}"
        bench.host.close()


def check_webp_without_kind(bench: Bench) -> None:
    """The texture does not say what it holds."""
    frame = bench.start(picture_scene(bench, "webp", kind=-1)).play(5)
    assert near(pixel(frame, 0.2, 0.8), RED), f"the picture looks wrong: {pixel(frame, 0.2, 0.8)}"


def expect_moving_picture(bench: Bench, name: str) -> None:
    host = bench.start(picture_scene(bench, name))
    seen = [pixel(host.play(FPS // 10), 0.8, 0.8) for _ in range(20)]
    blue = [near(colour, BLUE) for colour in seen]
    assert all(near(colour, RED) or near(colour, BLUE) for colour in seen), f"wrong colours: {seen}"
    assert blue[:10] == blue[10:] and 6 <= sum(blue[:10]) <= 8 and not blue[0], f"the picture moves wrongly: {blue}"


def check_gif_moves(bench: Bench) -> None:
    expect_moving_picture(bench, "gif-moving")


def check_webp_moves(bench: Bench) -> None:
    expect_moving_picture(bench, "webp-moving")


def check_particles_moving_picture(bench: Bench) -> None:
    """A particle whose picture is a GIF shows the whole picture."""
    scene = picture_scene(bench, "gif-moving")
    scene["objects"].pop()
    add_particles(bench.root, scene, {"instantaneous": 1}, texture="picture")
    # Three numbers tell the shader how to cut a texture into pictures: width, height and how many.
    (bench.root / "shaders/genericparticle.frag").write_text("""varying vec4 v_Color;
uniform vec4 g_RenderVar1;
void main() { gl_FragColor = vec4(abs(g_RenderVar1.xyz - vec3(1.0, 1.0, 1.0)), 1.0); }
""", encoding="utf-8")
    seen = black_box(bench.start(scene).play(5))
    assert seen == (120, 72, 136, 56), f"the particle stands at {seen}"


DIMMED = """uniform sampler2D g_Texture0; // {"hidden":true}
uniform float u_Power; // {"material":"strength","default":1.0}
varying vec2 v_TexCoord;
void main() { gl_FragColor = vec4(texSample2D(g_Texture0, v_TexCoord).rgb * u_Power, 1.0); }
"""


def dimmed_scene(bench: Bench, *values: dict) -> dict:
    """White plates from left to right, each with an effect that dims it by these values."""
    scene = new_scene(bench.root)
    for number, one in enumerate(values):
        layer = add_layer(bench.root, scene, f"plate{number}", (64, 64), f"{32 + 96 * number} 96 0", KEEP)
        add_effect(bench.root, layer, name="dim")
        layer["effects"][0]["passes"][0]["constantshadervalues"] = one
    (bench.root / "shaders/effects/dim.frag").write_text(DIMMED, encoding="utf-8")
    return scene


def check_effect_value_spelling(bench: Bench) -> None:
    """An effect gets its value also when the scene spells the name with other capitals; the exact name wins."""
    frame = bench.start(dimmed_scene(bench, {"Strength": 0.5}, {"STRENGTH": 1.0, "strength": 0.5})).play(10)
    seen = [pixel(frame, x, 0.1) for x in (0.05, 0.42)]
    assert all(abs(channel - 128) < 6 for one in seen for channel in one), f"half of white looks like {seen}"


def check_effect_value_and_setting(bench: Bench) -> None:
    """A setting of the wallpaper leaves alone an effect that has its own value under the same name."""
    host = bench.start(dimmed_scene(bench, {"strength": 0.5}), live=True)
    host.play(5)
    host.send('{"strength": 0.0}')
    seen = pixel(host.play(20), 0.05, 0.1)
    assert all(abs(channel - 128) < 6 for channel in seen), f"half of white looks like {seen}"


def check_effect_value_left_empty(bench: Bench) -> None:
    """An effect with an empty value reads zero there, and the scene plays on."""
    scene = dimmed_scene(bench, {"strength": []})
    seen = pixel(bench.start(scene).play(10), 0.1, 0.2)
    assert seen == (0, 0, 0), f"with a strength of nothing the layer looks like {seen}"


def check_combo_in_formula(bench: Bench) -> None:
    """A shader may count with a switch that is off because another one is off."""
    scene = new_scene(bench.root)
    (bench.root / "shaders/base.frag").write_text(
        '// [COMBO] {"combo":"MAIN","default":0}\n'
        '// [COMBO] {"combo":"EXTRA","default":0,"require":{"MAIN":1}}\n' +
        FRAGMENT.replace("c * g_Alpha", "c * g_Alpha * (1.0 - float(EXTRA))"), encoding="utf-8")
    expect_base_layer(bench.start(scene).play(10))


def check_layers_come_and_go(bench: Bench) -> None:
    """A script makes a layer, spoils it, destroys it and makes the next one, which is as good as new."""
    scene = new_scene(bench.root, """
        let layer = null, n = 0;
        export function update(value) {
            if (layer) { layer.alpha = 0; layer.scale = new Vec3(3, 3, 3); thisScene.destroyLayer(layer); }
            const x = 32 + 96 * (n++ % 3);
            layer = thisScene.createLayer({ image: 'models/plate.json', origin: new Vec3(x, 96, 0) });
            return value;
        }""")
    add_layer(bench.root, scene, "plate", (32, 32), "32 32 0", KEEP)
    host = bench.start(scene)
    for number in range(60):
        frame = host.play(1)
        seen = [all(channel > 250 for channel in pixel(frame, x, 0.25)) for x in (0.125, 0.5, 0.875)]
        assert seen == [number % 3 == place for place in range(3)], f"frame {number} shows plates at {seen}"


def check_particles_from_script(bench: Bench) -> None:
    """A script lets out particles of a system that gives none by itself."""
    scene = new_scene(bench.root)
    add_particles(bench.root, scene, {}, visible={"value": True, "script": """'use strict';
let done = false;
export function update(value) {
    if (!done && engine.runtime > 0.5) { done = true; thisLayer.emitParticles(1); }
    return value;
}"""})
    host = bench.start(scene)
    assert (0, 0, 0) != pixel(host.play(5), 0.5, 0.5), "a particle came too early"
    seen = black_box(host.play(25))
    assert seen == (120, 72, 136, 56), f"the particle stands at {seen}"


def check_particles_other_way(bench: Bench) -> None:
    """Particles spread also when the distance is written with a minus."""
    scene = new_scene(bench.root)
    add_particles(bench.root, scene, {"instantaneous": 100, "directions": "1 1 0", "distancemax": -48})
    left, top, right, bottom = black_box(bench.start(scene).play(5))
    assert left < 96 and right > 160 and top > 88 and bottom < 40, f"they fill {(left, top, right, bottom)}"


def check_particles_pulled(bench: Bench) -> None:
    """The pull of a point fades out towards its limit, and the particle does not shoot past the point."""
    scene = new_scene(bench.root)
    add_particles(bench.root, scene, {"instantaneous": 1, "origin": "96 0 0"},
                  ({"name": "controlpointattract", "controlpoint": 0, "scale": 2000, "threshold": 100},),
                  )
    left, _, right, _ = black_box(bench.start(scene).play(15))
    assert 190 <= left < 214 and right - left == 16, f"after half a second the particle is at {left}"


def check_effect_switched_off(bench: Bench) -> None:
    """A layer placed by its lower edge stays there while a script keeps its only effect off."""
    scene = new_scene(bench.root)
    layer = add_layer(bench.root, scene, "plate", (64, 32), "128 32 0", COLOUR)
    layer["alignment"] = "bottom"
    # The engine knows the name of this effect and lets it draw straight into the picture.
    add_effect(bench.root, layer, {"value": True, "script": "'use strict';\nexport function update() { return "
                                   "engine.runtime % 1 < 0.5; }"}, name="tint")
    host = bench.start(scene)
    for number in range(45):
        seen = [pixel(host.play(1), 0.6, y) for y in (0.4, 0.55, 0.7, 0.8)]
        assert seen == [GREEN, WHITE, WHITE, YELLOW], f"in frame {number} the layer stands wrong: {seen}"


def check_half_clear_in_group(bench: Bench) -> None:
    """A half clear layer inside a group covers half of what is behind it, as it does on its own."""
    scene = new_scene(bench.root)
    group = add_layer(bench.root, scene, "group", (128, 128), "64 64 0", KEEP, texture="_rt_FullFrameBuffer")
    (bench.root / "models/util").mkdir()
    write_json(bench.root / "models/util/composelayer.json", {
        "material": "materials/group.json", "width": 128, "height": 128, "passthrough": True})
    # The group first copies the picture under it, wherever it stands, into the whole of its own target.
    (bench.root / "shaders/group.vert").write_text(VERTEX.replace("void main() {", """varying vec4 v_Place;
void main() {
    v_Place = mul(vec4(a_Position, 1.0), g_ModelViewProjectionMatrix);""").replace(
        "gl_Position = mul(vec4(a_Position, 1.0), g_ModelViewProjectionMatrix);",
        "gl_Position = vec4(a_TexCoord * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0);"), encoding="utf-8")
    (bench.root / "shaders/group.frag").write_text(PASSTHROUGH.replace(
        "texSample2D(g_Texture0, v_TexCoord)",
        "texSample2D(g_Texture0, v_Place.xy / v_Place.w * vec2(0.5, -0.5) + 0.5)"), encoding="utf-8")
    group.update(image="models/util/composelayer.json", copybackground=True)
    add_effect(bench.root, group)
    child = add_layer(bench.root, scene, "glass", (64, 64), "0 0 0", COLOUR)
    child.update(color="0 0 0", alpha=0.5, parent=group["id"])
    write_json(bench.root / "materials/glass.json", {"passes": [{
        "shader": "glass", "textures": ["white"], "blending": "translucent", "cullmode": "nocull",
        "depthtest": "disabled", "depthwrite": "disabled"}]})
    write_json(bench.root / "materials/group.json", {"passes": [{
        "shader": "group", "textures": ["_rt_FullFrameBuffer"], "blending": "translucent", "cullmode": "nocull",
        "depthtest": "disabled", "depthwrite": "disabled"}]})
    frame = bench.start(scene).play(10)
    assert pixel(frame, 0.05, 0.1) == RED, f"the group itself looks like {pixel(frame, 0.05, 0.1)}"
    seen = pixel(frame, 0.2, 0.3)
    assert abs(seen[2] - 128) < 6 and seen[:2] == (0, 0), f"red under half clear black looks like {seen}"


def space(bench: Bench, *sheets: tuple[str, str, float, str], **general: object) -> dict:
    """Square sheets seen in perspective, straight from the front and all over the middle of the picture. A sheet has
    a name, a colour, how near it is and how it mixes: "solid" hides what is behind it, "glass" lets half through."""
    scene = new_scene(bench.root)
    scene["objects"].clear()
    scene["camera"] = {"center": "0 0 0", "eye": "0 0 10", "up": "0 1 0"}
    scene["general"].update(orthogonalprojection=None, fov=50, nearz=0.1, farz=100, clearcolor="0 0 0", **general)
    for name, colour, near_by, kind in sheets:
        add_layer(bench.root, scene, name, (8, 8), f"0 0 {near_by}",
                  f"void main() {{ gl_FragColor = vec4({colour}, {1.0 if kind == 'solid' else 0.5}); }}\n")
        material = json.loads((bench.root / f"materials/{name}.json").read_text())
        material["passes"][0].update(depthtest="enabled", depthwrite="enabled" if kind == "solid" else "disabled",
                                     blending="normal" if kind == "solid" else "translucent")
        write_json(bench.root / f"materials/{name}.json", material)
    return scene


def expect_middle(frame: bytes, expected: tuple[int, int, int], what: str) -> None:
    assert near(pixel(frame, 0.5, 0.5), expected), f"{what} looks like {pixel(frame, 0.5, 0.5)}, not {expected}"


def check_space_glass_over_glass(bench: Bench) -> None:
    """Of two half clear sheets the near one lies on top, whichever the scene names first."""
    for names in (("near", "far"), ("far", "near")):
        sheets = {"near": ("near", "1.0, 0.0, 0.0", 2, "glass"), "far": ("far", "0.0, 1.0, 0.0", -2, "glass")}
        host = bench.start(space(bench, *(sheets[name] for name in names)))
        expect_middle(host.play(5), (0, 64, 128), "red in front of green")
        host.close()


def check_space_glass_over_solid(bench: Bench) -> None:
    """A solid sheet behind a half clear one shows through, also when the scene names it last."""
    scene = space(bench, ("near", "1.0, 0.0, 0.0", 2, "glass"), ("far", "0.0, 1.0, 0.0", -2, "solid"))
    expect_middle(bench.start(scene).play(5), (0, 128, 128), "red in front of solid green")


def check_space_glass_changes_places(bench: Bench) -> None:
    """Two half clear sheets pass each other, back and forth."""
    scene = space(bench, ("still", "1.0, 0.0, 0.0", 0, "glass"), ("moving", "0.0, 1.0, 0.0", 0, "glass"))
    scene["objects"][1]["origin"] = {"value": "0 0 2", "script": "'use strict'; export function update(value) { "
                                     "value.z = engine.runtime % 1 < 0.5 ? 2 : -2; return value; }"}
    host = bench.start(scene)
    seen = [pixel(host.play(3), 0.5, 0.5) for _ in range(20)]
    front, behind = (0, 128, 64), (0, 64, 128)
    assert all(near(colour, front) or near(colour, behind) for colour in seen), f"wrong colours: {seen}"
    assert 8 <= sum(near(colour, front) for colour in seen) <= 12, f"the sheets do not change places: {seen}"


def check_space_sorted(bench: Bench) -> None:
    """With transparent sorting a layer that reads the picture so far finds every solid sheet in it."""
    scene = space(bench, ("near", "1.0, 0.0, 0.0", 2, "glass"), ("mirror", "0.0, 0.0, 0.0", 1, "glass"),
                  ("far", "0.0, 1.0, 0.0", -2, "solid"), transparentsorting=True)
    (bench.root / "shaders/mirror.frag").write_text("""uniform sampler2D g_Texture0; // {"hidden":true}
void main() { gl_FragColor = vec4(0.0, 0.0, texSample2D(g_Texture0, vec2(0.5, 0.5)).g, 1.0); }
""", encoding="utf-8")
    material = json.loads((bench.root / "materials/mirror.json").read_text())
    material["passes"][0]["textures"] = ["_rt_FullFrameBuffer"]
    write_json(bench.root / "materials/mirror.json", material)
    frame = bench.start(scene).play(5)
    got = pixel(frame, 0.5, 0.5)
    assert got[0] > 100 and got[1] < 12, f"the layer that reads the picture sees no green: {got}"


# Colours of the squares of a puppet: in the shader, then as they come out (BGR).
WHITE_AND_BLACK, WHITE, BLACK = ["1.0", "0.0"], (255, 255, 255), (0, 0, 0)


def squares(frame: bytes) -> dict[str, list[int]]:
    """Which columns, of 8 across the picture, the white and the black square cover at 40 % of the height."""
    row = [pixel(frame, (x + 0.5) / 8, 0.4) for x in range(8)]
    return {name: [x for x, seen in enumerate(row) if seen == colour]
            for name, colour in (("white", WHITE), ("black", BLACK))}


def check_puppet_clip(bench: Bench) -> None:
    """A clip whose id is above 100000 moves both squares away from where they rest."""
    scene = new_scene(bench.root)
    clips = [Clip(7, [[-96, -96], [-96, -96]]), Clip(101896, [[-32, -32], [32, 32]])]
    add_puppet(bench.root, scene, WHITE_AND_BLACK, [0, 0], clips, [{"animation": 101896}])
    seen = squares(bench.start(scene).play(10))
    assert seen == {"white": [2, 3], "black": [4, 5]}, f"the puppet stands wrong: {seen}"


def check_puppet_newest_format(bench: Bench) -> None:
    scene = new_scene(bench.root)
    clips = [Clip(1, [[0, 0], [0, 0]]), Clip(2, [[-32, -32], [32, 32]])]
    add_puppet(bench.root, scene, WHITE_AND_BLACK, [0, 0], clips, [{"animation": 2}], newest=True)
    seen = squares(bench.start(scene).play(10))
    assert seen == {"white": [2, 3], "black": [4, 5]}, f"the puppet stands wrong: {seen}"


def check_puppet_additive(bench: Bench) -> None:
    """An additive clip adds how far it is from the rest pose, not from its own first frame."""
    scene = new_scene(bench.root)
    clips = [Clip(1, [[-64, -64], [0, 0]]), Clip(2, [[-64, -64], [96, 96]])]
    add_puppet(bench.root, scene, WHITE_AND_BLACK, [-64, 32], clips,
               [{"animation": 1}, {"animation": 2, "additive": True}])
    seen = squares(bench.start(scene).play(10))
    assert seen == {"white": [1, 2], "black": [5, 6]}, f"the puppet stands wrong: {seen}"


def check_puppet_draw_order(bench: Bench) -> None:
    """Two squares in one place take turns on top."""
    scene = new_scene(bench.root)
    still = [0.0] * 31
    clips = [Clip(1, [still, still], order=[still, [-1.0] * 15 + [1.0] * 16])]
    add_puppet(bench.root, scene, WHITE_AND_BLACK, [0, 0], clips, [{"animation": 1}])
    host = bench.start(scene)
    seen = [squares(host.play(1)) for _ in range(60)]
    white, black = {"white": [3, 4], "black": []}, {"white": [], "black": [3, 4]}
    assert all(one in (white, black) for one in seen), f"the puppet looks wrong: {seen[0]}"
    turns = 1 + sum(one != two for one, two in zip(seen, seen[1:]))
    assert 4 <= turns <= 5, f"the squares swapped places {turns - 1} times in 2 s"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=pathlib.Path, default=ROOT / "dist/SceneHost/MayBi.SceneHost.exe")
    parser.add_argument("--wine", help="run the program through this wine64")
    parser.add_argument("--pictures", type=pathlib.Path, help="keep the last frame of every scene in this folder")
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
    if not options.wine:
        checks = {name: function for name, function in checks.items() if not name.startswith("gpu-")}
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
                if options.pictures and bench.host and bench.host.last:
                    options.pictures.mkdir(parents=True, exist_ok=True)
                    write_picture(options.pictures / f"{name}.png", bench.host.last)
                if bench.host:
                    bench.host.close()
    if failed:
        print("Failed: " + ", ".join(failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
