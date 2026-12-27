#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
mkdir -p out
# Windows: MSYS2 CLANG64 (packages in packaging/windows/README.md). The GPU library is static
# there and CMake links sacredfire.exe as well; no PGO (GCC-only flags), LTO off by default.
case $(uname -s) in
MINGW*|MSYS*)
    # shellcheck source=msys2-env.sh
    source ./msys2-env.sh
    for tool in clang cmake ninja pkg-config; do
        command -v "$tool" >/dev/null || { echo "Need $tool from MSYS2 CLANG64 (packaging/windows/README.md)." >&2; exit 1; }
    done
    if [[ ! -f gpu/third_party/fsr-vulkan/CMakeLists.txt || ! -f gpu/third_party/imgui/imgui.h ||
          ! -f gpu/third_party/xbyak/xbyak/xbyak.h ]]; then
        git submodule update --init --recursive
    fi
    for patch in gpu/patches/fsr-vulkan/*.patch; do
        if ! git -C gpu/third_party/fsr-vulkan apply --reverse --check "$PWD/$patch" 2>/dev/null; then
            git -C gpu/third_party/fsr-vulkan apply "$PWD/$patch"
        fi
    done
    cmake -S gpu -B out/gpu -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBB_PGO=off \
        -DBB_LTO="${BB_LTO:-OFF}" -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ >/dev/null
    echo "GPU library and loader: LTO ${BB_LTO:-OFF}"
    if ! ninja -C out/gpu sacredfire bb-gpu-capabilities ctr-launcher > out/gpu-build.log 2>&1; then
        grep -v '^\[' out/gpu-build.log | tail -40 >&2
        echo 'Build failed (full log: out/gpu-build.log)' >&2; exit 1
    fi
    cp out/gpu/sacredfire.exe out/gpu/bb-gpu-capabilities.exe out/gpu/CTR-NitroFueled-PC.exe out/
    version=$(git describe --tags --match 'v*' --always 2>/dev/null || echo unknown)
    printf '%s-windows\n' "$version" > out/VERSION
    echo "Built $PWD/out/sacredfire.exe ($(cat out/VERSION))"
    exit 0
    ;;
esac

# macOS builds are native Apple Silicon (arm64) ONLY — zero Rosetta 2 / x86_64
if [[ $(uname -s) == Darwin ]]; then
    if [[ ${BB_ARCH:-arm64} != arm64 ]]; then
        echo 'error: macOS builds are native Apple Silicon (arm64) only. Rosetta 2 / x86_64 is not supported.' >&2
        exit 1
    fi
    if [[ $(/usr/sbin/sysctl -n hw.optional.arm64 2>/dev/null || echo 0) != 1 && $(uname -m) != arm64* ]]; then
        echo 'error: Apple Silicon (arm64) is required to build on macOS. Intel / Rosetta 2 is not supported.' >&2
        exit 1
    fi
    if [[ $(/usr/sbin/sysctl -n sysctl.proc_translated 2>/dev/null || echo 0) == 1 ]]; then
        exec /usr/bin/arch -arm64 /bin/bash "$0" "$@"
    fi
    export PATH="/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
    mkdir -p out/arm64 out/arm64/vma-include pgo
    if [[ ! -f out/arm64/vma-include/vk_mem_alloc.h ]]; then
        if [[ -f out/deps/prefix/include/vk_mem_alloc.h ]]; then
            cp out/deps/prefix/include/vk_mem_alloc.h out/arm64/vma-include/vk_mem_alloc.h
        else
            bash tools/deps.sh
            cp out/deps/prefix/include/vk_mem_alloc.h out/arm64/vma-include/vk_mem_alloc.h
        fi
    fi
    export PKG_CONFIG_PATH="/opt/homebrew/lib/pkgconfig:/opt/homebrew/share/pkgconfig"
    for tool in pkg-config cmake ninja; do
        command -v "$tool" >/dev/null || { echo "Need arm64 $tool in /opt/homebrew/bin (brew install $tool)." >&2; exit 1; }
    done
    if ! pkg-config --exists vulkan sdl3; then
        echo 'Need arm64 vulkan-loader and sdl3 in /opt/homebrew (brew install vulkan-loader vulkan-headers sdl3 mesa zydis robin-map).' >&2
        exit 1
    fi
    if [[ ! -f /opt/homebrew/include/Zydis/Zydis.h ]]; then
        echo 'Need arm64 zydis in /opt/homebrew (brew install zydis).' >&2
        exit 1
    fi
    if [[ ! -f gpu/third_party/fsr-vulkan/CMakeLists.txt || ! -f gpu/third_party/imgui/imgui.h ]]; then
        git submodule update --init --recursive 2>/dev/null || bash tools/setup_mac_deps.sh
    fi
    find gpu/third_party/fsr-vulkan -name '*.rej' -o -name '*.orig' -delete 2>/dev/null || true
    if ! grep -q "colorHudless" gpu/third_party/fsr-vulkan/include/ffx_vk_fsr3_3_1_5_bridge.h 2>/dev/null; then
        for patch_file in gpu/patches/fsr-vulkan/*.patch; do
            patch -d gpu/third_party/fsr-vulkan -p1 --batch --forward -s < "$PWD/$patch_file" || true
        done
    fi
    VMA_NO_SPACE="/tmp/ctr-nf-arm64-vma"
    ln -sfn "$PWD/out/arm64/vma-include" "$VMA_NO_SPACE"
    arm64_lto="${BB_LTO:-ON}"
    arm64_lto_flag=""
    if [[ "$arm64_lto" == "ON" ]]; then
        arm64_lto_flag="-flto=thin"
    fi
    cmake -S gpu -B out/arm64/gpu -G Ninja \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DCMAKE_OSX_ARCHITECTURES=arm64 \
        -DCMAKE_PREFIX_PATH="/opt/homebrew" \
        -DCMAKE_IGNORE_PREFIX_PATH="/usr/local" \
        -DBB_PGO=off -DBB_LTO=OFF \
        -DBoost_NO_BOOST_CMAKE=ON -DBoost_INCLUDE_DIR=/opt/homebrew/include \
        -DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O3 -g -DNDEBUG" \
        -DCMAKE_C_FLAGS_RELWITHDEBINFO="-O3 -g -DNDEBUG" \
        -DCMAKE_CXX_FLAGS="-mcpu=apple-m1 $arm64_lto_flag -I$VMA_NO_SPACE -I/opt/homebrew/include" \
        -DCMAKE_C_FLAGS="-mcpu=apple-m1 $arm64_lto_flag -I$VMA_NO_SPACE -I/opt/homebrew/include" \
        -DCMAKE_SHARED_LINKER_FLAGS="$arm64_lto_flag -Wl,-headerpad_max_install_names" \
        -DCMAKE_EXE_LINKER_FLAGS="$arm64_lto_flag" >/dev/null
    echo "GPU library (native arm64): -O3 -mcpu=apple-m1, ThinLTO $arm64_lto"
    if ! ninja -C out/arm64/gpu bbgpu > out/arm64/gpu-build.log 2>&1; then
        grep -v '^\[' out/arm64/gpu-build.log | tail -40 >&2
        echo 'Native arm64 GPU library build failed (full log: out/arm64/gpu-build.log)' >&2; exit 1
    fi
    CC=${CC:-cc}
    read -r -a includes <<< "$(pkg-config --cflags vulkan sdl3)"
    read -r -a libraries <<< "$(pkg-config --libs vulkan sdl3)"
    arm64_opt=(-O3 -mcpu=apple-m1)
    cflags=(-arch arm64 -D_XOPEN_SOURCE=700 -D_DARWIN_C_SOURCE=1 -Wno-unknown-warning-option -Wno-unused-but-set-global -Wno-format -Wno-unused-function)
    gpu=(-Lout/arm64/gpu -lbbgpu -Wl,-headerpad_max_install_names -Wl,-rpath,@executable_path/gpu -Wl,-rpath,"$PWD/out/arm64/gpu" -Wl,-rpath,/opt/homebrew/lib -Wl,-export_dynamic)
    jit_libs=(-L/opt/homebrew/lib -lZydis -lZycore)
    usb_frameworks=(-framework IOKit -framework CoreFoundation)
    runtime=(src/runtime*.c src/compat_mac.c out/arm64/jit_arm64.o)
    "$CC" -std=c11 "${arm64_opt[@]}" -g -Wall -Wextra -Werror -arch arm64 -D_DARWIN_C_SOURCE=1 -I/opt/homebrew/include -Isrc -c src/jit_arm64.c -o out/arm64/jit_arm64.o
    atrac9=(third_party/LibAtrac9/C/src/*.c)
    if [[ ! -f out/arm64/libatrac9.a || build.sh -nt out/arm64/libatrac9.a || -n $(find third_party/LibAtrac9/C/src -newer out/arm64/libatrac9.a -name '*.c') ]]; then
        rm -rf out/arm64/atrac9 && mkdir -p out/arm64/atrac9
        for source in "${atrac9[@]}"; do "$CC" -std=c99 "${arm64_opt[@]}" -g -w -arch arm64 -c "$source" -o "out/arm64/atrac9/$(basename "${source%.c}").o"; done
        ar rcs out/arm64/libatrac9.a out/arm64/atrac9/*.o
    fi
    content_key_flags=()
    if [[ -n ${SACREDFIRE_CONTENT_KEY_FILE:-} && -f ${SACREDFIRE_CONTENT_KEY_FILE:-} ]]; then
        python3 - "${SACREDFIRE_CONTENT_KEY_FILE}" out/arm64/content_key.h <<'PYKEY'
import os, sys
raw = open(sys.argv[1], "rb").read()
if len(raw) != 32:
    raise SystemExit(f"SACREDFIRE_CONTENT_KEY_FILE must be 32 bytes, got {len(raw)}")
mask = os.urandom(32)
masked = bytes(a ^ b for a, b in zip(raw, mask))
fmt = lambda bs: ", ".join(f"0x{b:02x}" for b in bs)
with open(sys.argv[2], "w") as out:
    out.write(f"static const uint8_t content_key_a[32] = {{{fmt(masked)}}};\n")
    out.write(f"static const uint8_t content_key_b[32] = {{{fmt(mask)}}};\n")
PYKEY
        content_key_flags=(-DHAVE_CONTENT_KEY -Iout/arm64)
        echo "Content key: embedded from SACREDFIRE_CONTENT_KEY_FILE"
    fi
    "$CC" -std=c11 "${arm64_opt[@]}" -g -Wall -Wextra -Werror "${cflags[@]}" ${content_key_flags[@]+"${content_key_flags[@]}"} -pthread -I/opt/homebrew/include "${includes[@]}" -I. -Isrc \
        src/probe.c "${runtime[@]}" src/cpu_check.c src/vulkan_smoke.c out/arm64/libatrac9.a -lm \
        "${gpu[@]}" "${jit_libs[@]}" "${libraries[@]}" -o out/arm64/sacredfire
    echo "Built $PWD/out/arm64/sacredfire (native arm64, zero Rosetta 2)"
    version=$(git describe --tags --match 'v*' --always 2>/dev/null || echo unknown)
    git update-index -q --refresh 2>/dev/null || true
    if ! git diff-index --quiet --ignore-submodules=dirty HEAD -- 2>/dev/null; then version="$version-dirty"; fi
    version="$version-macos-arm64"
    printf '%s\n' "$version" > out/arm64/VERSION
    echo "Version: $version (out/arm64/VERSION)"
    "$CC" -std=c11 "${arm64_opt[@]}" -Wall -Wextra -Werror "${cflags[@]}" -pthread -Isrc -Wl,-headerpad_max_install_names "${includes[@]}" tools/gpu_capabilities.c src/pad_usb_mac.c "${libraries[@]}" "${usb_frameworks[@]}" -o out/arm64/bb-gpu-capabilities
    if [[ ${1:-} == --test ]]; then
        "$CC" -std=c11 "${arm64_opt[@]}" -g -Wall -Wextra -Werror -arch arm64 -D_DARWIN_C_SOURCE=1 -pthread -I/opt/homebrew/include -Isrc \
            tests/test_jit_arm64.c out/arm64/jit_arm64.o "${jit_libs[@]}" -Wl,-rpath,/opt/homebrew/lib -lm -o out/arm64/test-jit-arm64
        out/arm64/test-jit-arm64
        "$CC" -std=c11 "${arm64_opt[@]}" -g -Wall -Wextra -Werror "${cflags[@]}" -pthread "${includes[@]}" -I. -Isrc tests/test_pad.c src/pad_usb_mac.c "${libraries[@]}" "${usb_frameworks[@]}" -o out/arm64/pad-test
        out/arm64/pad-test
        "$CC" -std=c11 "${arm64_opt[@]}" -g -Wall -Wextra -Werror "${cflags[@]}" -pthread -I/opt/homebrew/include -I. -Isrc tests/test_runtime.c "${runtime[@]}" out/arm64/libatrac9.a -lm "${gpu[@]}" "${jit_libs[@]}" "${libraries[@]}" -o out/arm64/runtime-test
        out/arm64/runtime-test
        "$CC" -std=c11 "${arm64_opt[@]}" -g -Wall -Wextra -Werror "${cflags[@]}" ${content_key_flags[@]+"${content_key_flags[@]}"} -pthread -Isrc tests/test_file_mods.c src/runtime_content_crypt.c -o out/arm64/file-mods-test
        out/arm64/file-mods-test
        "$CC" -std=c11 "${arm64_opt[@]}" -g -Wall -Wextra -Werror "${cflags[@]}" -pthread -I/opt/homebrew/include -I. -Isrc tests/test_sema.c "${runtime[@]}" out/arm64/libatrac9.a -lm "${gpu[@]}" "${jit_libs[@]}" "${libraries[@]}" -o out/arm64/sema-test
        out/arm64/sema-test
        "$CC" -std=c11 -D_GNU_SOURCE "${arm64_opt[@]}" -g -Wall -Wextra -Werror "${cflags[@]}" -I. -Isrc tests/test_content.c src/runtime_content.c -o out/arm64/content-test
        out/arm64/content-test
        if [[ -f tests/test_patches.c && -f src/runtime_patches.c ]]; then
            "$CC" -std=c11 "${arm64_opt[@]}" -g -Wall -Wextra -Werror "${cflags[@]}" -I. -Isrc tests/test_patches.c src/runtime_patches.c -o out/arm64/patches-test
            out/arm64/patches-test
        fi
        if [[ -f tests/test_ultrawide.py ]]; then python3 tests/test_ultrawide.py; fi
        ninja -C out/arm64/gpu motion-history-test motion-shader-test ui-composition-test scene-resolution-test taa-shader-test camera-motion-test settings-test
        out/arm64/gpu/motion-history-test
        out/arm64/gpu/motion-shader-test
        out/arm64/gpu/ui-composition-test
        if [[ -z ${VK_DRIVER_FILES:-} && -f /opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json ]]; then
            export VK_DRIVER_FILES=/opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json
            export VK_ICD_FILENAMES="$VK_DRIVER_FILES"
        fi
        out/arm64/gpu/scene-resolution-test
        out/arm64/gpu/taa-shader-test
        out/arm64/gpu/camera-motion-test
        out/arm64/gpu/settings-test
    fi
    exit 0
fi

export PATH="$PWD/out/deps/prefix/bin:/usr/local/bin:/opt/homebrew/bin:$PATH"
# SacredFire: header-only and local libraries in out/deps/prefix; use a space-free symlink on
# macOS so pkg-config and CMake's FindPkgConfig never split paths containing spaces.
if [[ $(uname -s) == Darwin ]]; then
    DEPS_NO_SPACE="/tmp/ctr-nf-mac-deps"
    ln -sfn "$PWD/out/deps/prefix" "$DEPS_NO_SPACE"
    export DEPS_PREFIX="$DEPS_NO_SPACE"
else
    DEPS_NO_SPACE="$PWD/out/deps/prefix"
fi
if [[ ! -f out/deps/prefix/include/vk_mem_alloc.h ]]; then bash tools/deps.sh; fi
if [[ $(uname -s) == Darwin && -d out/deps/prefix ]]; then
    # If header-only boost is installed in /opt/homebrew/opt/boost, symlink its boost/ headers and
    # cmake config into out/deps/prefix so we never need /opt/homebrew/include on the compiler path
    # (which would otherwise shadow out/deps/prefix/include/fmt with arm64 Homebrew's fmt).
    if [[ ! -e out/deps/prefix/include/boost && -d /opt/homebrew/opt/boost/include/boost ]]; then
        ln -sfn /opt/homebrew/opt/boost/include/boost out/deps/prefix/include/boost
    fi
    # Provide a dedicated -I directory containing only the bundled fmt headers so Apple Clang's
    # default /usr/local/include (which may have a newer Homebrew fmt v12) never shadows the
    # bundled fmt v11 static library, while newer /usr/local/include/vulkan headers still win.
    if [[ -d out/deps/prefix/include/fmt ]]; then
        mkdir -p out/deps/prefix/fmt-include
        ln -sfn "$DEPS_NO_SPACE/include/fmt" out/deps/prefix/fmt-include/fmt
    fi
    for pc in out/deps/prefix/lib/pkgconfig/*.pc out/deps/prefix/share/pkgconfig/*.pc; do
        [[ -f "$pc" ]] || continue
        sed -i '' -E "s|^prefix=.*|prefix=$DEPS_NO_SPACE|g; s|^exec_prefix=/.*|exec_prefix=\${prefix}|g; s|^includedir=/.*|includedir=$DEPS_NO_SPACE/include|g" "$pc"
    done
    # Only include x86_64 prefixes ($DEPS_NO_SPACE and /usr/local); exclude /opt/homebrew (arm64)
    # so headers like fmt from /opt/homebrew/include never shadow out/deps/prefix/include/fmt (v11).
    export PKG_CONFIG_PATH="$DEPS_NO_SPACE/lib/pkgconfig:$DEPS_NO_SPACE/share/pkgconfig:/usr/local/lib/pkgconfig:/usr/local/share/pkgconfig"
    export CMAKE_PREFIX_PATH="$DEPS_NO_SPACE:/usr/local"
else
    export CMAKE_PREFIX_PATH="$DEPS_NO_SPACE:/usr/local:/opt/homebrew${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
fi
if [[ -z ${CC:-} ]]; then
    CC=$(command -v cc || command -v gcc || true)
    if [[ -z $CC ]]; then
        for candidate in /nix/store/*-gcc-wrapper-*/bin/gcc; do
            if [[ -x $candidate ]]; then CC=$candidate; break; fi
        done
    fi
fi
if [[ -z $CC ]]; then echo 'Install GCC/Clang or set CC.' >&2; exit 1; fi
# Dependencies come from pkg-config (Vulkan loader/headers, SDL3). On NixOS the
# environment is provided by shell.nix; re-enter it automatically if needed.
if ! { command -v pkg-config >/dev/null && pkg-config --exists vulkan sdl3 && command -v cmake >/dev/null && command -v ninja >/dev/null; }; then
    if [[ -z ${BB_IN_NIX_SHELL:-} ]] && command -v nix-shell >/dev/null; then
        exec env BB_IN_NIX_SHELL=1 nix-shell shell.nix --run "bash build.sh $*"
    fi
    echo 'Need pkg-config with vulkan and sdl3, cmake and ninja (see shell.nix).' >&2; exit 1
fi
read -r -a includes <<< "$(pkg-config --cflags vulkan sdl3)"
read -r -a libraries <<< "$(pkg-config --libs vulkan sdl3)"
# GPU library (shadPS4 video core + drivers), built by CMake into out/gpu/libbbgpu.so (or .dylib on macOS).\n# BB_PGO: generate (instrumented build that writes pgo/ while the game runs), use, off.
# Default: use the profile in pgo/ when there is one. BB_LTO=OFF disables link-time optimization.
pgo=${BB_PGO:-}
if [[ -z $pgo ]]; then
    if [[ -n $(find pgo -name '*.gcda' -print -quit 2>/dev/null) ]]; then pgo=use; else pgo=off; fi
fi
mkdir -p pgo
# Submodules (git clone --recursive, or: git submodule update --init) and this port's changes
# to FSR-Vulkan (gpu/patches/fsr-vulkan), applied to its working tree once.
if [[ ! -f gpu/third_party/fsr-vulkan/CMakeLists.txt || ! -f gpu/third_party/imgui/imgui.h ]]; then
    git submodule update --init --recursive 2>/dev/null || bash tools/setup_mac_deps.sh
fi
# Apply FSR-Vulkan patches only if not already applied (patch 0006 adds colorHudless to bridge.h).
find gpu/third_party/fsr-vulkan -name '*.rej' -o -name '*.orig' -delete 2>/dev/null || true
if ! grep -q "colorHudless" gpu/third_party/fsr-vulkan/include/ffx_vk_fsr3_3_1_5_bridge.h 2>/dev/null; then
    for patch_file in gpu/patches/fsr-vulkan/*.patch; do
        patch -d gpu/third_party/fsr-vulkan -p1 --batch --forward -s < "$PWD/$patch_file" || true
    done
fi
is_darwin=0
if [[ $(uname -s) == Darwin ]]; then
    is_darwin=1
    lto_default=OFF
    cmake_extra=(-DCMAKE_OSX_ARCHITECTURES=x86_64 -DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew -DCMAKE_FIND_NO_INSTALL_PREFIX=ON -DBoost_NO_BOOST_CMAKE=ON -DBoost_INCLUDE_DIR="$DEPS_NO_SPACE/include")
    # Remove stale CMakeCache.txt if the project folder was moved, still has split paths, or pulled /opt/homebrew
    if [[ -f out/gpu/CMakeCache.txt ]] && { ! grep -Fq "$PWD/gpu" out/gpu/CMakeCache.txt || grep -Fq "/Documents/Crash;" out/gpu/CMakeCache.txt || grep -Fq "/opt/homebrew/include" out/gpu/CMakeCache.txt; }; then
        rm -rf out/gpu
    fi
else
    lto_default=ON
    cmake_extra=()
fi
cmake -S gpu -B out/gpu -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBB_PGO="$pgo" \
    -DBB_LTO="${BB_LTO:-$lto_default}" -DBB_PGO_DIR="$PWD/pgo" ${cmake_extra[@]+"${cmake_extra[@]}"} >/dev/null
echo "GPU library: PGO $pgo, LTO ${BB_LTO:-$lto_default}"
# A failed GPU build must stop here: an older libbbgpu.so would otherwise be used silently.
if ! ninja -C out/gpu bbgpu > out/gpu-build.log 2>&1; then
    grep -v '^\[' out/gpu-build.log | tail -40 >&2
    echo 'GPU library build failed (full log: out/gpu-build.log)' >&2; exit 1
fi
if (( is_darwin )); then
    cflags=(-arch x86_64 -D_XOPEN_SOURCE=700 -D_DARWIN_C_SOURCE=1 -Wno-unknown-warning-option -Wno-unused-but-set-global -Wno-format -Wno-unused-function)
    pie_flags=()
    gpu=(-Lout/gpu -lbbgpu -Wl,-rpath,@executable_path/gpu -Wl,-rpath,"$PWD/out/gpu" -Wl,-rpath,"$PWD/out/deps/prefix/lib" -Wl,-export_dynamic)
    runtime=(src/runtime*.c src/compat_mac.c)
else
    # $ORIGIN/gpu: packaged copies keep the library next to the binary without patching it.
    cflags=()
    pie_flags=(-no-pie)
    gpu=(-Lout/gpu -lbbgpu -Wl,-rpath,'$ORIGIN/gpu' -Wl,-rpath,"$PWD/out/gpu" -rdynamic)
    runtime=(src/runtime*.c)
fi
# isa_emulate runs inside guest code: no XMM/YMM.
"$CC" -std=c11 -O2 -g -Wall -Wextra -Werror ${cflags[@]+"${cflags[@]}"} -mgeneral-regs-only -c src/isa_emulate.c -o out/isa_emulate.o
# Third-party decoders: compiled once, without this project's -Werror policy.
atrac9=(third_party/LibAtrac9/C/src/*.c)
if [[ ! -f out/libatrac9.a || -n $(find third_party/LibAtrac9/C/src -newer out/libatrac9.a -name '*.c') ]]; then
    rm -rf out/atrac9 && mkdir -p out/atrac9
    for source in "${atrac9[@]}"; do "$CC" -std=c99 -O2 -g -w ${cflags[@]+"${cflags[@]}"} -c "$source" -o "out/atrac9/$(basename "${source%.c}").o"; done
    ar rcs out/libatrac9.a out/atrac9/*.o
fi
"$CC" -std=c11 -O2 -g -Wall -Wextra -Werror ${cflags[@]+"${cflags[@]}"} -pthread ${pie_flags[@]+"${pie_flags[@]}"} "${includes[@]}" -I. -Isrc src/probe.c "${runtime[@]}" src/cpu_check.c src/vulkan_smoke.c out/isa_emulate.o src/isa_rewrite.c out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/sacredfire
echo "Built $PWD/out/sacredfire"
# out/VERSION: the source revision this build came from (the nearest v* tag, else the commit;
# "-dirty" when tracked files differ from it). run.sh prints it, the launcher shows it and the
# package carries it, so a published binary can be matched to its source. The FSR-Vulkan patch
# build.sh applies inside its submodule does not count as a change.
version=$(git describe --tags --match 'v*' --always 2>/dev/null || echo unknown)
git update-index -q --refresh 2>/dev/null || true
if ! git diff-index --quiet --ignore-submodules=dirty HEAD -- 2>/dev/null; then version="$version-dirty"; fi
if (( is_darwin )); then version="$version-macos"; fi
printf '%s\n' "$version" > out/VERSION
echo "Version: $version (out/VERSION)"
# GPU check for run.sh (live_resolution=auto) and the launcher's gamepad list (--gamepads).
"$CC" -std=c11 -O2 -Wall -Wextra -Werror ${cflags[@]+"${cflags[@]}"} "${includes[@]}" tools/gpu_capabilities.c "${libraries[@]}" -o out/bb-gpu-capabilities
if [[ ${1:-} == --test ]]; then
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror ${cflags[@]+"${cflags[@]}"} -pthread "${includes[@]}" -I. -Isrc tests/test_pad.c src/pad_usb_mac.c "${libraries[@]}" -o out/pad-test
    out/pad-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror ${cflags[@]+"${cflags[@]}"} -pthread -I. -Isrc tests/test_runtime.c "${runtime[@]}" out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/runtime-test
    out/runtime-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror ${cflags[@]+"${cflags[@]}"} -pthread -Isrc tests/test_file_mods.c -o out/file-mods-test
    out/file-mods-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror ${cflags[@]+"${cflags[@]}"} -pthread -I. -Isrc tests/test_sema.c "${runtime[@]}" out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/sema-test
    out/sema-test
    "$CC" -std=c11 -D_GNU_SOURCE -O2 -g -Wall -Wextra -Werror ${cflags[@]+"${cflags[@]}"} -I. -Isrc tests/test_content.c src/runtime_content.c -o out/content-test
    out/content-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror ${cflags[@]+"${cflags[@]}"} -I. -Isrc tests/test_patches.c src/runtime_patches.c -o out/patches-test
    out/patches-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror ${cflags[@]+"${cflags[@]}"} -I. -Isrc tests/test_isa_rewrite.c out/isa_emulate.o src/isa_rewrite.c -o out/isa-rewrite-test
    out/isa-rewrite-test
    python3 tests/test_isa_rewrite.py
    python3 tests/test_ultrawide.py
    ninja -C out/gpu motion-history-test motion-shader-test ui-composition-test scene-resolution-test taa-shader-test camera-motion-test settings-test
    out/gpu/motion-history-test
    out/gpu/motion-shader-test
    out/gpu/ui-composition-test
    out/gpu/scene-resolution-test
    out/gpu/taa-shader-test
    out/gpu/camera-motion-test
    out/gpu/settings-test
fi
