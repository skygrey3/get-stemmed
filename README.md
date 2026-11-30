StemEditor
==========

Open-source regional stem separation VST audio plugin,
built with C++20 and JUCE. Highlight a range of audio on a timeline, separate just that range with
a local neural model, audition the stems, and drag them back onto the DAW timeline.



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
This repository expects its build caches, model weights, temp exports and VST3 staging to live
next to it:

    ../cmake_cache/          FetchContent cache (JUCE, Catch2) and the stems.cpp release zips
    ../models/               .gguf model weights
    ../tools/stems-runtime/  unpacked stems.dll and its ggml backends
    ../temp/                 temp dirs and dragged-out WAVs
    ../vst3_staging/         VST3 copy target (junctioned into C:\...\Common Files\VST3\DevPlugins)

The presets derive every path from `${sourceParentDir}`, and set `TEMP`/`TMP` for the build.

Build & test
------------
    scripts\vsdev.cmd cmake --preset win-asan
    scripts\vsdev.cmd cmake --build --preset win-asan
    scripts\vsdev.cmd ctest --preset win-asan

    scripts\vsdev.cmd cmake --preset win-debug
    scripts\vsdev.cmd cmake --build --preset win-debug
    scripts\vsdev.cmd ctest --preset win-debug

ASan instruments the headless DSP/inference targets only: the plugin target is off in `win-asan`,
because an ASan-instrumented VST3 cannot be loaded by a non-ASan DAW host. The `[model]` tests are
compiled out there too (`STEM_EDITOR_ENABLE_MODEL_TESTS=OFF`).

Headless inference
------------------
Separations run through `stems.cpp` (ggml), pinned to release `v0.1.10` and loaded at runtime:

    scripts\fetch_runtime.cmd     # core + Vulkan archives, SHA-256 verified, into ..\tools\stems-runtime
    scripts\fetch_models.cmd      # pinned MIT models into ..\models, SHA-256 verified

Both are `file(DOWNLOAD ... EXPECTED_HASH SHA256=...)` under the hood, so a truncated or swapped
archive is rejected before anything loads it. Configure does the runtime fetch automatically.

| model | id | stems | size |
| --- | --- | --- | --- |
| HTDemucs (Meta, MIT) | `htdemucs` | drums, bass, other, vocals | 100 MiB |
| Mel-Band RoFormer "kim" (MIT) | `mel_band_roformer_kim` | vocals, instrumental | 435 MiB |

The DLL is never placed beside `StemEditor.vst3`: `StemsCppSeparator` opens it with
`LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)`, so
`stems.dll` resolves its sibling `stems-ggml*.dll` backends from its own folder and cannot pick up
another plugin's ggml build from the host process. `STEM_EDITOR_STEMS_RUNTIME_DIR` and
`STEM_EDITOR_MODEL_DIR` override both locations.

Regional separation on the command line:

    stem_cli --model htdemucs --in song.wav --out stems
    stem_cli --model htdemucs --in song.wav --start 30 --end 45 --out region --backend cpu
    stem_cli --list-models

`stem_cli` goes through the same `RegionalSeparator` the plugin will drive: 1 s of context padding
around the selection, inference on the padded window, then a 20 ms crossfade splice back into the
full-length track. `--backend auto` prefers the GPU and falls back to the CPU; the runtime reports
which backend it actually got.

Validation
----------
    scripts\vsdev.cmd pluginval --strictness-level 5 --validate ..\vst3_staging\StemEditor.vst3

Licence
-------
AGPL-3.0-only; see `LICENSE`. Model weights carry their own upstream licences (HTDemucs: MIT, Meta
Platforms; Mel-Band RoFormer "kim": MIT as declared by the upstream repository).
