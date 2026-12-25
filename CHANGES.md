# Changes to the imported engine

GPL-2.0 asks for a note on every changed file, with a date. New entries go on top.

| Date | Files | Change |
| --- | --- | --- |
| 2026-12-26 | `engine/src/Scene/OfflineSession.cpp`, `.cppm`; `engine/src/Scene/Script/Script.cpp`, `.cppm`; `engine/tests/tests/script-runtime/script_runtime_tests.cpp` | Covers from memory, their colours for scripts, and whether a scene listens to the sound |
| 2026-12-26 | `engine/src/Scene/OfflineSession.cpp` | The live pointer is counted from the edges of the scene, not of the cut picture |
| 2026-12-25 | `engine/src/Scene/Script/Script.cpp`; `engine/tests/tests/script-runtime/script_fault_isolation_tests.cpp` | Live scripts have limits on time, memory and recursion |
| 2026-12-25 | `engine/src/Core/Core.cppm`; `engine/src/Scene/OfflineSession.cpp`, `.cppm`; `engine/src/Scene/Script/Script.cpp`; `engine/tests/tests/script-runtime/script_runtime_tests.cpp` | Live scenes show the computer's local time and catch up after a pause |
| 2026-12-25 | `engine/src/Core/Core.cppm`; `engine/src/Scene/OfflineSession.cpp`, `.cppm`; `engine/src/Scene/Script/Script.cpp`; `engine/src/Scene/VulkanRender/Resource.cppm`; `engine/tests/tests/script-runtime/script_fault_isolation_tests.cpp` | Live playback goes on when a layer, sound, font or script fails |
| 2026-12-25 | `engine/src/Scene/Pkg/Parse/Shader/ShaderParser.cpp`, `engine/tests/tests/shader-parse/shader_parse_tests.cpp` | Shaders are valid SPIR-V: no one-component vectors in the `smoothstep` prologue |
| 2026-12-25 | `scripts/build-ffmpeg-lgpl21.py` | Uses the installed Git for Windows when there is no PortableGit |
| 2026-12-24 (maybi.4) | `engine/src/Scene/Pkg/Parse/Particle/SceneParticleObjectParser.cpp` | Particles are visible: set `g_ParticleNearFadePlane` |
| 2026-12-23 (maybi.3) | `engine/src/Scene/OfflineSession.cpp`, `.cppm`; `engine/src/Scene/Pkg/Parse/Image/TexImageParser.cpp`, `.cppm`; `engine/src/Scene/Pkg/Parse/Scene/SceneContext.cppm`, `SceneObjectExpansion.cpp`, `SceneParser.cpp`; `engine/src/Scene/Scene/Scene.cppm` | Scene properties change without a restart |
| 2026-12-17 (maybi.2) | `engine/src/Scene/Pkg/Parse/Shader/ShaderParser.cpp`, `engine/tests/tests/shader-parse/shader_parse_tests.cpp` | `mix()` calls that span `#if` compile |
| 2026-12 (maybi.1) | `companion/`, `engine/CMakeLists.txt`, `scripts/build-ffmpeg-lgpl21.py` | The live companion program and its build |
