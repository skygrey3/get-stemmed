# Get Stemmed

A real-time VST3 and standalone audio plugin for regional AI stem separation inside a DAW.

## Visuals

*Watch the 1:45 FL Studio demo (with audio) on YouTube, click on the screenshot below.*

[![Watch the Get Stemmed workflow demo](docs/screenshots/get_stemmed_ss_1.png)](https://www.youtube.com/watch?v=vJliYQYJ2Ww)

![Four htdemucs stems inside FL Studio, with three stems checked for export](docs/screenshots/get_stemmed_ss_2.png)

![Two mel_band_roformer_kim stems inside FL Studio, with a FLAC export](docs/screenshots/get_stemmed_ss_3.png)

## Features

- **Region separation.** Draw a range on the waveform and press `Separate`. The model sees that range
  plus context padding. The result splices back with an equal-power crossfade at each edge.
- **Local inference.** `htdemucs` splits a clip into drums, bass, other and vocals.
  `mel_band_roformer_kim` splits it into vocals and instrumental. Both run on the GPU through
  Vulkan, and both fall back to the CPU.
- **Audition.** Play the selection and loop it. Each lane has mute, solo and gain.
- **Separate files.** Every checked stem becomes its own file. Drag the stems onto a DAW track or
  save them to a folder.
- **Formats.** WAV 16-bit, WAV 24-bit, WAV 32-bit float, FLAC 16-bit, FLAC 24-bit and Ogg Vorbis.
- **Long tracks.** The decoder and the separator compare the planned buffers with the free RAM. A
  clip or a job that cannot fit stops with an error that names both figures.

## Quick Start

1. Copy `Get Stemmed.vst3` into your VST3 folder. On Windows that folder is usually
   `C:\Program Files\Common Files\VST3`.
2. Rescan plugins in the DAW. In FL Studio the list lives under Options, then Manage plugins.
3. Fetch the pinned runtime, which holds `stems.dll` and its ggml backends:

   ```
   scripts\fetch_runtime.cmd
   ```

4. Fetch the model weights:

   ```
   scripts\fetch_models.cmd
   ```

5. Point the plugin at the runtime if you keep it outside the build folder. The search order is
   `GET_STEMMED_STEMS_RUNTIME_DIR`, then `HKCU\Software\GetStemmed\RuntimeDir`, then the CMake
   default.
6. Load a file, draw a selection and press `Separate`. Check `EXP` on the lanes you want, then drag
   the stems onto a track or press `Save Selected...`.

## Build from Source

Requirements:

- Visual Studio 2022 with the C++20 MSVC toolset
- CMake 3.25 or newer
- Ninja
- A Vulkan-capable GPU is optional. The CPU backend runs without one.

```
scripts\vsdev.cmd cmake --preset win-asan
scripts\vsdev.cmd cmake --build --preset win-asan
scripts\vsdev.cmd ctest --preset win-asan

scripts\vsdev.cmd cmake --preset win-debug
scripts\vsdev.cmd cmake --build --preset win-debug
scripts\vsdev.cmd ctest --preset win-debug

scripts\vsdev.cmd cmake --preset win-release
scripts\vsdev.cmd cmake --build --preset win-release
scripts\vsdev.cmd ctest --test-dir build\win-release
```

`scripts\vsdev.cmd` sets up the MSVC x64 environment and puts the portable CMake, Ninja and
pluginval on `PATH`. The `win-asan` preset instruments the headless targets only, because a DAW
cannot load an ASan build.

## Architecture & Verification

- `src/dsp_core` and `src/inference` stay free of JUCE, so the full test suite runs without a UI.
- The audio thread reads one immutable snapshot from an atomic exchange. Retired buffers go back to
  the worker thread and free there, so the audio callback never deletes memory.
- `LoadLibraryExW` loads `stems.dll` from its own folder with a fixed search list. Another plugin's
  ggml build therefore cannot win the load.
- `RtAllocationProbe` proves that the audio callback allocates nothing.
- Catch2 suites cover the DSP and the engine. `win-asan` runs them under AddressSanitizer, and
  `pluginval --strictness-level 5` validates the VST3.

## Credits & License

Built on these open-source projects:

- `stems.cpp` and ggml for the inference runtime, with its Vulkan backend.
- JUCE for the plugin framework and the audio file layer.
- Catch2 for the test suite.
- `dr_wav` for WAV decode and encode.
- HTDemucs by Meta for four-stem separation.
- Mel-Band RoFormer "kim" for two-stem separation.

The plugin ships under AGPL-3.0-only. See `LICENSE`. If you distribute a modified plugin, or run one
as a network service, you must publish the source under the same license.

The model weights keep their own upstream licenses. HTDemucs is MIT. Mel-Band RoFormer "kim" is MIT
as the upstream repository declares.
