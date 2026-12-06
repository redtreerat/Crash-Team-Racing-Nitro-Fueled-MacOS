#!/usr/bin/env bash
# Builds a self-contained macOS Release .app (the Xcode target's Run Script build phase
# automatically bundles x86_64 sacredfire, libbbgpu.dylib, Mesa KosmicKrisp Vulkan 1.4,
# all transitive x86_64 dylibs, standalone Python 3.12, aerolib.inl, scripts, and patches)
# and packages it into a compressed drag-and-drop macOS .dmg installer.
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "$0")/../.." && pwd)"
DIST_DIR="$ROOT_DIR/dist"
BUILD_DIR="$DIST_DIR/xcodebuild"
STAGE_DIR="$DIST_DIR/dmg-stage"
APP_NAME="Crash Team Racing Nitro-Fueled.app"
DMG_NAME="Crash-Team-Racing-Nitro-Fueled-macOS.dmg"
VOLUME_NAME="Crash Team Racing Nitro-Fueled"
ICON_ICNS="$ROOT_DIR/Crash Team Racing Nitro Fueled MacOS/AppIcon.icns"

if [[ ! -f "$ICON_ICNS" ]]; then
    echo "Missing required app icon: $ICON_ICNS" >&2
    exit 1
fi

echo "=== 1. Building Self-Contained Release SwiftUI Launcher (.app) ==="
rm -rf "$STAGE_DIR" "$DIST_DIR/$DMG_NAME" "$DIST_DIR/temp.dmg"
mkdir -p "$DIST_DIR" "$STAGE_DIR"

xcodebuild \
    -project "$ROOT_DIR/Crash Team Racing Nitro Fueled MacOS.xcodeproj" \
    -scheme "Crash Team Racing Nitro Fueled MacOS" \
    -configuration Release \
    -derivedDataPath "$BUILD_DIR" \
    -arch arm64 \
    CODE_SIGN_IDENTITY="-" \
    CODE_SIGNING_REQUIRED=NO \
    CODE_SIGNING_ALLOWED=YES \
    build | tail -n 35

BUILT_APP="$BUILD_DIR/Build/Products/Release/Crash Team Racing Nitro Fueled MacOS.app"
if [[ ! -d "$BUILT_APP" ]]; then
    echo "Release .app not found at $BUILT_APP" >&2
    exit 1
fi

TARGET_APP="$STAGE_DIR/$APP_NAME"
cp -R "$BUILT_APP" "$TARGET_APP"

# Ensure AppIcon.icns is in Resources and CFBundleIconFile/DisplayName are set
cp -f "$ICON_ICNS" "$TARGET_APP/Contents/Resources/AppIcon.icns"
/usr/libexec/PlistBuddy -c "Delete :CFBundleIconFile" "$TARGET_APP/Contents/Info.plist" 2>/dev/null || true
/usr/libexec/PlistBuddy -c "Add :CFBundleIconFile string AppIcon" "$TARGET_APP/Contents/Info.plist"
/usr/libexec/PlistBuddy -c "Delete :CFBundleDisplayName" "$TARGET_APP/Contents/Info.plist" 2>/dev/null || true
/usr/libexec/PlistBuddy -c "Add :CFBundleDisplayName string CTR Nitro-Fueled" "$TARGET_APP/Contents/Info.plist"

# Ensure bundled runtime is present (no-op if Xcode Run Script phase already bundled it)
BUNDLE_ENGINE="$TARGET_APP/Contents/Resources/CTR-NitroFueled-PC"
if [[ ! -x "$BUNDLE_ENGINE/out/sacredfire" || ! -x "$BUNDLE_ENGINE/python/bin/python3" ]]; then
    "$ROOT_DIR/packaging/macos/bundle_runtime.sh" "$TARGET_APP"
fi

echo "=== 2. Ad-hoc signing & verifying self-contained .app ==="
codesign --force --sign - --timestamp=none "$TARGET_APP"
codesign --verify --verbose=2 "$TARGET_APP"

echo "=== 3. Smoke-testing bundled self-contained binaries & Python runtime ==="
PYTHONDONTWRITEBYTECODE=1 PYTHONNOUSERSITE=1 \
    "$BUNDLE_ENGINE/python/bin/python3" -B -X utf8 -c \
    "import sys,json,lzma,ssl,struct,xml.etree.ElementTree; print('Bundled Python:', sys.version.split()[0], sys.executable)"
BB_SKIP_CPU_CHECK=1 /usr/bin/arch -x86_64 "$BUNDLE_ENGINE/out/sacredfire" --cpu-features
GPU_CAP_OUT="$(VK_DRIVER_FILES="$BUNDLE_ENGINE/out/icd/kosmickrisp_mesa_icd.json" \
    VK_ICD_FILENAMES="$BUNDLE_ENGINE/out/icd/kosmickrisp_mesa_icd.json" \
    /usr/bin/arch -x86_64 "$BUNDLE_ENGINE/out/bb-gpu-capabilities" 2>&1 || true)"
echo "$GPU_CAP_OUT"
if ! echo "$GPU_CAP_OUT" | grep -qi "GPU"; then
    echo "Bundled KosmicKrisp / bb-gpu-capabilities smoke test failed" >&2
    exit 1
fi

echo "=== 4. Creating compressed macOS .dmg with custom CTR icon ==="
ln -sfn /Applications "$STAGE_DIR/Applications"
cp -f "$ICON_ICNS" "$STAGE_DIR/.VolumeIcon.icns"

# Create writable DMG first so we can flag custom volume icon and layout cleanly
hdiutil create \
    -srcfolder "$STAGE_DIR" \
    -volname "$VOLUME_NAME" \
    -fs HFS+ \
    -fsargs "-c c=64,a=16,e=16" \
    -format UDRW \
    -ov \
    "$DIST_DIR/temp.dmg" >/dev/null

MOUNT_POINT="/Volumes/$VOLUME_NAME"
# Detach if a stale mount exists
hdiutil detach "$MOUNT_POINT" -force >/dev/null 2>&1 || true

MOUNT_OUT="$(hdiutil attach -readwrite -noverify -noautoopen "$DIST_DIR/temp.dmg")"
MOUNT_DIR="$(echo "$MOUNT_OUT" | awk -F'\t' '/\/Volumes\// {print $NF; exit}')"

if [[ -n "$MOUNT_DIR" && -d "$MOUNT_DIR" ]]; then
    if command -v SetFile >/dev/null 2>&1; then
        SetFile -a C "$MOUNT_DIR" || true
        SetFile -a V "$MOUNT_DIR/.VolumeIcon.icns" || true
    fi
    sync
    hdiutil detach "$MOUNT_DIR" -force >/dev/null
fi

hdiutil convert "$DIST_DIR/temp.dmg" \
    -format UDZO \
    -imagekey zlib-level=9 \
    -ov \
    -o "$DIST_DIR/$DMG_NAME" >/dev/null

rm -f "$DIST_DIR/temp.dmg"

echo "=== Done! ==="
ls -lh "$DIST_DIR/$DMG_NAME"
