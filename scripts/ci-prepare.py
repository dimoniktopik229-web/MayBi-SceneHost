"""Prepare .tools/ and .deps/ for a build of MayBi.SceneHost.exe (Windows).

Library sources come from the published scenehost-2.1.2-maybi.4 source archive, so a
build uses the same patched dependencies as that release. Tools come from the pinned
locks of the WPE Baker scripts. Every download is checked against its SHA-256.
"""
from __future__ import annotations

import hashlib
import os
import pathlib
import shutil
import subprocess
import sys
import urllib.request
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
URL = "https://github.com/dimoniktopik229-web/MayBi-Releases/releases/download/scenehost-2.1.2-maybi.4/MayBi.SceneHost-source.zip"
DIGEST = "5ff219eb35ebd1466162b0d27fc5916942de118f7539c700ca7435fab9cae823"
PREFIX = "MayBi.SceneHost-source/.deps/"


def dependencies() -> None:
    marker = ROOT / ".deps/.maybi-sources"
    if marker.exists() and marker.read_text() == DIGEST:
        return
    archive = ROOT / ".tools/downloads/scenehost-source.zip"
    archive.parent.mkdir(parents=True, exist_ok=True)
    if not archive.exists():
        partial = archive.with_suffix(".part")
        with urllib.request.urlopen(URL, timeout=120) as response, partial.open("wb") as output:
            shutil.copyfileobj(response, output, 1024 * 1024)
        partial.replace(archive)
    with archive.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != DIGEST:
            raise SystemExit("SHA256 mismatch: " + URL)
    base = (ROOT / ".deps").resolve()
    with zipfile.ZipFile(archive) as packed:
        for entry in packed.infolist():
            name = entry.filename.replace("\\", "/")
            if entry.is_dir() or not name.startswith(PREFIX):
                continue
            target = (base / name[len(PREFIX):]).resolve()
            if not target.is_relative_to(base):
                raise SystemExit("Unsafe archive member: " + name)
            target.parent.mkdir(parents=True, exist_ok=True)
            with packed.open(entry) as source, target.open("wb") as output:
                shutil.copyfileobj(source, output)
    marker.write_text(DIGEST)


def script(name: str, *arguments: str) -> None:
    subprocess.run([sys.executable, str(ROOT / "scripts" / name), *arguments], cwd=ROOT, check=True)


def main() -> None:
    if os.name != "nt":
        raise SystemExit("The engine is built on Windows.")
    (ROOT / ".tools/tmp").mkdir(parents=True, exist_ok=True)
    dependencies()
    script("bootstrap-native.py", "tools")
    script("fetch-pkgconf.py")
    lock = ROOT / "scripts/distribution-inputs.lock.json"
    before = lock.read_bytes()
    try:
        script("fetch-ffmpeg-lgpl21-inputs.py")
    finally:
        lock.write_bytes(before)  # the script rewrites its own lock


if __name__ == "__main__":
    main()
