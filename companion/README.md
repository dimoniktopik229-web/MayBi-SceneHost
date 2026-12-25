# Experimental live Workshop scene companion

This is a separate GPL-2.0-only native executable, linked with the GPL WPE Baker
scene engine. It is not linked into MayBi. Upstream engine, dependency sources,
licenses and matching build inputs must accompany any distributed native build.

CLI: `maybi-scene-live --scene <scene.pkg> --assets <directory> --width 640 --height 360 --fps 30`.
Standard output contains only consecutive top-down BGRA32 frames, exactly
width*height*4 bytes each. The first full frame means initialization succeeded.
The host must drain stderr separately. An error in one layer, sound or script is
logged and the rest keeps playing; the process ends when nothing can be drawn.
Engine logging is limited to 100 records.

Playback uses ongoing engine simulation at fixed 1/fps steps, paced with a
monotonic clock, starting at the current system epoch. No video is precomputed.
Pausing reads at a whole-frame boundary pauses production by pipe backpressure.
Stop by terminating the companion process. Audio output is not connected. Author bool, slider, combo,
color and text input values can be supplied at initialization using
`--properties-stdin`: write a single UTF-8 JSON object and a newline to stdin,
then close it. The object contains the original author keys and primitive values
(for example `{"rain":false,"vignette":false}`). The helper applies overrides
through the engine's SessionConfig.user_properties before loading the scene.
The host validates keys and ranges against project.json. Both sides enforce a
48 KiB limit and reject structured values; the helper accepts at most 512 keys.
When the host starts the companion with the environment variable
`MAYBI_SCENE_LIVE=1`, stdin stays open and later lines change properties of the
running scene (one object with only the changed keys). The companion announces
this with `MayBi live: properties 1` on stderr and answers every line in order:
`MayBi live: applied N`, or `MayBi live: reload N` when the property is only
read while loading (texture variants, visibility of a parent of a linked layer)
and the host has to restart the scene. Without the variable, or with an older
companion, changing a value restarts the scene. No command, path or script is executed as
a host action. Shortcut launchers and custom file/texture properties are not
connected. This does not imply complete Wallpaper Engine scene compatibility.

### Mouse

With the same variable the companion also prints `MayBi live: mouse 1`. After
that line the host may send the pointer, at most once per frame and only when
something changed:

    mouse X Y INSIDE BUTTONS

`X` and `Y` are 0..1 of the picture from its top left corner, `INSIDE` is 1 while
the pointer is over this display, `BUTTONS` adds up 1 left, 2 right, 4 middle.
Send one line per button change, so a quick click is not lost. These lines get
no answer and do not count in `applied N`. Send nothing while playback is paused.
A host that never sends them gets a still pointer in the middle, as before.

### Music

`MayBi live: media 1` means these lines are understood, again without an answer:

    media {"state":"playing","title":"","artist":"","album":"","albumArtist":""}
    cover W H BASE64
    cover none
    audio BASE64

Send `media` when the song or its state (`playing`, `paused`, `stopped`) changes
and then `cover`: BGRA rows from the top, 256x256 at most, or `none`. The colours
that scripts ask for are picked from the cover here.

`MayBi live: audio 1` says that the scene looks at the sound, `audio 0` that it
does not or no longer does; it comes after the first frame starts and on every
change. Capture sound only between the two. `audio` carries what the computer
plays, 48 kHz stereo 16 bit little endian, once per frame (about 1600 stereo
frames at 30 FPS, 8 KiB of text). After 250 ms without sound the spectrum is
silent, so nothing has to be sent for silence or while playback is paused.

A line may be 512 KiB long, a line of properties 48 KiB. Damaged lines are
dropped.

Live property changes also need the engine changes in
`patches/0001-live-properties.patch` (`git apply -p1` in the source root, after
the `scenehost-2.1.2-maybi.2` sources).

Build in the matching WPE Baker 2.1.2 full source archive. Extract into a path
without spaces: FFmpeg's configure rejects whitespace. Follow upstream
REBUILD.md for pinned project-local LLVM-MinGW22, CMake, Ninja, pkgconf, FFmpeg
and dependencies. A local PortableGit can supply Bash/patch when system Git is
unavailable; adapt the build script paths locally. Add this directory with
`add_subdirectory("<absolute path to this directory>" maybi-live)` at the end
of engine/CMakeLists.txt, then build `maybi-scene-live` instead of `wpe-render`.
Keep the FFmpeg decoder DLLs, libc++.dll and libunwind.dll next to the EXE.
The test build root is `D:/Coder/MayBiSceneLiveBuild-20261202`.

The successful local build used these commands after the decoder prefix was
prepared (PowerShell PATH included `.tools/llvm-mingw-22/bin`):

```powershell
.tools/cmake/bin/cmake.exe -S engine --preset release -B build/third-party-live -DWPE_THIRD_PARTY_ONLY=ON
.tools/cmake/bin/cmake.exe --build build/third-party-live --target wpe-third-party -j 12
.tools/llvm-mingw-22/bin/llvm-dlltool.exe -m i386:x86-64 -d .deps/vulkan-loader/loader/vulkan-1.def -l .deps/install/lib/vulkan-1.dll.a
.tools/cmake/bin/cmake.exe -S engine --preset release -B build/maybi-live -DWPE_THIRD_PARTY_DIR=D:/Coder/MayBiSceneLiveBuild-20261202/build/third-party-live
.tools/cmake/bin/cmake.exe --build build/maybi-live --target maybi-scene-live -j 12
```

The build completed on 2026-12-02. Native probes at 480x320 received 35 synthetic
frames (30 distinct) and 45 Lost Landscape frames (45 distinct), paced at 30 FPS,
with zero error logs. Copied user-provided built-in assets were used for the final
Lost Landscape probe. Unicode source paths and 478x322 output were checked.
Missing built-in assets exited 1 before emitting any frame. The evidence JSON,
PNG and stderr files and `probe-live.py` remain in the isolated build root.

Workshop scene resources and Wallpaper Engine built-in assets are user-provided
read-only inputs and are not redistributed with this source.

## Shipping the companion with MayBi

Official and CI builds take the companion from two release assets pinned in
`scenehost.lock.json`: `MayBi.SceneHost-win-x64.zip` (the runtime files above)
and `MayBi.SceneHost-source.zip` (the corresponding source with
`source-manifest.json`). `build.ps1` runs `Prepare-SceneHost.ps1`, which
downloads both, checks their SHA-256 against the pin and checks every runtime
file against the source manifest. With an empty pin the build simply ships
without the scene engine, as before.

When a package is found, the x64 setup carries it as an embedded resource and
installs it into `<app>\SceneHost`, where MayBi finds it without any setting.
An update replaces a companion that MayBi installed itself (it holds the
`.maybi-scene-host` ownership list); a companion placed by hand is left alone.
If the files are in use, the rest of MayBi still installs and the reason is
written to `SceneHost-install-error.txt` in the app folder. The x64 portable
ZIP contains `SceneHost\` and the source archive, and every release with the
engine publishes `MayBi.SceneHost-source.zip` next to the setups.

To publish a new companion build from the build PC:

```powershell
.\tools\workshop-scene-live\New-SceneHostRelease.ps1 -SceneHostDirectory D:\Coder\MayBi-SceneHost `
    -SceneHostSourceArchive D:\Coder\MayBi.SceneHost-source.zip -Tag scenehost-2.1.2-maybi.1 `
    -OutputDirectory D:\Coder\SceneHostRelease
```

It validates the pair, writes both assets, pins them in `scenehost.lock.json`
and prints the `gh release create ... --prerelease` command for
`MayBi-Releases`. The prerelease and its `scenehost-` tag keep the in-app
updater from offering it as an app update. Commit the changed lock file after
the upload. `Test-SceneHostPackaging.ps1` checks this whole flow offline with
a synthetic package on every build.

## Local x64 setup

Pass `-SceneHostDirectory` and `-SceneHostSourceArchive` to `build.ps1` to
prepare a setup that installs the companion. The source ZIP must be the
corresponding source archive for that companion, with its runtime file hashes,
build recipes, source files and notices.

Keep `Install-MayBi-With-Scenes.ps1`, `MayBi-win-x64-Setup.exe`, the `SceneHost`
directory and `MayBi.SceneHost-source.zip` together. Run
`Install-MayBi-With-Scenes.ps1` to validate the pair and launch MayBi Setup.
`-ValidateOnly` checks the pair without starting the installer.

For unattended setup, pass installer options as `-SetupArguments`, for example

```powershell
.\Install-MayBi-With-Scenes.ps1 -SetupArguments @('--silent', '--install-dir', 'D:\Apps\MayBi')
```
