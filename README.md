StemEditor
==========

Open-source regional stem separation VST audio plugin,
built with C++20 and JUCE. Highlight a range of audio on a timeline, separate just that range with
a local neural model, audition the stems, and drag them back onto the DAW timeline.



Layout
------
    src/dsp_core/    C++20 DSP: region planning, context padding, equal-power crossfades
    src/inference/   model-agnostic separator interface + regional pipeline (no JUCE)
    src/plugin/      JUCE AudioProcessor and editor
    tests/           Catch2 unit tests for dsp_core and inference
    scripts/         vsdev.cmd: MSVC environment + portable CMake/Ninja/pluginval

Workspace
---------
This repository expects its build caches, model weights, temp exports and VST3 staging to live
next to it:

    ../cmake_cache/     FetchContent cache (JUCE, Catch2)
    ../models/          .gguf model weights
    ../temp/            temp dirs and dragged-out WAVs
    ../vst3_staging/    VST3 copy target (junctioned into C:\...\Common Files\VST3\DevPlugins)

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
because an ASan-instrumented VST3 cannot be loaded by a non-ASan DAW host.

Validation
----------
    scripts\vsdev.cmd pluginval --strictness-level 5 --validate ..\vst3_staging\StemEditor.vst3

Licence
-------
AGPL-3.0-only; see `LICENSE`. Model weights carry their own upstream licences.
