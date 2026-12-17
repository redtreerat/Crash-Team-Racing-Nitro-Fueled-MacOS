# Crash Team Racing Nitro-Fueled — macOS (Native Apple Silicon)

![Status: Playable on Apple Silicon](https://img.shields.io/badge/Status-Playable%20on%20Apple%20Silicon-brightgreen)
![Platform: macOS 26+ (Apple Silicon arm64)](https://img.shields.io/badge/Platform-macOS%2026%2B%20(Apple%20Silicon%20arm64)-blue)
![Graphics: Mesa KosmicKrisp Vulkan 1.4](https://img.shields.io/badge/Graphics-Mesa%20KosmicKrisp%20Vulkan%201.4-orange)

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

A **100% native Apple Silicon (`arm64`)** self-contained macOS app and SwiftUI launcher for **Crash Team Racing Nitro-Fueled** (`CUSA13795` / `CUSA14876`, v01.21) with **zero Rosetta 2** and **all dependencies built in** — powered by a custom `Zydis`-to-`ARM64` `MAP_JIT` CPU backend and bundled Mesa KosmicKrisp Vulkan 1.4-on-Metal, plus **RyuNET / OCTR online multiplayer**.

Based on [CTR-NitroFueled-PC](https://github.com/GetLostIn/CTR-NitroFueled-PC) (SacredFire / bbport) and [OCTR-NitroFueled-PC](https://github.com/Ryu7w7/OCTR-NitroFueled-PC) (RyuNET).

## Current Status: Playable (Native Apple Silicon — Zero Rosetta 2)

**Crash Team Racing Nitro-Fueled runs natively on Apple Silicon Macs with zero Rosetta 2 and zero external dependencies to install!**

- **Verified On**: Apple M5 Pro, macOS 27.0.1, Native Apple Silicon (`arm64` `MAP_JIT`), bundled Mesa KosmicKrisp Vulkan 1.4.363 (`VK_EXT_robustness2` over Metal 4)
- **Working**:
  - Self-contained `.app` bundle with all native `arm64` dependencies built in (Mesa KosmicKrisp Vulkan 1.4, SDL3, FFmpeg, Zydis, standalone Python 3.12, and all dylibs) — no Homebrew, Xcode, or Rosetta 2 required
  - Native `arm64` dynamic recompiler (`src/jit_arm64.c`) executing PS4 x86-64 `eboot.bin` with zero Rosetta 2
  - Live Vulkan 1.4 rendering (1080p+ / 60 FPS unlock patch / FSR 3) via bundled native `arm64` Mesa KosmicKrisp
  - **RyuNET Online Multiplayer** (Matchmaking, Private Rooms, Pit Stop, Friends, UDP NAT relay tunnel)
  - CoreAudio / FMOD audio & ATRAC9 decoding
  - Bink video playback (intros / cutscenes)
  - Keyboard and SDL3 gamepad input (with native macOS Cocoa/IOKit hotplug)
  - **RecompLauncher support**: ships `recomplauncher.json`, headless `--prepare` / `--play` CLI mode, and portable `*-macos-arm64.zip` release packaging
- **Note on MoltenVK**: MoltenVK does not implement `VK_EXT_robustness2` (`robustBufferAccess2` / `nullDescriptor`), which `shadPS4`'s Vulkan 1.4 renderer requires. Native `arm64` **Mesa KosmicKrisp** (macOS 26+ on Apple Silicon with Metal 4) is bundled inside the app and selected automatically.

## Requirements

- **Apple Silicon Mac** (M1–M5) running **macOS 26 (Tahoe) or later** (native `arm64` only — Intel Macs and Rosetta 2 are not used or supported)
- A legitimate decrypted PS4 dump of **Crash Team Racing Nitro-Fueled** (`CUSA13795` or `CUSA14876`, update `01.21`)
- *(No Homebrew, Xcode, Python, or Rosetta 2 installation required — all runtime dependencies are bundled inside the `.app`)*

## Quick Start

1. Download the latest **`Crash-Team-Racing-Nitro-Fueled-macOS.dmg`** from [Releases](https://github.com/redtreerat/Crash-Team-Racing-Nitro-Fueled-MacOS/releases) (or install directly through [RecompLauncher](https://recomplauncher.com)).
2. Open the `.dmg` and drag **Crash Team Racing Nitro-Fueled.app** into your **Applications** folder.
   - Everything needed to run the game (native `arm64` runtime, Mesa KosmicKrisp Vulkan 1.4 driver, SDL3, FFmpeg, and standalone Python 3.12) is already built into the app — no Rosetta 2 or external dependency setup is required.
3. Launch **Crash Team Racing Nitro-Fueled.app**.
   - If macOS Gatekeeper blocks the first launch of an ad-hoc signed app, right-click the app and choose **Open**, or run:
     ```bash
     xattr -cr "/Applications/Crash Team Racing Nitro-Fueled.app"
     ```
4. In the **Play** tab, select your decrypted CTR Nitro-Fueled game folder (`CUSA13795` / `CUSA14876`, v01.21) and click **Play**.
5. *(Optional)* Open the **Online (RyuNET)** tab, enter a unique nickname, enable Online Multiplayer, and race online.

## Building from Source (Developers)

If you want to modify and compile the native `arm64` engine or SwiftUI launcher yourself, you will need **Xcode** and native `arm64` **Homebrew** (`/opt/homebrew`):

1. Open `Crash Team Racing Nitro Fueled MacOS.xcodeproj` in Xcode and run the app (⌘R), or build the native `arm64` engine directly:
   ```bash
   ./CTR-NitroFueled-PC/tools/setup_mac_deps.sh
   ./CTR-NitroFueled-PC/build.sh
   ```
2. To build self-contained release packages (`dist/Crash-Team-Racing-Nitro-Fueled-macOS.dmg` and `dist/Crash-Team-Racing-Nitro-Fueled-macos-arm64.zip`), run:
   ```bash
   ./packaging/macos/build_dmg.sh
   ```

## Architecture & Highlights

- **Native SwiftUI macOS Launcher (`Crash Team Racing Nitro Fueled MacOS`)**:
  - Self-contained drag-and-drop `.app` with bundled native `arm64` runtime and dependencies.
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

## Android (experimental)

An Android port lives in [`android/`](android/) on the `android-port` branch. It shares this engine: the same ARM64 translator, runtime and Vulkan renderer, with a launcher app, touch controls and controller support.

- **Status**: builds in GitHub Actions, and the ARM64 translator tests pass on ARM Linux. **Starting the game on a real phone has not been confirmed yet.** Online play is off.
- **Needs**: Android 11+, 64-bit ARM, Vulkan 1.3 with `VK_EXT_robustness2`, BC texture support, 8 GB+ of memory, and your own decrypted v01.21 dump.
- **Build**: `ANDROID_NDK_HOME=... android/build_deps.sh`, then `gradle -p android :app:assembleRelease`.
- **Signing**: CI builds use a throwaway debug key, so a newer build needs the old one uninstalled first (this deletes its saves; copy them first). Set `CTR_KEYSTORE` and its passwords for a permanent key.
- **Web page**: [`docs/`](docs/), for GitHub Pages.

## Contributors

- **Ace The Squirrel** ([@redtreerat](https://github.com/redtreerat))
- **Google Antigravity** — AI Pair Programmer & macOS Porting Engineer (Google DeepMind)
- **Claude** — AI Pair Programmer & macOS Porting Engineer (Anthropic)
- **GetLostIn & SacredFire Contributors** — Upstream [CTR-NitroFueled-PC](https://github.com/GetLostIn/CTR-NitroFueled-PC) & [shadPS4](https://github.com/shadps4-emu/shadPS4)
- **Ryu7w7** — [OCTR-NitroFueled-PC](https://github.com/Ryu7w7/OCTR-NitroFueled-PC) (RyuNET Online Multiplayer)
