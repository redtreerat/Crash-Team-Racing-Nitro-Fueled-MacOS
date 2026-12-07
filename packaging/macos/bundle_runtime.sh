#!/usr/bin/env bash
# Bundles ALL native Apple Silicon (arm64 — zero Rosetta 2) CTR Nitro-Fueled runtime dependencies
# directly into the .app bundle:
#   - arm64 sacredfire (MAP_JIT backend), bb-gpu-capabilities, and libbbgpu.dylib
#   - arm64 Mesa KosmicKrisp Vulkan 1.4 driver + ICD manifest
#   - All transitive non-system arm64 dylibs (relocated with @rpath / @loader_path)
#   - Standalone relocatable arm64 Python 3.12 runtime (zero Homebrew/Xcode CLT dependency)
#   - Offline PS4 NID symbol table (aerolib.inl)
#   - run.py, scripts/, patches/, and tools/
#
# Usage:
#   1. Automatically from an Xcode Run Script Build Phase (uses SRCROOT + TARGET_BUILD_DIR)
#   2. Standalone: packaging/macos/bundle_runtime.sh "/path/to/App.app"
set -euo pipefail
export PATH="/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"

# Skip non-build Xcode actions (e.g. clean, installhdrs, indexbuild)
if [[ -n "${ACTION:-}" ]]; then
    case "$ACTION" in
        clean|installhdrs|indexbuild)
            exit 0
            ;;
    esac
fi

HAS_ARM64="$(/usr/sbin/sysctl -n hw.optional.arm64 2>/dev/null || echo 0)"
if [[ "$HAS_ARM64" != "1" && "$(uname -m)" != arm64* ]]; then
    echo "error: Apple Silicon (arm64) is required to bundle CTR Nitro-Fueled. Intel / Rosetta 2 is not supported." >&2
    exit 1
fi
if [[ "$(/usr/sbin/sysctl -n sysctl.proc_translated 2>/dev/null || echo 0)" == "1" ]]; then
    exec /usr/bin/arch -arm64 /bin/bash "$0" "$@"
fi

SCRIPT_DIR="$(cd -- "$(dirname -- "$0")" && pwd)"
ROOT_DIR="${SRCROOT:-$(cd -- "$SCRIPT_DIR/../.." && pwd)}"
ENGINE_DIR="$ROOT_DIR/CTR-NitroFueled-PC"

if [[ $# -ge 1 && -n "$1" ]]; then
    TARGET_APP="$1"
    RESOURCES_DIR="$TARGET_APP/Contents/Resources"
elif [[ -n "${TARGET_BUILD_DIR:-}" && -n "${UNLOCALIZED_RESOURCES_FOLDER_PATH:-}" ]]; then
    RESOURCES_DIR="${TARGET_BUILD_DIR}/${UNLOCALIZED_RESOURCES_FOLDER_PATH}"
else
    echo "error: Pass target .app path or invoke from an Xcode Run Script Build Phase." >&2
    exit 1
fi

BUNDLE_ENGINE="$RESOURCES_DIR/CTR-NitroFueled-PC"
SIGN_ID="${EXPANDED_CODE_SIGN_IDENTITY:-}"
if [[ -z "$SIGN_ID" ]]; then
    SIGN_ID="-"
fi

# System python3 is only used at build time (Xcode build host always has Xcode/CLT python3).
HOST_PYTHON=""
for py_cand in \
    /Applications/Xcode.app/Contents/Developer/usr/bin/python3 \
    /opt/homebrew/bin/python3 \
    /usr/bin/python3; do
    if [[ -x "$py_cand" ]]; then
        HOST_PYTHON="$py_cand"
        break
    fi
done
if [[ -z "$HOST_PYTHON" ]]; then
    echo "error: Host python3 is required during build to relocate bundled dylibs." >&2
    exit 1
fi

mkdir -p "$ENGINE_DIR/out/arm64/icd"

# ---------------------------------------------------------------------------
# 1. Ensure native arm64 engine binaries exist (build if missing)
# ---------------------------------------------------------------------------
if [[ ! -f "$ENGINE_DIR/out/arm64/sacredfire" || ! -f "$ENGINE_DIR/out/arm64/bb-gpu-capabilities" || ! -f "$ENGINE_DIR/out/arm64/gpu/libbbgpu.dylib" ]]; then
    echo "note: Native arm64 engine binaries missing in CTR-NitroFueled-PC/out/arm64 — compiling via build.sh..."
    BB_ARCH=arm64 /bin/bash "$ENGINE_DIR/build.sh"
fi

# ---------------------------------------------------------------------------
# 2. Locate native arm64 Mesa KosmicKrisp Vulkan 1.4 driver
# ---------------------------------------------------------------------------
HOST_KK_ICD=""
for icd_cand in \
    "$ENGINE_DIR/out/arm64/icd/kosmickrisp_mesa_icd.aarch64.json" \
    /opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json \
    /opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.json \
    /opt/homebrew/etc/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json; do
    if [[ -f "$icd_cand" ]]; then
        HOST_KK_ICD="$icd_cand"
        break
    fi
done

HOST_KK_DYLIB=""
if [[ -n "$HOST_KK_ICD" ]]; then
    HOST_KK_DYLIB="$("$HOST_PYTHON" - "$HOST_KK_ICD" <<'PYEOF'
import json, os, sys
p = sys.argv[1]
try:
    lib = json.load(open(p))["ICD"]["library_path"]
    if not os.path.isabs(lib):
        lib = os.path.join(os.path.dirname(p), lib)
    if os.path.exists(lib):
        print(os.path.realpath(lib))
except Exception:
    pass
PYEOF
)"
fi
if [[ -z "$HOST_KK_DYLIB" && -f /opt/homebrew/lib/libvulkan_kosmickrisp.dylib ]]; then
    HOST_KK_DYLIB="$(realpath /opt/homebrew/lib/libvulkan_kosmickrisp.dylib)"
fi
if [[ -z "$HOST_KK_DYLIB" || ! -f "$HOST_KK_DYLIB" ]]; then
    echo "error: Native arm64 Mesa KosmicKrisp driver (libvulkan_kosmickrisp.dylib) not found. Install with: brew install mesa" >&2
    exit 1
fi

# ---------------------------------------------------------------------------
# 3. Ensure offline PS4 NID symbol table (aerolib.inl) is cached
# ---------------------------------------------------------------------------
AEROLIB_CACHE="$ENGINE_DIR/out/arm64/aerolib.inl"
if [[ ! -s "$AEROLIB_CACHE" ]]; then
    if [[ -s "$ENGINE_DIR/out/aerolib.inl" ]]; then
        cp -f "$ENGINE_DIR/out/aerolib.inl" "$AEROLIB_CACHE"
    elif [[ -s "$HOME/Library/Application Support/CTR-NitroFueled-Mac/out/aerolib.inl" ]]; then
        cp -f "$HOME/Library/Application Support/CTR-NitroFueled-Mac/out/aerolib.inl" "$AEROLIB_CACHE"
    else
        echo "note: Downloading shadPS4 aerolib.inl for offline symbol resolution..."
        curl -fSL "https://raw.githubusercontent.com/shadps4-emu/shadPS4/main/src/core/aerolib/aerolib.inl" -o "$AEROLIB_CACHE"
    fi
fi

# ---------------------------------------------------------------------------
# 4. Ensure standalone relocatable arm64 Python 3.12 runtime is cached & pruned
# ---------------------------------------------------------------------------
PYTHON_CACHE="$ENGINE_DIR/out/python"
PYTHON_URL="${CTR_PYTHON_STANDALONE_URL:-https://github.com/astral-sh/python-build-standalone/releases/download/20261201/cpython-3.12.16%2B20261201-aarch64-apple-darwin-install_only_stripped.tar.gz}"

if [[ ! -x "$PYTHON_CACHE/bin/python3" || ! -f "$PYTHON_CACHE/.pruned-v1" ]]; then
    echo "note: Fetching standalone relocatable arm64 Python 3.12 runtime into CTR-NitroFueled-PC/out/python/..."
    PY_TMP_DIR="$(mktemp -d /tmp/ctr-python-standalone-XXXXXX)"
    PY_TAR="$PY_TMP_DIR/python.tar.gz"
    curl -fSL "$PYTHON_URL" -o "$PY_TAR"
    tar -xzf "$PY_TAR" -C "$PY_TMP_DIR"
    rm -rf "$PYTHON_CACHE"
    mv "$PY_TMP_DIR/python" "$PYTHON_CACHE"
    rm -rf "$PY_TMP_DIR"

    # Prune large unused stdlib/build-only trees while preserving everything run.py & scripts/*.py use
    PY_STDLIB="$PYTHON_CACHE/lib/python3.12"
    rm -rf \
        "$PYTHON_CACHE/include" \
        "$PYTHON_CACHE/share" \
        "$PYTHON_CACHE/lib/pkgconfig" \
        "$PYTHON_CACHE/lib"/libtcl* \
        "$PYTHON_CACHE/lib"/libtk* \
        "$PYTHON_CACHE/lib"/tcl* \
        "$PYTHON_CACHE/lib"/tk* \
        "$PYTHON_CACHE/lib"/itcl* \
        "$PYTHON_CACHE/lib"/tdbc* \
        "$PYTHON_CACHE/lib"/thread* \
        "$PYTHON_CACHE/bin"/pip* \
        "$PYTHON_CACHE/bin"/2to3* \
        "$PYTHON_CACHE/bin"/idle* \
        "$PYTHON_CACHE/bin"/pydoc* \
        "$PYTHON_CACHE/bin"/python3*-config \
        "$PY_STDLIB/test" \
        "$PY_STDLIB/tkinter" \
        "$PY_STDLIB/idlelib" \
        "$PY_STDLIB/ensurepip" \
        "$PY_STDLIB/lib2to3" \
        "$PY_STDLIB/pydoc_data" \
        "$PY_STDLIB/turtledemo" \
        "$PY_STDLIB/unittest" \
        "$PY_STDLIB/venv" \
        "$PY_STDLIB/site-packages/pip"* \
        "$PY_STDLIB/site-packages/setuptools"* \
        "$PY_STDLIB/site-packages/wheel"* \
        "$PY_STDLIB/config-3.12-darwin" \
        "$PY_STDLIB/lib-dynload"/_tkinter*.so

    find "$PYTHON_CACHE" -type d -name '__pycache__' -exec rm -rf {} + 2>/dev/null || true
    find "$PYTHON_CACHE" -type f \( -name '*.pyc' -o -name '*.pyo' -o -name '*.a' \) -delete 2>/dev/null || true

    # Smoke-test the pruned standalone Python before marking it ready
    PYTHONDONTWRITEBYTECODE=1 PYTHONNOUSERSITE=1 "$PYTHON_CACHE/bin/python3" -B -X utf8 -c \
        "import argparse,base64,collections,copy,ctypes,dataclasses,hashlib,hmac,importlib,json,lzma,mmap,os,pathlib,re,secrets,shutil,ssl,struct,subprocess,sys,tempfile,threading,time,types,urllib.request,uuid,xml.etree.ElementTree,zlib; print('Standalone Python OK:', sys.version.split()[0])"
    touch "$PYTHON_CACHE/.pruned-v1"
fi

# ---------------------------------------------------------------------------
# 5. Incremental build fingerprint check (fast path for Swift-only rebuilds)
# ---------------------------------------------------------------------------
STAMP_FILE="$BUNDLE_ENGINE/.bundle-stamp"
CURRENT_STAMP="$("$HOST_PYTHON" - "$SCRIPT_DIR/bundle_runtime.sh" "$ENGINE_DIR" "$SIGN_ID" "$HOST_KK_DYLIB" <<'PYEOF'
import hashlib, os, sys

script_path, engine_dir, sign_id, kk_dylib = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
h = hashlib.sha256()
h.update(f"v3-arm64-only:{sign_id}\n".encode())

tracked_files = [
    script_path,
    os.path.join(engine_dir, "run.py"),
    os.path.join(engine_dir, "LICENSE"),
    os.path.join(engine_dir, "bbport.default.ini"),
    os.path.join(engine_dir, "out", "arm64", "VERSION"),
    os.path.join(engine_dir, "out", "arm64", "sacredfire"),
    os.path.join(engine_dir, "out", "arm64", "bb-gpu-capabilities"),
    os.path.join(engine_dir, "out", "arm64", "gpu", "libbbgpu.dylib"),
    kk_dylib,
    os.path.join(engine_dir, "out", "arm64", "aerolib.inl"),
    os.path.join(engine_dir, "out", "python", ".pruned-v1"),
    os.path.join(engine_dir, "out", "python", "bin", "python3.12"),
]

for d in ("patches", "scripts"):
    base = os.path.join(engine_dir, d)
    if os.path.isdir(base):
        for root, dirs, files in os.walk(base):
            dirs[:] = sorted(x for x in dirs if x != "__pycache__")
            for fn in sorted(files):
                if not fn.endswith(".pyc"):
                    tracked_files.append(os.path.join(root, fn))

for t in ("gen_import_names.py", "merge_update.py", "igz_merge.py", "setup_mac_deps.sh"):
    tracked_files.append(os.path.join(engine_dir, "tools", t))

for p in tracked_files:
    if os.path.exists(p):
        st = os.stat(p)
        h.update(f"{p}:{st.st_size}:{st.st_mtime_ns}\n".encode())

print(h.hexdigest())
PYEOF
)"

if [[ "${FORCE_REBUNDLE:-0}" != "1" ]] \
   && [[ -f "$STAMP_FILE" ]] \
   && [[ "$(cat "$STAMP_FILE")" == "$CURRENT_STAMP" ]] \
   && [[ -x "$BUNDLE_ENGINE/out/arm64/sacredfire" ]] \
   && [[ -x "$BUNDLE_ENGINE/python/bin/python3" ]] \
   && [[ -f "$BUNDLE_ENGINE/out/arm64/icd/libvulkan_kosmickrisp.dylib" ]] \
   && [[ -f "$BUNDLE_ENGINE/out/arm64/aerolib.inl" ]]; then
    echo "note: Bundled native arm64 CTR Nitro-Fueled runtime & dependencies are up to date."
    exit 0
fi

# ---------------------------------------------------------------------------
# 6. Copy native arm64 engine, scripts, patches, KosmicKrisp, aerolib, and Python
# ---------------------------------------------------------------------------
echo "=== Bundling native Apple Silicon (arm64) CTR Nitro-Fueled runtime into $BUNDLE_ENGINE ==="
rm -rf "$BUNDLE_ENGINE"
mkdir -p "$BUNDLE_ENGINE/out/arm64/gpu" "$BUNDLE_ENGINE/out/arm64/icd" "$BUNDLE_ENGINE/out/arm64/lib" "$BUNDLE_ENGINE/tools"

cp -f "$ENGINE_DIR/run.py" "$BUNDLE_ENGINE/"
cp -f "$ENGINE_DIR/LICENSE" "$BUNDLE_ENGINE/"
[[ -f "$ENGINE_DIR/out/arm64/VERSION" ]] && cp -f "$ENGINE_DIR/out/arm64/VERSION" "$BUNDLE_ENGINE/out/arm64/"
[[ -f "$ENGINE_DIR/bbport.default.ini" ]] && cp -f "$ENGINE_DIR/bbport.default.ini" "$BUNDLE_ENGINE/"
cp -f "$AEROLIB_CACHE" "$BUNDLE_ENGINE/out/arm64/aerolib.inl"

rsync -a --exclude '__pycache__' --exclude '*.pyc' "$ENGINE_DIR/patches/" "$BUNDLE_ENGINE/patches/"
rsync -a --exclude '__pycache__' --exclude '*.pyc' "$ENGINE_DIR/scripts/" "$BUNDLE_ENGINE/scripts/"
for t in gen_import_names.py merge_update.py igz_merge.py setup_mac_deps.sh; do
    [[ -f "$ENGINE_DIR/tools/$t" ]] && cp -f "$ENGINE_DIR/tools/$t" "$BUNDLE_ENGINE/tools/"
done

cp -f "$ENGINE_DIR/out/arm64/sacredfire" "$BUNDLE_ENGINE/out/arm64/sacredfire"
cp -f "$ENGINE_DIR/out/arm64/bb-gpu-capabilities" "$BUNDLE_ENGINE/out/arm64/bb-gpu-capabilities"
cp -f "$ENGINE_DIR/out/arm64/gpu/libbbgpu.dylib" "$BUNDLE_ENGINE/out/arm64/gpu/libbbgpu.dylib"
cp -f "$HOST_KK_DYLIB" "$BUNDLE_ENGINE/out/arm64/icd/libvulkan_kosmickrisp.dylib"

cat > "$BUNDLE_ENGINE/out/arm64/icd/kosmickrisp_mesa_icd.aarch64.json" <<'JSONEOF'
{
    "ICD": {
        "api_version": "1.4.363",
        "library_path": "./libvulkan_kosmickrisp.dylib"
    },
    "file_format_version": "1.0.1"
}
JSONEOF

chmod 755 \
    "$BUNDLE_ENGINE/out/arm64/sacredfire" \
    "$BUNDLE_ENGINE/out/arm64/bb-gpu-capabilities" \
    "$BUNDLE_ENGINE/out/arm64/gpu/libbbgpu.dylib" \
    "$BUNDLE_ENGINE/out/arm64/icd/libvulkan_kosmickrisp.dylib"

rsync -a --exclude '__pycache__' --exclude '*.pyc' --exclude '.pruned-v1' "$PYTHON_CACHE/" "$BUNDLE_ENGINE/python/"

# ---------------------------------------------------------------------------
# 7. Collect, relocate, and strictly audit all non-system arm64 Mach-O dependencies
# ---------------------------------------------------------------------------
"$HOST_PYTHON" - "$ENGINE_DIR" "$BUNDLE_ENGINE" "$HOST_KK_DYLIB" <<'PYEOF'
import os
import shutil
import subprocess
import sys

engine_dir = sys.argv[1]
bundle_engine = sys.argv[2]
host_kk_dylib = sys.argv[3]
arm64_dir = os.path.join(bundle_engine, "out", "arm64")
lib_dir = os.path.join(arm64_dir, "lib")
kk_dst = os.path.join(arm64_dir, "icd", "libvulkan_kosmickrisp.dylib")

roots = [
    (os.path.join(arm64_dir, "sacredfire"), os.path.join(engine_dir, "out", "arm64", "sacredfire")),
    (os.path.join(arm64_dir, "bb-gpu-capabilities"), os.path.join(engine_dir, "out", "arm64", "bb-gpu-capabilities")),
    (os.path.join(arm64_dir, "gpu", "libbbgpu.dylib"), os.path.join(engine_dir, "out", "arm64", "gpu", "libbbgpu.dylib")),
    (kk_dst, host_kk_dylib),
]

search_dirs = [
    "/opt/homebrew/lib",
]

def otool_deps(path):
    out = subprocess.check_output(["otool", "-L", path], text=True)
    deps = []
    for line in out.splitlines()[1:]:
        dep = line.strip().split(" (")[0]
        if dep:
            deps.append(dep)
    return deps

def otool_rpaths(path):
    out = subprocess.check_output(["otool", "-l", path], text=True)
    rpaths = []
    lines = out.splitlines()
    for i, line in enumerate(lines):
        if "cmd LC_RPATH" in line:
            for j in range(i + 1, min(i + 6, len(lines))):
                s = lines[j].strip()
                if s.startswith("path "):
                    rpaths.append(s[5:].split(" (offset")[0])
                    break
    return rpaths

def is_system(dep):
    return dep.startswith("/System/") or dep.startswith("/usr/lib/")

def is_arm64_macho(path):
    with open(path, "rb") as f:
        hdr = f.read(8)
    if len(hdr) < 8:
        return False
    # 64-bit little-endian Mach-O arm64 (MH_MAGIC_64 + CPU_TYPE_ARM64)
    return hdr[:4] == b"\xcf\xfa\xed\xfe" and int.from_bytes(hdr[4:8], "little") == 0x0100000c

def resolve_dep(dep, parent_real_path):
    if dep.startswith("@"):
        base = os.path.basename(dep)
        if base in ("libbbgpu.dylib", "libvulkan_kosmickrisp.dylib"):
            return None
        candidates = [os.path.dirname(parent_real_path)] + search_dirs
        for d in candidates:
            cand = os.path.join(d, base)
            if os.path.exists(cand):
                return os.path.realpath(cand)
        raise RuntimeError(f"Could not resolve {dep} needed by {parent_real_path}")
    if os.path.exists(dep):
        return os.path.realpath(dep)
    raise RuntimeError(f"Missing dylib {dep} needed by {parent_real_path}")

# Recursively copy all non-system arm64 dylibs into out/arm64/lib/
copied = {}  # basename -> source realpath
queue = list(roots)

while queue:
    macho_path, orig_real_path = queue.pop(0)
    for dep in otool_deps(macho_path):
        if is_system(dep):
            continue
        base = os.path.basename(dep)
        if base == os.path.basename(macho_path) or base in ("libbbgpu.dylib", "libvulkan_kosmickrisp.dylib"):
            continue
        resolved = resolve_dep(dep, orig_real_path)
        if not resolved:
            continue
        if base not in copied:
            dst = os.path.join(lib_dir, base)
            shutil.copy2(resolved, dst)
            os.chmod(dst, 0o755)
            copied[base] = resolved
            queue.append((dst, resolved))

print(f"Bundled {len(copied)} native arm64 dylibs into out/arm64/lib/")

def rewrite_rpaths(path, new_rpaths):
    for rp in otool_rpaths(path):
        subprocess.run(["install_name_tool", "-delete_rpath", rp, path], check=False)
    for rp in new_rpaths:
        subprocess.check_call(["install_name_tool", "-add_rpath", rp, path])

# Rewrite each bundled dylib in out/arm64/lib/
for base in sorted(copied):
    dst = os.path.join(lib_dir, base)
    subprocess.check_call(["install_name_tool", "-id", f"@rpath/{base}", dst])
    rewrite_rpaths(dst, ["@loader_path"])
    for dep in otool_deps(dst):
        if is_system(dep):
            continue
        dep_base = os.path.basename(dep)
        if dep_base == base:
            continue
        if dep_base in copied:
            subprocess.check_call(["install_name_tool", "-change", dep, f"@loader_path/{dep_base}", dst])

# Rewrite libbbgpu.dylib
bbgpu = os.path.join(arm64_dir, "gpu", "libbbgpu.dylib")
subprocess.check_call(["install_name_tool", "-id", "@rpath/libbbgpu.dylib", bbgpu])
rewrite_rpaths(bbgpu, ["@loader_path/../lib", "@loader_path"])
for dep in otool_deps(bbgpu):
    if is_system(dep):
        continue
    dep_base = os.path.basename(dep)
    if dep_base == "libbbgpu.dylib":
        continue
    if dep_base in copied:
        subprocess.check_call(["install_name_tool", "-change", dep, f"@rpath/{dep_base}", bbgpu])

# Rewrite libvulkan_kosmickrisp.dylib
subprocess.check_call(["install_name_tool", "-id", "@rpath/libvulkan_kosmickrisp.dylib", kk_dst])
rewrite_rpaths(kk_dst, ["@loader_path/../lib", "@loader_path"])
for dep in otool_deps(kk_dst):
    if is_system(dep):
        continue
    dep_base = os.path.basename(dep)
    if dep_base == "libvulkan_kosmickrisp.dylib":
        continue
    if dep_base in copied:
        subprocess.check_call(["install_name_tool", "-change", dep, f"@rpath/{dep_base}", kk_dst])

# Rewrite sacredfire and bb-gpu-capabilities
for exe in (
    os.path.join(arm64_dir, "sacredfire"),
    os.path.join(arm64_dir, "bb-gpu-capabilities"),
):
    rewrite_rpaths(exe, ["@executable_path/gpu", "@executable_path/lib"])
    for dep in otool_deps(exe):
        if is_system(dep):
            continue
        dep_base = os.path.basename(dep)
        if dep_base == "libbbgpu.dylib":
            subprocess.check_call(["install_name_tool", "-change", dep, "@rpath/libbbgpu.dylib", exe])
        elif dep_base in copied:
            subprocess.check_call(["install_name_tool", "-change", dep, f"@rpath/{dep_base}", exe])

# Collect bundled Python Mach-O binaries/extensions for strict audit
python_machos = []
py_root = os.path.join(bundle_engine, "python")
for root, _, files in os.walk(py_root):
    for fn in files:
        full = os.path.join(root, fn)
        if os.path.islink(full):
            continue
        if fn.endswith((".dylib", ".so")) or (root == os.path.join(py_root, "bin") and fn.startswith("python")):
            python_machos.append(full)

# Strict audit: verify EVERY Mach-O is pure arm64 and has ZERO external references
bad = []
non_arm64 = []
all_machos = [r[0] for r in roots] + [os.path.join(lib_dir, b) for b in copied] + python_machos

for m in all_machos:
    if not is_arm64_macho(m):
        non_arm64.append(m)
    for dep in otool_deps(m):
        if dep.startswith(("/usr/local/", "/opt/homebrew/", "/tmp/", "/Users/", "/install/")):
            bad.append((m, dep))
    for rp in otool_rpaths(m):
        if rp.startswith(("/usr/local/", "/opt/homebrew/", "/tmp/", "/Users/", "/install/")):
            bad.append((m, f"RPATH:{rp}"))

if non_arm64:
    for m in non_arm64:
        print(f"error: Non-arm64 (Rosetta/x86_64) Mach-O binary found in bundle: {m}", file=sys.stderr)
    sys.exit(1)

if bad:
    for m, dep in bad:
        print(f"error: External reference remains in {m}: {dep}", file=sys.stderr)
    sys.exit(1)

print(f"Relocation & architecture audit PASSED across {len(all_machos)} pure arm64 Mach-O binaries: 0 external refs, 0 x86_64 binaries.")
PYEOF

# ---------------------------------------------------------------------------
# 8. Code-sign all nested Mach-O executables, dylibs, and Python extensions
# ---------------------------------------------------------------------------
CODESIGN_ARGS=(--force --sign "$SIGN_ID")
if [[ "$SIGN_ID" == "-" ]]; then
    CODESIGN_ARGS+=(--timestamp=none)
fi

sign_macho() {
    codesign "${CODESIGN_ARGS[@]}" "$1"
}

for dylib in \
    "$BUNDLE_ENGINE"/out/arm64/lib/*.dylib \
    "$BUNDLE_ENGINE/out/arm64/gpu/libbbgpu.dylib" \
    "$BUNDLE_ENGINE/out/arm64/icd/libvulkan_kosmickrisp.dylib"; do
    [[ -f "$dylib" ]] && sign_macho "$dylib"
done

while IFS= read -r -d '' py_bin; do
    sign_macho "$py_bin"
done < <(find "$BUNDLE_ENGINE/python" -type f \( -name '*.dylib' -o -name '*.so' \) -print0)

for py_exe in "$BUNDLE_ENGINE/python/bin/python3.12"; do
    [[ -f "$py_exe" && ! -L "$py_exe" ]] && sign_macho "$py_exe"
done

sign_macho "$BUNDLE_ENGINE/out/arm64/bb-gpu-capabilities"
sign_macho "$BUNDLE_ENGINE/out/arm64/sacredfire"

# Smoke-test bundled standalone Python inside the app bundle
PYTHONDONTWRITEBYTECODE=1 PYTHONNOUSERSITE=1 "$BUNDLE_ENGINE/python/bin/python3" -B -X utf8 -c \
    "import hmac,json,lzma,secrets,ssl,struct,xml.etree.ElementTree; print('Bundled Python verified:', __import__('sys').executable)"

printf '%s\n' "$CURRENT_STAMP" > "$STAMP_FILE"
echo "=== Native arm64 bundling complete (zero Rosetta 2)! ==="
