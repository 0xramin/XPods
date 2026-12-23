# XPods

Native **strict C99** AirPods app for Windows x64, built with [`yappologistic/CUI`](https://github.com/yappologistic/CUI) (`master` HEAD `ecebbd1`) instead of .NET 10 and Microsoft Edge WebView2.

- **Zero .NET / WebView2 runtime** — English-only native GUI with incremental software rendering (`cui_sw_renderer` on Win32 DIBs).
- **0 MB idle UI RAM** — main window, nearby popup, and OSD windows are created on demand and destroyed immediately when closed/hidden.
- **0 MB idle AI RAM** — all noise-suppression DLLs and models (`onnxruntime.dll`, `deepfilter.dll`, `rnnoise.dll`, `webrtc_apm.dll`, FFmpeg 7.1) are loaded lazily via `LoadLibraryW` and unloaded when idle.
- **Full feature parity** — Bluetooth service (`XPods.Service.exe`), AirPods AAP control protocol, nearby/case proximity popup, ear detection auto-pause, conversation awareness ducking, low audio/mic latency, virtual microphone, mixer, hearing assistance, heart rate, 26 global hotkeys with OSD & synthesized sound cues, and all 15 mic noise-suppression models + 3 voice enhancements.

## Architecture

| Component | Language | Purpose |
| :--- | :--- | :--- |
| `src/common/` | C99 | Win32 sync helpers, pipe protocol, logger |
| `src/service/` | C99 | `XPods.Service.exe` — USB/IP, WinUSB, HCI proxy, RFCOMM, HFP AG, virtual mic, updater |
| `src/core/` | C99 | AAP session, device state, AirPods models, settings (`yyjson`), startup, Hands-Free |
| `src/nearby/` | C99 | BLE proximity parsing, AES-128-ECB IRK/battery decryption, nearby offer manager |
| `src/audio/` | C99 | DSP (biquad, FFT, STFT, resampler), LC3/AAC decoder, mixer, ear pause, ducker, keep-alive, lazy loaders for all 15 mic models + 3 enhancements |
| `src/ui/` & `src/app/` | C99 + CUI | `XPods.exe` — theme/accent, vector art, tray icon renderer, sound synth, hotkeys, Win32 surface, all 14 pages, nearby popup, OSD |
| `native/helper/` | C++20 | Unmodified `xpods_native.dll` (WinRT/WASAPI/BLE helper + static `liblc3` v1.1.3) |

## Core Binary Sizes (Release x64)

| File | Size |
| :--- | ---: |
| `XPods.exe` (`build/xpods.exe`) | ~1.0 MB |
| `XPods.Service.exe` (`build/xpods-svc.exe`) | ~304 KB |
| `xpods_native.dll` (`build/xpods_native.dll`) | ~309 KB |

## Mic Models (All 15 + 3 Enhancements)

- **Standard:** GTCRN-vd 16k + HB gain, GTCRN 16k + HB passthrough
- **Voice Isolation:** DPDFNet-8 48k (1 & 4 threads), DPDFNet-2 48k, NSNet2 48k, FastEnhancer L/M/S/B/T 48k, DFN3 + residual filter
- **Wide Spectrum:** WebRTC HPF + NS very high, Residual filter (Wiener), Raw
- **Voice Enhancements:** Apple-inspired, Clear voice (auto level), Clear voice (full-range level)

## Building

Prerequisites: Visual Studio 2022 (MSVC + Windows SDK with C++/WinRT headers), CMake >= 3.20, Ninja. Optional for full installer: Inno Setup 6 (`winget install JRSoftware.InnoSetup`).

Fast build, tests, and staging (without downloading AI models/FFmpeg or building the installer):

```powershell
.\build.ps1 -SkipNative -SkipInstaller
```

Full build including native audio DLLs, all ONNX/DeepFilter models, tests, staging, and `dist\XPods-Setup.exe`:

```powershell
.\build.ps1
```

Staged output is written to `.build\publish\`.

## Tests

```powershell
.\build\xpods_tests.exe        # Phase 1: service & native helpers
.\build\xpods_core_tests.exe   # Phase 2: core, AAP & nearby proximity
.\build\xpods_audio_tests.exe  # Phase 3: DSP, modes, enhancements & codecs
.\build\xpods_ui_tests.exe     # Phase 4: theme, tray icons, sounds, hotkeys, all CUI pages & idle memory
```

To export headless RGBA PNG previews of sample UI screens:

```powershell
.\build\xpods_ui_tests.exe --dump-png .\screenshots
```

## License & Attribution

`XPods` is licensed under the **GNU General Public License v3.0** (`LICENSE`). Source: [0xramin/XPods](https://github.com/0xramin/XPods). Third-party components and licenses are listed in `THIRD-PARTY-NOTICES.txt`.

Not affiliated with Apple Inc. AirPods is a trademark of Apple Inc.
