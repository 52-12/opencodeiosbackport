#!/usr/bin/env bash
# build-probe.sh — build ProbeApp.swift into Probe.ipa on a macOS runner.
#
# Usage:
#   ./build-probe.sh
#   IPHONEOS_SDK=/path/to/iPhoneOS16.5.sdk ./build-probe.sh
#
# Env:
#   IPHONEOS_SDK  Path to an iPhoneOS SDK (e.g. iPhoneOS16.5.sdk).
#                 Defaults to: xcrun --sdk iphoneos --show-sdk-path
#   LDID          Override ldid path (default: "ldid" from PATH, if present).
#
# Output: ./Probe.ipa  (Payload/Probe.app/{Probe,Info.plist}, ad-hoc/ldid-signed)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

TARGET="arm64-apple-ios16.1"
APP_NAME="Probe"
BUILD_DIR="$SCRIPT_DIR/build"
APP_DIR="$BUILD_DIR/Payload/$APP_NAME.app"
IPA_PATH="$SCRIPT_DIR/$APP_NAME.ipa"

# --- Resolve SDK -----------------------------------------------------------
if [ -n "${IPHONEOS_SDK:-}" ]; then
    SDK="$IPHONEOS_SDK"
else
    SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
fi
echo "SDK:    $SDK"
echo "Target: $TARGET"

if [ ! -d "$SDK" ]; then
    echo "error: SDK not found at: $SDK" >&2
    echo "Set IPHONEOS_SDK to an iPhoneOS 16.5 (or compatible) SDK path." >&2
    exit 1
fi

# --- Clean + assemble bundle layout ---------------------------------------
rm -rf "$BUILD_DIR" "$IPA_PATH"
mkdir -p "$APP_DIR"

# --- Compile executable app binary ----------------------------------------
# NOTE: swiftc with a single @main file emits an executable by default;
# -parse-as-library is required so the @main entry point is honoured.
# SwiftUI/UIKit are system frameworks in the DSC on stock iOS 16.1;
# libswiftCore resolves from the dyld shared cache at launch.
swiftc -parse-as-library \
    -target "$TARGET" \
    -sdk "$SDK" \
    "$SCRIPT_DIR/ProbeApp.swift" \
    -framework SwiftUI \
    -framework UIKit \
    -lswiftCore \
    -o "$APP_DIR/$APP_NAME"

cp "$SCRIPT_DIR/Info.plist" "$APP_DIR/Info.plist"
chmod +x "$APP_DIR/$APP_NAME"

# --- Sign (TrollStore tolerates ad-hoc / ldid) ----------------------------
LDID_BIN="${LDID:-ldid}"
if command -v "$LDID_BIN" >/dev/null 2>&1; then
    echo "Signing with ldid -S ..."
    "$LDID_BIN" -S "$APP_DIR/$APP_NAME"
elif command -v codesign >/dev/null 2>&1; then
    echo "ldid not found; falling back to ad-hoc codesign ..."
    codesign --force --sign - "$APP_DIR/$APP_NAME"
else
    echo "warning: neither ldid nor codesign found; leaving binary unsigned." >&2
    echo "warning: TrollStore installs ad-hoc/ldid-signed IPAs only." >&2
fi

# --- Package IPA -----------------------------------------------------------
echo "Packaging $IPA_PATH ..."
(cd "$BUILD_DIR" && zip -qry "$IPA_PATH" Payload)

echo "Done: $IPA_PATH"
unzip -l "$IPA_PATH" || true
