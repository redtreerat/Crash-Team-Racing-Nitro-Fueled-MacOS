# Crash Team Racing Nitro-Fueled — macOS (Native Apple Silicon)

![Status: Playable on Apple Silicon](https://img.shields.io/badge/Status-Playable%20on%20Apple%20Silicon-brightgreen)
![Platform: macOS 26+ (Apple Silicon arm64)](https://img.shields.io/badge/Platform-macOS%2026%2B%20(Apple%20Silicon%20arm64)-blue)
![Graphics: Mesa KosmicKrisp Vulkan 1.4](https://img.shields.io/badge/Graphics-Mesa%20KosmicKrisp%20Vulkan%201.4-orange)

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

A **100% native Apple Silicon (`arm64`)** macOS port and SwiftUI launcher for **Crash Team Racing Nitro-Fueled** (`CUSA13795` / `CUSA14876`, v01.21) with **zero Rosetta 2** — powered by a custom `Zydis`-to-`ARM64` `MAP_JIT` CPU backend and Mesa KosmicKrisp Vulkan 1.4-on-Metal, plus **RyuNET / OCTR online multiplayer**.

Based on [CTR-NitroFueled-PC](https://github.com/GetLostIn/CTR-NitroFueled-PC) (SacredFire / bbport) and [OCTR-NitroFueled-PC](https://github.com/Ryu7w7/OCTR-NitroFueled-PC) (RyuNET).

## Current Status: Playable (Native Apple Silicon — Zero Rosetta 2)

**Crash Team Racing Nitro-Fueled runs natively on Apple Silicon Macs with zero Rosetta 2!**

- **Verified On**: Apple M5 Pro, macOS 27.0.1, Native Apple Silicon (`arm64` `MAP_JIT`), Mesa KosmicKrisp Vulkan 1.4.363 (`VK_EXT_robustness2` over Metal 4)
- **Working**:
  - Native `arm64` dynamic recompiler (`src/jit_arm64.c`) executing PS4 x86-64 `eboot.bin` with zero Rosetta 2
  - Live Vulkan 1.4 rendering (1080p+ / 60 FPS unlock patch / FSR 3) via native `arm64` Mesa KosmicKrisp
  - **RyuNET Online Multiplayer** (Matchmaking, Private Rooms, Pit Stop, Friends, UDP NAT relay tunnel)
  - CoreAudio / FMOD audio & ATRAC9 decoding
  - Bink video playback (intros / cutscenes)
  - Keyboard and SDL3 gamepad input (with native macOS Cocoa/IOKit hotplug)
  - One-click dependency bootstrap, build, and launch from the SwiftUI macOS Launcher
  - **RecompLauncher support**: ships `recomplauncher.json`, headless `--prepare` / `--play` CLI mode, and portable `*-macos-arm64.zip` release packaging
- **Note on MoltenVK**: MoltenVK does not implement `VK_EXT_robustness2` (`robustBufferAccess2` / `nullDescriptor`), which `shadPS4`'s Vulkan 1.4 renderer requires. Native `arm64` **Mesa KosmicKrisp** (`brew install mesa`, macOS 26+ on Apple Silicon with Metal 4) is bundled and selected by default.

## Requirements

- **Apple Silicon Mac** (M1–M5) running **macOS 26 (Tahoe) or later** (native `arm64` only — Intel Macs and Rosetta 2 are unsupported)
- **Xcode** (to build and run the SwiftUI launcher) and native `arm64` **Homebrew** in `/opt/homebrew`
- A legitimate decrypted PS4 dump of **Crash Team Racing Nitro-Fueled** (`CUSA13795` or `CUSA14876`, update `01.21`)

## Quick Start

1. Open `Crash Team Racing Nitro Fueled MacOS.xcodeproj` in Xcode and run the app (⌘R).
2. Go to the **Mac Port & Build** tab and click:
   1. **Bootstrap arm64 Deps** (installs native `arm64` Homebrew packages including `mesa`, `sdl3`, `zydis`, `ffmpeg`, `fmt`, `boost`, third-party submodules, and headers).
   2. **Build Native arm64 Runtime** (compiles `out/arm64/libbbgpu.dylib`, `out/arm64/bb-gpu-capabilities`, and `out/arm64/sacredfire`).
3. Go to the **Play** tab, select your decrypted CTR Nitro-Fueled game folder, and click **Play**.
4. *(Optional)* Open the **Online (RyuNET)** tab, enter a unique nickname, enable Online Multiplayer, and race online.

To build self-contained release packages (`dist/Crash-Team-Racing-Nitro-Fueled-macos-arm64.zip` and `.dmg`), run:

```bash
./packaging/macos/build_dmg.sh
```

## Architecture & Highlights

- **Native SwiftUI macOS Launcher (`Crash Team Racing Nitro Fueled MacOS`)**:
  - One-click **arm64 Setup**, **Engine Build**, and **Launch** workflow.
  - Complete GUI for **Online (RyuNET)**, **Display & Graphics** (Resolution, Aspect Ratio 16:9 / 21:9 / 32:9, Upscaling / FSR3, Frame Generation, 60 FPS / 120 FPS patches), **Controls & Gamepads**, **Mods & Patches**, and **DLC & Save Management**.
- **Native Apple Silicon `arm64` Runtime (`CTR-NitroFueled-PC/src/`)**:
  - Custom `Zydis`-to-`ARM64` `MAP_JIT` dynamic recompiler (`src/jit_arm64.c`) with block chaining, fast HLE thunks, and ARM64 SRT walker (`gpu/`).
  - Main-thread Cocoa/AppKit SDL3 event pump (`Thread 0`) paired with a 16 MiB background pthread running the PS4 `eboot.bin`.
  - macOS-safe SDL3 gamepad polling (`src/runtime_pad.c`) preserving main-thread `IOHIDManager` / `GCController` run-loop ownership.
  - Full RyuNET online stack (`runtime_net*.c`, `runtime_http.c`, `runtime_np_online.c`, `runtime_friends.c`, `runtime_party_server.c`).
- **Vulkan / KosmicKrisp GPU Layer (`CTR-NitroFueled-PC/gpu/`)**:
  - `CAMetalLayer`-backed SDL3 window creation (`gpu/shim/window.cpp`, `gpu/shim/bbgpu.cpp`).
  - Persistent `dlopen` Vulkan loader & automatic native `arm64` KosmicKrisp ICD discovery (`vk_platform.cpp`, `run.py`).
  - `VK_KHR_portability_enumeration` and `VK_KHR_portability_subset` support with dynamic buffer arena sizing for Metal buffer limits (`gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp`).

## Contributors

- **Ace The Squirrel** ([@redtreerat](https://github.com/redtreerat))
- **Google Antigravity** — AI Pair Programmer & macOS Porting Engineer (Google DeepMind)
- **GetLostIn & SacredFire Contributors** — Upstream [CTR-NitroFueled-PC](https://github.com/GetLostIn/CTR-NitroFueled-PC) & [shadPS4](https://github.com/shadps4-emu/shadPS4)
- **Ryu7w7** — [OCTR-NitroFueled-PC](https://github.com/Ryu7w7/OCTR-NitroFueled-PC) (RyuNET Online Multiplayer)
