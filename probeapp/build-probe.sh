#!/usr/bin/env bash
# build-probe.sh — build ProbeApp.swift into Probe.ipa on a macOS runner.
#
# Usage:
#   ./build-probe.sh
#   IPHONEOS_SDK=/path/to/iPhoneOS16.5.sdk ./build-probe.sh
#
# Env:
#   IPHONEOS_SDK       Path to an iPhoneOS SDK (e.g. iPhoneOS16.5.sdk).
#                      Defaults to: xcrun --sdk iphoneos --show-sdk-path
#   PROBE_MINOS        Minimum iOS version to ship (default: 16.1).
#   PROBE_TARGET_SDK   Deployment target for swiftc. Default "auto":
#                      compile with the SDK's own version as the target
#                      (e.g. ios18.5 on the runner's native SDK, whose
#                      swiftinterfaces match the runner Swift 6.x),
#                      then rewrite the Mach-O minos down to PROBE_MINOS
#                      with patch_minos.py. Set explicitly (e.g. 16.1)
#                      to compile at that target directly.
#   PROBE_SWIFTC_TIMEOUT  Seconds before swiftc is killed (default: 600).
#   LDID               Override ldid path (default: "ldid" from PATH, if present).
#
# Output: ./Probe.ipa  (Payload/Probe.app/{Probe,Info.plist}, ad-hoc/ldid-signed)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

MINOS="${PROBE_MINOS:-16.1}"
APP_NAME="Probe"
BUILD_DIR="$SCRIPT_DIR/build"
APP_DIR="$BUILD_DIR/Payload/$APP_NAME.app"
IPA_PATH="$SCRIPT_DIR/$APP_NAME.ipa"

log() { echo "[$(date '+%H:%M:%S')] $*"; }

run_timed() {
    local limit="$1"; shift
    if command -v timeout >/dev/null 2>&1; then
        timeout "$limit" "$@"
    elif command -v gtimeout >/dev/null 2>&1; then
        gtimeout "$limit" "$@"
    elif command -v perl >/dev/null 2>&1; then
        perl -e 'my $t = shift; alarm $t; exec @ARGV or die "exec failed: $!"' "$limit" "$@"
    else
        log "warning: no timeout/gtimeout/perl; running untimed: $*"
        "$@"
    fi
}

# --- Resolve SDK -----------------------------------------------------------
if [ -n "${IPHONEOS_SDK:-}" ]; then
    SDK="$IPHONEOS_SDK"
else
    SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
fi

# --- Resolve compile target ------------------------------------------------
# "auto": target the SDK's own OS version (native swiftinterface always
# matches the host swiftc), then patch Mach-O minos -> $MINOS afterwards.
# This avoids both Swift-version SDK rejection (Theos 16.5 SDK built with
# Swift 5.8 vs runner Swift 6.1) and slow/hanging deployment-target
# lowering when compiling an old target against a much newer SDK.
SDKVER=""
if [[ "$(basename "$SDK")" =~ iPhoneOS([0-9]+\.[0-9]+) ]]; then
    SDKVER="${BASH_REMATCH[1]}"
fi
PROBE_TARGET_SDK="${PROBE_TARGET_SDK:-auto}"
if [ "$PROBE_TARGET_SDK" != "auto" ]; then
    TARGET_SDK="$PROBE_TARGET_SDK"
elif [ -n "$SDKVER" ]; then
    TARGET_SDK="$SDKVER"
else
    TARGET_SDK="$MINOS"
fi
TARGET="arm64-apple-ios${TARGET_SDK}"
NEED_PATCH=0
if [ "$TARGET_SDK" != "$MINOS" ]; then
    NEED_PATCH=1
fi

echo "SDK:        $SDK"
echo "Target:     $TARGET (PROBE_TARGET_SDK=$PROBE_TARGET_SDK, minos=$MINOS, patch=$NEED_PATCH)"

if [ ! -d "$SDK" ]; then
    echo "error: SDK not found at: $SDK" >&2
    echo "Set IPHONEOS_SDK to an iPhoneOS SDK path." >&2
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
log "swiftc starting (timeout ${PROBE_SWIFTC_TIMEOUT:-600}s) ..."
run_timed "${PROBE_SWIFTC_TIMEOUT:-600}" swiftc -parse-as-library \
    -target "$TARGET" \
    -sdk "$SDK" \
    "$SCRIPT_DIR/ProbeApp.swift" \
    -framework SwiftUI \
    -framework UIKit \
    -lswiftCore \
    -o "$APP_DIR/$APP_NAME"
log "swiftc done."

# --- Patch Mach-O minos down to $MINOS (before signing) --------------------
if [ "$NEED_PATCH" -eq 1 ]; then
    log "patching Mach-O minos to $MINOS ..."
    python3 "$SCRIPT_DIR/patch_minos.py" "$APP_DIR/$APP_NAME" "$MINOS"
fi

cp "$SCRIPT_DIR/Info.plist" "$APP_DIR/Info.plist"
chmod +x "$APP_DIR/$APP_NAME"

# --- Sign (TrollStore tolerates ad-hoc / ldid); signing is best-effort ------
LDID_BIN="${LDID:-ldid}"
if command -v "$LDID_BIN" >/dev/null 2>&1; then
    echo "Signing with ldid -S ..."
    "$LDID_BIN" -S "$APP_DIR/$APP_NAME" || echo "warning: ldid failed; leaving binary as-is." >&2
elif command -v codesign >/dev/null 2>&1; then
    echo "ldid not found; falling back to ad-hoc codesign ..."
    codesign --force --sign - "$APP_DIR/$APP_NAME" || echo "warning: codesign failed; leaving binary unsigned." >&2
else
    echo "warning: neither ldid nor codesign found; leaving binary unsigned." >&2
    echo "warning: TrollStore installs ad-hoc/ldid-signed IPAs only." >&2
fi

# --- Package IPA -----------------------------------------------------------
log "Packaging $IPA_PATH ..."
(cd "$BUILD_DIR" && zip -qry "$IPA_PATH" Payload)

log "Done: $IPA_PATH"
ls -lh "$IPA_PATH"
