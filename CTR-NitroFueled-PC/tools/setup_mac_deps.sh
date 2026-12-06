#!/usr/bin/env bash
# Bootstraps all macOS x86_64 (Rosetta 2) dependencies and header libraries required to compile
# and run CTR-NitroFueled-PC (sacredfire + libbbgpu.dylib) with Mesa KosmicKrisp / MoltenVK.
set -euo pipefail
export PATH="/usr/local/bin:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
cd -- "$(dirname -- "$0")/.."

echo "=== CTR Nitro-Fueled macOS x86_64 Dependency Bootstrapper ==="

# 1. Verify Rosetta 2 on Apple Silicon
if [[ $(uname -m) == arm64 ]] || [[ $(sysctl -n hw.optional.arm64 2>/dev/null || echo 0) == 1 ]]; then
    if ! /usr/bin/arch -x86_64 /usr/bin/true 2>/dev/null; then
        echo "Installing Rosetta 2..."
        softwareupdate --install-rosetta --agree-to-license
    else
        echo "[OK] Rosetta 2 is installed."
    fi
fi

# 2. Locate x86_64 Homebrew (/usr/local/bin/brew) or fallback to /opt/homebrew/bin/brew
X86_BREW="/usr/local/bin/brew"
ARM_BREW="/opt/homebrew/bin/brew"

if [[ -x "$X86_BREW" ]]; then
    echo "[OK] Found x86_64 Homebrew at $X86_BREW"
    BREW_CMD=(/usr/bin/arch -x86_64 "$X86_BREW")
elif [[ -x "$ARM_BREW" ]]; then
    echo "[WARN] x86_64 Homebrew (/usr/local/bin/brew) not found."
    echo "       For linking x86_64 libraries (SDL3, FFmpeg, fmt, zydis, xxhash, boost, vulkan-loader),"
    echo "       an x86_64 Homebrew installation in /usr/local is recommended."
    echo "       To install x86_64 Homebrew in Terminal, run:"
    echo '         arch -x86_64 /bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"'
    BREW_CMD=("$ARM_BREW")
else
    echo "[WARN] Homebrew not found in /usr/local or /opt/homebrew."
    echo "       To install x86_64 Homebrew in Terminal, run:"
    echo '         arch -x86_64 /bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"'
    BREW_CMD=()
fi

# 3. Install required Homebrew formulae individually (using prebuilt bottles so CLT version mismatches don't block the whole batch)
if (( ${#BREW_CMD[@]} )); then
    export HOMEBREW_NO_AUTO_UPDATE=1
    export HOMEBREW_NO_INSTALL_CLEANUP=1
    FORMULAE=(
        cmake
        ninja
        pkg-config
        python@3.12
        vulkan-headers
        vulkan-loader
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
    echo "Checking/installing Homebrew packages via ${BREW_CMD[*]}..."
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
            echo "Installing $pkg..."
            "${BREW_CMD[@]}" install "$pkg" || echo "[WARN] Could not install '$pkg' via Homebrew; continuing..."
        done
    fi
fi

# 4. Initialize git submodules (fsr-vulkan, imgui, LibAtrac9, magic_enum, miniz, xbyak)
# NOTE: Never use 'path' as a variable name in zsh/bash hybrids because zsh ties $path to $PATH!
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

# 5. Fetch & install header-only CMake dependencies (magic_enum, VulkanMemoryAllocator, xbyak, robin-map, zydis)
echo "Running tools/deps.sh..."
/bin/bash tools/deps.sh

# 6. Install x86_64 Mesa KosmicKrisp Vulkan 1.4 driver (required for VK_EXT_robustness2)
if [[ ! -f "$PWD/out/icd/libvulkan_kosmickrisp.dylib" || ! -f "$PWD/out/icd/kosmickrisp_mesa_icd.json" ]]; then
    echo "Downloading x86_64 Mesa KosmicKrisp Vulkan 1.4 driver into out/icd/..."
    mkdir -p "$PWD/out/icd"
    KK_ZIP="/tmp/shadps4-kosmickrisp-macos.zip"
    if curl -fSL "https://github.com/shadps4-emu/shadPS4/releases/download/v.0.21.0/shadps4-macos-sdl-0.21.0.zip" -o "$KK_ZIP"; then
        unzip -o -j "$KK_ZIP" libvulkan_kosmickrisp.dylib kosmickrisp_mesa_icd.json -d "$PWD/out/icd"
        rm -f "$KK_ZIP"
        echo "[OK] Installed KosmicKrisp driver into $PWD/out/icd/"
    else
        echo "[WARN] Failed to download KosmicKrisp driver; you can install it manually into $PWD/out/icd/."
    fi
else
    echo "[OK] KosmicKrisp driver already installed in $PWD/out/icd/."
fi

# 7. Cache offline PS4 NID symbol table (aerolib.inl) for bundling into the .app
if [[ ! -s "$PWD/out/aerolib.inl" ]]; then
    mkdir -p "$PWD/out"
    if [[ -s "$HOME/Library/Application Support/CTR-NitroFueled-Mac/out/aerolib.inl" ]]; then
        cp -f "$HOME/Library/Application Support/CTR-NitroFueled-Mac/out/aerolib.inl" "$PWD/out/aerolib.inl"
        echo "[OK] Cached aerolib.inl from Application Support into $PWD/out/aerolib.inl."
    elif curl -fSL "https://raw.githubusercontent.com/shadps4-emu/shadPS4/main/src/core/aerolib/aerolib.inl" -o "$PWD/out/aerolib.inl"; then
        echo "[OK] Downloaded aerolib.inl into $PWD/out/aerolib.inl."
    else
        echo "[WARN] Could not download aerolib.inl; runtime will fall back to compiled symbol table."
    fi
else
    echo "[OK] Offline aerolib.inl already cached in $PWD/out/aerolib.inl."
fi

# 8. Check for Vulkan ICDs (KosmicKrisp / MoltenVK)
echo "Checking Vulkan ICD manifests..."
ICD_FOUND=0
for dir in "$PWD/bin" "$PWD/out/icd" /usr/local/share/vulkan/icd.d /opt/homebrew/share/vulkan/icd.d /usr/local/etc/vulkan/icd.d /opt/homebrew/etc/vulkan/icd.d /Library/Vulkan/icd.d "$HOME/.local/share/vulkan/icd.d"; do
    if [[ -d "$dir" ]]; then
        for icd in "$dir"/*.json; do
            if [[ -f "$icd" ]]; then
                echo "[OK] Found Vulkan ICD: $icd"
                ICD_FOUND=1
            fi
        done
    fi
done

if (( ! ICD_FOUND )); then
    echo "[INFO] No Vulkan ICD manifest detected yet. Install molten-vk via Homebrew or place your KosmicKrisp ICD JSON in /usr/local/share/vulkan/icd.d/."
fi

echo "=== Bootstrap Complete! You can now build the app in Xcode (all dependencies bundle automatically) ==="
