# sf2mixer

soundfont (`.sf2`) morphing & cross-synthesis synthesizer (**VST3** & legacy `.dll` via **VeSTige**)

## concept

- **dual soundfont slots (`SF2 A`, `SF2 B`)**: load any two `.sf2` files (or pick two different presets from the same soundfont, e.g., grand piano + nylon guitar) by clicking **LOAD SF2 A / B** or dragging `.sf2` files directly onto either slot.
- **real-time per-voice spectral morphing & cross-synthesis**:
  - dual-real SSE2 1024-pt phase-vocoder STFT engine with 1D optimal transport harmonic & formant morphing.
  - **MODE (`FUSE` | `X-BREED` | `INTERSECT`)**:
    - **FUSE**: optimal-transport spectral + formant envelope morphing.
    - **X-BREED**: cross-breeds tonal harmonics of one instrument with the formant contour and non-peak breath/scrape residual of the other.
    - **INTERSECT**: carves out non-overlapping frequencies so only shared common partials ring through.
  - **MORPH / WARP**: morph balance (`A <-> B`) and spectral peak-transport sharpness/character.
  - **EVOLVE**: dynamic note-lifetime & velocity morph sweep (`B->A` / `STATIC` / `A->B`).
  - **TUNE B / FORMANT**: slot B harmonic pitch interval (`-24..+24 st`) and independent body resonance scaling (`-12..+12 st`).
  - **STRETCH**: fundamental-anchored partial stretch/compression (`-100%..+100%`) for metallic bell, chime, or compressed wood tones.
- **stack**: zero external frameworks—pure C++17 + TinySoundFont (`tsf.h`) + Direct2D/DirectWrite + minimal VeSTige / VST3 C ABI wrappers.

## building & testing

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

outputs:
- `dist/sf2mixer.dll` (64-bit legacy plugin built with open-source VeSTige)
- `dist/sf2mixer.vst3` (64-bit VST3 plugin built with open-source GPLv3 VST3 headers)
- `bin/sf2mixer_gui.exe` (standalone Direct2D ui preview)


## license & third-party notices

this project is licensed under the **GNU General Public License v3.0 (GPL-3.0)** — see [LICENSE](LICENSE).

- **`include/vestige/vestige.h`**: VeSTige compatibility header (GNU GPL v2 or later, originally by Javier Serrano Polo; sourced from Carla/LMMS).
- **`include/vst3.h`** & **`include/vst3_plugin.h`**: open-source GPLv3 VST3 headers (derived from Steinberg VST3 SDK under GPLv3 and `vst3_plugin` by Tor-Helge Skei under GPLv3).
- **`include/tsf.h`**: TinySoundFont by Bernhard Schelling (MIT license).
- *VST is a trademark of Steinberg Media Technologies GmbH, registered in Europe and other countries.*
