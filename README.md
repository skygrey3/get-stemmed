Get Stemmed
===========

An open-source VST audio plugin for regional stem separation. It uses C++20 and JUCE. Highlight a
range on the timeline, separate only that range with a local neural model, audition the stems, then
drag the stems onto the DAW timeline.

Each stem export uses WAV 24-bit PCM, WAV 32-bit float, WAV 16-bit PCM, FLAC 24-bit, FLAC 16-bit or
Ogg Vorbis. The `EXP` toggle on a lane decides which stems a drag or a save writes.

Layout
------
    src/dsp_core/    C++20 DSP: region planning, context padding, equal-power crossfades
    src/inference/   model-agnostic separator interface, regional pipeline, stems.cpp backend
    src/plugin/      JUCE AudioProcessor and editor
    tools/stem_cli/  headless regional separation on a WAV file
    tests/           Catch2 unit tests, plus [model] integration tests
    cmake/           runtime fetch (StemsRuntime.cmake) and the pinned model list (StemModels.cmake)
    scripts/         vsdev.cmd: MSVC environment + portable CMake/Ninja/pluginval

Workspace
---------
The build caches, model weights, temp exports and VST3 staging live next to this repository:

    ../cmake_cache/          FetchContent cache (JUCE, Catch2) and the stems.cpp release zips
    ../models/               .gguf model weights
    ../tools/stems-runtime/  unpacked stems.dll and its ggml backends
    ../temp/                 temp dirs and exported stems
    ../vst3_staging/         VST3 copy target (junctioned into C:\...\Common Files\VST3\DevPlugins)

The presets derive every path from `${sourceParentDir}`. They also set `TEMP` and `TMP` for the build.

Build & test
------------
    scripts\vsdev.cmd cmake --preset win-asan
    scripts\vsdev.cmd cmake --build --preset win-asan
    scripts\vsdev.cmd ctest --preset win-asan

    scripts\vsdev.cmd cmake --preset win-debug
    scripts\vsdev.cmd cmake --build --preset win-debug
    scripts\vsdev.cmd ctest --preset win-debug

ASan instruments the headless DSP and inference targets only. The plugin is off in `win-asan` because
a non-ASan DAW host cannot load an ASan-instrumented VST3. The `[model]` tests are off there too
(`GET_STEMMED_ENABLE_MODEL_TESTS=OFF`).

Headless inference
------------------
Separations run through `stems.cpp` (ggml), pinned to release `v0.1.10`, and the plugin loads it at
runtime:

    scripts\fetch_runtime.cmd     # core + Vulkan archives, SHA-256 verified, into ..\tools\stems-runtime
    scripts\fetch_models.cmd      # pinned MIT models into ..\models, SHA-256 verified

Both scripts use `file(DOWNLOAD ... EXPECTED_HASH SHA256=...)`. A truncated or swapped archive then
fails before any code loads it. Configure fetches the runtime automatically.

| model | id | stems | size |
| --- | --- | --- | --- |
| HTDemucs (Meta, MIT) | `htdemucs` | drums, bass, other, vocals | 100 MiB |
| Mel-Band RoFormer "kim" (MIT) | `mel_band_roformer_kim` | vocals, instrumental | 435 MiB |

The plugin never copies the DLL beside `Get Stemmed.vst3`. `StemsCppSeparator` opens it with
`LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)`. This call
makes `stems.dll` load its sibling `stems-ggml*.dll` backends from its own folder. The plugin also
cannot pick up another plugin's ggml build from the host process.
`GET_STEMMED_STEMS_RUNTIME_DIR` and `GET_STEMMED_MODEL_DIR` override both locations.

Regional separation on the command line:

    stem_cli --model htdemucs --in song.wav --out stems
    stem_cli --model htdemucs --in song.wav --start 30 --end 45 --out region --backend cpu
    stem_cli --list-models

`stem_cli` uses the same `RegionalSeparator` as the plugin. It adds 1 s of context padding around the
selection, runs inference on the padded window, and splices the result back into the full-length track
with a 20 ms crossfade. `--backend auto` prefers the GPU and falls back to the CPU. The runtime
reports the backend it got.

Validation
----------
    scripts\vsdev.cmd pluginval --strictness-level 5 --validate ..\vst3_staging\Get Stemmed.vst3

Licence
-------
AGPL-3.0-only. See `LICENSE`. Model weights carry their own upstream licences (HTDemucs: MIT, Meta
Platforms. Mel-Band RoFormer "kim": MIT as declared by the upstream repository).
