#!/usr/bin/env bash
# Downloads the pinned third-party sources and cross-builds the libraries the Android app links:
# SDL3 (shared), FFmpeg, fmt, Zydis, xxHash (static) and header-only packages, for arm64-v8a.
#   ANDROID_NDK_HOME=... ./build_deps.sh
# Needs git, cmake, ninja, make, pkg-config and a host Boost (headers only: libboost-dev).
set -euo pipefail
cd -- "$(dirname -- "$0")"
root=$PWD
engine=$root/../CTR-NitroFueled-PC
src=$root/deps/src
prefix=$root/deps/prefix
work=$root/deps/build
ndk=${ANDROID_NDK_HOME:?Set ANDROID_NDK_HOME to an NDK r28 or newer}
api=30
jobs=$(nproc 2>/dev/null || sysctl -n hw.ncpu)
mkdir -p "$src" "$prefix/include" "$prefix/lib/pkgconfig" "$work"

# A source tree at an exact commit or tag.
fetch() { # directory url ref
    if [[ ! -f $1/.fetched || $(<"$1/.fetched") != "$3" ]]; then
        rm -rf -- "$1"
        git init -q "$1"
        git -C "$1" fetch -q --depth 1 "$2" "$3"
        git -C "$1" -c advice.detachedHead=false checkout -q FETCH_HEAD
        if [[ -f $1/.gitmodules ]]; then git -C "$1" submodule -q update --init --depth 1; fi
        echo "$3" > "$1/.fetched"
    fi
    echo "source: $(basename "$1") $3"
}
# The engine's submodules, at the commits the PC port pins.
fetch "$engine/gpu/third_party/fsr-vulkan" https://github.com/FireBurn/FSR-Vulkan.git c64f093404125e960813f95f1996c14780f0dd69
fetch "$engine/gpu/third_party/imgui" https://github.com/ocornut/imgui.git f1cc2ae15e53a861a874c3034aae6798fde194ab
fetch "$engine/gpu/third_party/magic_enum" https://github.com/Neargye/magic_enum.git e046b69a3736d314fad813e159b1c192eaef92cd
fetch "$engine/gpu/third_party/miniz" https://github.com/richgel999/miniz.git 2948eebafc5b9f1c69bebed80333e403a09bd62d
fetch "$engine/third_party/LibAtrac9" https://github.com/Thealexbarney/LibAtrac9.git efca2e3af35562a09a9bb6deed90e45b4b824dc4
if ! grep -q colorHudless "$engine/gpu/third_party/fsr-vulkan/include/ffx_vk_fsr3_3_1_5_bridge.h"; then
    for p in "$engine"/gpu/patches/fsr-vulkan/*.patch; do
        patch -d "$engine/gpu/third_party/fsr-vulkan" -p1 --batch --forward -s < "$p"
    done
fi
fetch "$src/SDL" https://github.com/libsdl-org/SDL.git release-3.4.22
fetch "$src/FFmpeg" https://github.com/FFmpeg/FFmpeg.git n9.0.3
fetch "$src/fmt" https://github.com/fmtlib/fmt.git 12.2.1
fetch "$src/zydis" https://github.com/zyantific/zydis.git v4.1.1
fetch "$src/xxHash" https://github.com/Cyan4973/xxHash.git v0.8.4
fetch "$src/robin-map" https://github.com/Tessil/robin-map.git v1.3.0
fetch "$src/VulkanMemoryAllocator" https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git v3.3.0
fetch "$src/Vulkan-Headers" https://github.com/KhronosGroup/Vulkan-Headers.git v1.4.370

arch="-march=armv8.2-a+crypto"
build() { # name source cmake-arguments...
    local name=$1 source=$2; shift 2
    if [[ -f $work/$name.done ]]; then echo "built: $name"; return; fi
    cmake -S "$source" -B "$work/$name" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-$api -DANDROID_STL=c++_static \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
        -DCMAKE_C_FLAGS="$arch" -DCMAKE_CXX_FLAGS="$arch" -DCMAKE_INSTALL_PREFIX="$prefix" \
        -DCMAKE_FIND_ROOT_PATH="$prefix" "$@" > "$work/$name.log" 2>&1 || { tail -40 "$work/$name.log"; exit 1; }
    cmake --build "$work/$name" --target install -j "$jobs" >> "$work/$name.log" 2>&1 || { tail -40 "$work/$name.log"; exit 1; }
    touch "$work/$name.done"
    echo "built: $name"
}
build sdl "$src/SDL" -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF
build fmt "$src/fmt" -DFMT_TEST=OFF -DFMT_DOC=OFF
build zycore "$src/zydis/dependencies/zycore" -DZYCORE_BUILD_EXAMPLES=OFF -DZYCORE_BUILD_TESTS=OFF
build zydis "$src/zydis" -DZYDIS_BUILD_EXAMPLES=OFF -DZYDIS_BUILD_TOOLS=OFF -DZYDIS_BUILD_TESTS=OFF -DZYDIS_BUILD_MAN=OFF
build robin-map "$src/robin-map"
build vma "$src/VulkanMemoryAllocator"
build vulkan-headers "$src/Vulkan-Headers" -DVULKAN_HEADERS_ENABLE_MODULE=OFF
if [[ ! -f $prefix/lib/libxxhash.a ]]; then
    toolbin=$(echo "$ndk"/toolchains/llvm/prebuilt/*/bin)
    "$toolbin/aarch64-linux-android$api-clang" -O3 -fPIC $arch -c "$src/xxHash/xxhash.c" -o "$work/xxhash.o"
    "$toolbin/llvm-ar" rcs "$prefix/lib/libxxhash.a" "$work/xxhash.o"
    cp "$src/xxHash/xxhash.h" "$src/xxHash/xxh3.h" "$prefix/include/"
    printf 'prefix=%s\nName: xxhash\nDescription: xxHash\nVersion: 0.8.4\nLibs: -L${prefix}/lib -lxxhash\nCflags: -I${prefix}/include\n' \
        "$prefix" > "$prefix/lib/pkgconfig/libxxhash.pc"
fi
if [[ ! -e $prefix/include/boost ]]; then
    for dir in "${BOOST_INCLUDE:-}" /usr/include /opt/homebrew/include /usr/local/include; do
        if [[ -n $dir && -f $dir/boost/version.hpp ]]; then cp -RL "$dir/boost" "$prefix/include/boost"; break; fi
    done
    [[ -e $prefix/include/boost ]] || { echo "Boost headers not found (libboost-dev, or set BOOST_INCLUDE)." >&2; exit 1; }
fi
# Only what the game's videos and the PS4 audio and video libraries use.
if [[ ! -f $work/ffmpeg.done ]]; then
    toolbin=$(echo "$ndk"/toolchains/llvm/prebuilt/*/bin)
    mkdir -p "$work/ffmpeg"
    (cd "$work/ffmpeg" && "$src/FFmpeg/configure" --prefix="$prefix" --target-os=android --arch=aarch64 --enable-cross-compile \
        --cc="$toolbin/aarch64-linux-android$api-clang" --cxx="$toolbin/aarch64-linux-android$api-clang++" \
        --ar="$toolbin/llvm-ar" --ranlib="$toolbin/llvm-ranlib" --nm="$toolbin/llvm-nm" --strip="$toolbin/llvm-strip" \
        --extra-cflags="$arch" --enable-pic --enable-static --disable-shared --disable-programs --disable-doc \
        --disable-avdevice --disable-avfilter --disable-network --disable-autodetect --disable-everything \
        --enable-swscale --enable-swresample --enable-protocol=file --enable-demuxer=mov,aac,mp3,h264,hevc \
        --enable-decoder=h264,hevc,aac,mp3,mp3float --enable-parser=h264,hevc,aac,mpegaudio \
        --enable-bsf=h264_mp4toannexb,hevc_mp4toannexb,aac_adtstoasc \
        && make -j "$jobs" && make install) > "$work/ffmpeg.log" 2>&1 || { tail -40 "$work/ffmpeg.log"; exit 1; }
    touch "$work/ffmpeg.done"
fi
echo "built: ffmpeg"

# What the app packs besides the native code: SDL's Java side, the engine's scripts and patches.
app=$root/app/src/main
mkdir -p "$app/jniLibs/arm64-v8a"
cp -L "$prefix/lib/libSDL3.so" "$app/jniLibs/arm64-v8a/"
rm -rf -- "$app/assets/engine"
mkdir -p "$app/assets/engine/tools" "$app/assets/engine/out"
cp -R "$engine/scripts" "$engine/patches" "$app/assets/engine/"
cp "$engine/run.py" "$app/assets/engine/"
cp "$engine/tools/gen_import_names.py" "$app/assets/engine/tools/"
if [[ ! -s $root/deps/aerolib.inl ]]; then
    # Names of the PS4 system functions (shadPS4, GPL-2.0-or-later).
    curl -fsSL --retry 3 -o "$root/deps/aerolib.inl" \
        https://raw.githubusercontent.com/shadps4-emu/shadPS4/main/src/core/aerolib/aerolib.inl
fi
cp "$root/deps/aerolib.inl" "$app/assets/engine/out/"
echo "Dependencies ready in $prefix"
