"""Build MayBi.SceneHost.exe, run the engine tests and collect the runtime files in dist/."""
from __future__ import annotations

import argparse
import importlib.util
import os
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
TOOLS = ROOT / ".tools"
PREFIX = ROOT / ".deps/ffmpeg-lgpl21/prefix"
THIRD_PARTY = ROOT / "build/third-party"
BUILD = ROOT / "build/maybi"
DIST = ROOT / "dist/SceneHost"
# version-corpus, effect-swap-gpu and offline-vulkan need Workshop files or a GPU.
TESTS = ["core-tests", "parser-tests", "render-resource-tests", "scene-runtime-tests", "scene-parse-tests",
         "script-runtime-tests", "shader-parse-tests", "media-tests", "frame-timer-tests"]
# These read files of an installed Wallpaper Engine ("assets") or Workshop scenes ("workshop"), which
# cannot be published. They run where a folder called assets stands in the repository root.
NEED_WALLPAPER_ENGINE = [
    "SceneParserScript.DynamicObjectsUseSceneIdentity",
    "SceneParserScript.ModuleFaultPreservesSourceFieldValueAndPeerBinding",
    "SceneObjectExpansion.ShapeOwnsIdentityAndBuildsAnnotatedTextureFormatCombos",
    "ImageColorBlendParsing.LinearDodgeUsesAdditiveAttachmentOwner",
    "ImageColorBlendParsing.EffectLayerPreservesLinearDodgeAttachmentOwner",
    "SceneLinkedSources.EffectSelfCompositeStaysInOwningLayer",
    "SceneLightParsing.RecognizesPrefixedKindsAndFullConeAngles",
    "SceneShadowParsing.RequiresRendererCapabilityBeforeRegisteringDerivedResources",
    "SceneCameraParsing.PerspectiveOverridePreservesTheOrthographicReferencePlane",
    "ImageEffectJson.FailedEffectsAreAbsentFromParsedObjects",
    "SceneParseSmoke.EnumeratesNonEmpty",
]

spec = importlib.util.spec_from_file_location("native", ROOT / "scripts/build-native-cmake.py")
native = importlib.util.module_from_spec(spec)
spec.loader.exec_module(native)


def environment() -> dict[str, str]:
    return native.native_environment(TOOLS / "llvm-mingw-22", PREFIX)


def run(*command: object, **options: object) -> None:
    print("+", *command, flush=True)
    subprocess.run([str(part) for part in command], cwd=ROOT, env=environment(), check=True, **options)


def cmake(*arguments: object) -> None:
    run(TOOLS / "cmake/bin/cmake.exe", *arguments)


def libraries() -> None:
    """The slow part that rarely changes: third-party libraries and FFmpeg."""
    if not (THIRD_PARTY / "complete").exists():
        cmake("-S", "engine", "--preset", "release", "-B", THIRD_PARTY, "-DWPE_THIRD_PARTY_ONLY=ON")
        cmake("--build", THIRD_PARTY, "--target", "wpe-third-party", "-j", os.cpu_count())
        (THIRD_PARTY / "complete").write_text("")
    if not (PREFIX / "complete").exists():
        # FFmpeg compiles its Vulkan shaders with the glslang built above.
        glslang = TOOLS / "ffmpeg-build/bin/glslang.exe"
        glslang.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(THIRD_PARTY / "bin/glslang.exe", glslang)
        subprocess.run([sys.executable, str(ROOT / "scripts/build-ffmpeg-lgpl21.py"), "--jobs", str(os.cpu_count())],
                       cwd=ROOT, check=True)
        (PREFIX / "complete").write_text("")
    importlib_vulkan = ROOT / ".deps/install/lib/vulkan-1.dll.a"
    if not importlib_vulkan.exists():
        importlib_vulkan.parent.mkdir(parents=True, exist_ok=True)
        run(TOOLS / "llvm-mingw-22/bin/llvm-dlltool.exe", "-m", "i386:x86-64",
            "-d", ROOT / ".deps/vulkan-loader/loader/vulkan-1.def", "-l", importlib_vulkan)


def engine() -> None:
    cmake("-S", "engine", "--preset", "release", "-B", BUILD, f"-DWPE_THIRD_PARTY_DIR={THIRD_PARTY.as_posix()}")
    cmake("--build", BUILD, "--target", "maybi-scene-live", *TESTS, "-j", os.cpu_count())


def runtime_files() -> list[pathlib.Path]:
    runtime = TOOLS / "llvm-mingw-22/x86_64-w64-mingw32/bin"
    dlls = [PREFIX / "bin" / name for name in
            ("avcodec-62.dll", "avformat-62.dll", "avutil-60.dll", "swresample-6.dll", "swscale-9.dll")]
    return dlls + [runtime / "libc++.dll", runtime / "libunwind.dll"]


def tests() -> None:
    for file in runtime_files():
        shutil.copy2(file, BUILD / "bin")
    options = ["--gtest_brief=1"]
    if not (ROOT / "assets").is_dir():
        options.append("--gtest_filter=-" + ":".join(NEED_WALLPAPER_ENGINE))
        print(f"Not run, no Wallpaper Engine files here: {len(NEED_WALLPAPER_ENGINE)} tests", flush=True)
    failed = []
    for name in TESTS:
        print("::group::" + name, flush=True)
        try:
            code = subprocess.run([str(BUILD / "bin" / (name + ".exe")), *options], cwd=ROOT,
                                  env=environment(), timeout=600).returncode
        except subprocess.TimeoutExpired:
            code = "timeout"
        print("::endgroup::", flush=True)
        print(name, "ok" if code == 0 else f"FAILED ({code})", flush=True)
        if code != 0:
            failed.append(name)
    if failed:
        raise SystemExit("Failed: " + ", ".join(failed))


def package() -> None:
    shutil.rmtree(DIST, ignore_errors=True)
    DIST.mkdir(parents=True)
    shutil.copy2(BUILD / "bin/maybi-scene-live.exe", DIST / "MayBi.SceneHost.exe")
    for file in runtime_files():
        shutil.copy2(file, DIST)
    shutil.copy2(ROOT / "LICENSE", DIST / "LICENSE-GPL.txt")
    shutil.copy2(ROOT / "THIRD-PARTY-NOTICES.md", DIST)
    shutil.copy2(ROOT / "companion/README.md", DIST)


def main() -> None:
    steps = {"libraries": libraries, "engine": engine, "package": package, "tests": tests}
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("steps", nargs="*", default=list(steps), help="any of: " + ", ".join(steps))
    for name in parser.parse_args().steps:
        steps[name]()


if __name__ == "__main__":
    main()
