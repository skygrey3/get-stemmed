Vendored headers
================

Two single-file dependencies, copied verbatim (line endings normalised to LF) so the build never
reaches the network for a header.

`libstems_v1.h`
    The stable C ABI of stems.cpp v0.1.10, from
    https://github.com/betweentwomidnights/stems.cpp/blob/v0.1.10/src/libstems_v1.h
    MIT licence, Copyright (c) 2026 ath (tinycrops). The file is byte-identical to the copy shipped
    in `stems-v0.1.10-windows-x64-core.zip`, which is the DLL our separator loads; do not edit it.
    The matching licence text is unpacked next to the runtime in `tools/stems-runtime/LICENSE`.

`dr_wav.h`
    WAV decoder/encoder, from https://github.com/mackron/dr_libs/blob/master/dr_wav.h
    Public domain (Unlicense) or MIT No Attribution, at your option.

Both are included only from `src/inference/src/`, behind a
`#pragma warning(push, 0)` / `pop` pair on MSVC, so `/W4` stays on for our own code.
