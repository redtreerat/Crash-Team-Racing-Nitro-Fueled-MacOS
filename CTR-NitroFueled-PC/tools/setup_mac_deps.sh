#!/usr/bin/env bash
# Bootstraps all native Apple Silicon (arm64 — zero Rosetta 2) dependencies and header libraries
# required to compile and run CTR-NitroFueled-PC (sacredfire + libbbgpu.dylib) with Mesa KosmicKrisp.
set -euo pipefail
export PATH="/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
cd -- "$(dirname -- "$0")/.."

echo "=== CTR Nitro-Fueled Native Apple Silicon (arm64) Dependency Bootstrapper ==="

# 1. Enforce native Apple Silicon (arm64) without Rosetta 2
if [[ $(uname -s) != Darwin ]]; then
    echo "error: This script is for macOS Apple Silicon (arm64) only." >&2
    exit 1
fi
if [[ $(uname -m) != arm64 ]] || [[ $(sysctl -n sysctl.proc_translated 2>/dev/null || echo 0) == 1 ]]; then
    echo "error: Native Apple Silicon (arm64) without Rosetta 2 is required." >&2
    echo "       Rosetta 2 / x86_64 execution is not supported." >&2
    exit 1
fi
echo "[OK] Running natively on Apple Silicon (arm64, zero Rosetta 2)."

# 2. Locate native arm64 Homebrew (/opt/homebrew/bin/brew)
ARM_BREW="/opt/homebrew/bin/brew"
if [[ -x "$ARM_BREW" ]]; then
    echo "[OK] Found native arm64 Homebrew at $ARM_BREW"
    BREW_CMD=("$ARM_BREW")
else
    echo "[ERROR] Native arm64 Homebrew (/opt/homebrew/bin/brew) not found." >&2
    echo "        Install Homebrew natively on Apple Silicon:" >&2
    echo '          /bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"' >&2
    exit 1
fi

# 3. Install required native arm64 Homebrew formulae (including mesa for KosmicKrisp Vulkan 1.4)
export HOMEBREW_NO_AUTO_UPDATE=1
export HOMEBREW_NO_INSTALL_CLEANUP=1
FORMULAE=(
    cmake
    ninja
    pkg-config
    python@3.12
    vulkan-headers
    vulkan-loader
    mesa
    molten-vk
    glslang
    sdl3
    ffmpeg
    fmt
    boost
    xxhash
    zydis
    robin-map
)
echo "Checking/installing native arm64 Homebrew packages via ${BREW_CMD[*]}..."
MISSING_FORMULAE=()
for pkg in "${FORMULAE[@]}"; do
    if "${BREW_CMD[@]}" list --versions "$pkg" >/dev/null 2>&1; then
        echo "[OK] Homebrew package '$pkg' already installed."
    else
        MISSING_FORMULAE+=("$pkg")
    fi
done

if (( ${#MISSING_FORMULAE[@]} )); then
    for pkg in "${MISSING_FORMULAE[@]}"; do
        echo "Installing $pkg (arm64)..."
        "${BREW_CMD[@]}" install "$pkg" || echo "[WARN] Could not install '$pkg' via Homebrew; continuing..."
    done
fi

# 4. Initialize git submodules (fsr-vulkan, imgui, LibAtrac9, magic_enum, miniz)
if [[ -f .gitmodules ]]; then
    echo "Checking third-party sources..."
    fetch_subrepo() {
        local target_dir=$1 repo_url=$2 repo_branch=${3:-}
        if [[ ! -d "$target_dir" ]] || [[ -z $(/bin/ls -A "$target_dir" 2>/dev/null) ]]; then
            echo "Cloning $target_dir from $repo_url..."
            /bin/rm -rf "$target_dir"
            if [[ -n "$repo_branch" ]]; then
                git clone --depth 1 --branch "$repo_branch" "$repo_url" "$target_dir"
            else
                git clone --depth 1 "$repo_url" "$target_dir"
            fi
        else
            echo "[OK] $target_dir present."
        fi
    }
    fetch_subrepo gpu/third_party/fsr-vulkan https://github.com/FireBurn/FSR-Vulkan.git
    fetch_subrepo gpu/third_party/imgui https://github.com/ocornut/imgui.git
    fetch_subrepo third_party/LibAtrac9 https://github.com/Thealexbarney/LibAtrac9.git
    fetch_subrepo gpu/third_party/magic_enum https://github.com/Neargye/magic_enum.git
    fetch_subrepo gpu/third_party/miniz https://github.com/richgel999/miniz.git
    fetch_subrepo gpu/third_party/xbyak https://github.com/herumi/xbyak.git
fi

# 5. Fetch & install VulkanMemoryAllocator header into out/arm64/vma-include/
mkdir -p "$PWD/out/arm64/vma-include"
if [[ ! -f "$PWD/out/arm64/vma-include/vk_mem_alloc.h" ]]; then
    if [[ -f "$PWD/out/deps/prefix/include/vk_mem_alloc.h" ]]; then
        cp -f "$PWD/out/deps/prefix/include/vk_mem_alloc.h" "$PWD/out/arm64/vma-include/vk_mem_alloc.h"
    else
        echo "Running tools/deps.sh for header-only dependencies..."
        /bin/bash tools/deps.sh
        cp -f "$PWD/out/deps/prefix/include/vk_mem_alloc.h" "$PWD/out/arm64/vma-include/vk_mem_alloc.h"
    fi
fi
echo "[OK] vk_mem_alloc.h ready in out/arm64/vma-include/."

# 6. Cache offline PS4 NID symbol table (aerolib.inl)
if [[ ! -s "$PWD/out/arm64/aerolib.inl" ]]; then
    mkdir -p "$PWD/out/arm64" "$PWD/out"
    if [[ -s "$PWD/out/aerolib.inl" ]]; then
        cp -f "$PWD/out/aerolib.inl" "$PWD/out/arm64/aerolib.inl"
    elif [[ -s "$HOME/Library/Application Support/CTR-NitroFueled-Mac/out/aerolib.inl" ]]; then
        cp -f "$HOME/Library/Application Support/CTR-NitroFueled-Mac/out/aerolib.inl" "$PWD/out/arm64/aerolib.inl"
        cp -f "$PWD/out/arm64/aerolib.inl" "$PWD/out/aerolib.inl"
    elif curl -fSL "https://raw.githubusercontent.com/shadps4-emu/shadPS4/main/src/core/aerolib/aerolib.inl" -o "$PWD/out/arm64/aerolib.inl"; then
        cp -f "$PWD/out/arm64/aerolib.inl" "$PWD/out/aerolib.inl"
        echo "[OK] Downloaded aerolib.inl into $PWD/out/arm64/aerolib.inl."
    else
        echo "[WARN] Could not download aerolib.inl; runtime will fall back to compiled symbol table."
    fi
else
    echo "[OK] Offline aerolib.inl already cached."
fi

# 7. Check for native arm64 Vulkan ICDs (KosmicKrisp / MoltenVK)
echo "Checking native arm64 Vulkan ICD manifests..."
ICD_FOUND=0
for dir in "$PWD/out/arm64/icd" /opt/homebrew/share/vulkan/icd.d /opt/homebrew/etc/vulkan/icd.d; do
    if [[ -d "$dir" ]]; then
        for icd in "$dir"/*.json; do
            if [[ -f "$icd" ]]; then
                echo "[OK] Found arm64 Vulkan ICD: $icd"
                ICD_FOUND=1
            fi
        done
    fi
done

if [[ $ICD_FOUND -eq 0 ]]; then
    echo "[WARN] No native arm64 Vulkan ICD manifest found. Install Mesa KosmicKrisp with: brew install mesa"
fi

echo "=== Native Apple Silicon (arm64) bootstrap finished! Run ./build.sh to compile. ==="
