#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"

SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
CC="$(xcrun --sdk iphoneos --find clang)"

"$CC" \
  -target arm64-apple-ios16.0 \
  -isysroot "$SDK" \
  -O2 \
  -dynamiclib \
  -install_name @executable_path/Frameworks/libiOS16Compat.dylib \
  -Wl,-undefined,dynamic_lookup \
  -framework UIKit \
  -framework Foundation \
  -o libiOS16Compat.dylib \
  compat.c compat.m chkstk.S rr.S thunks.S ts5_newbuffer.c

if command -v ldid >/dev/null 2>&1; then
  ldid -S libiOS16Compat.dylib
fi

# Observation framework replacement (Swift). Missing on iOS < 17.
SWIFTC="$(xcrun --sdk iphoneos --find swiftc 2>/dev/null || command -v swiftc || true)"
if [ -n "$SWIFTC" ]; then
  "$SWIFTC" \
    -target arm64-apple-ios16.0 \
    -sdk "$SDK" \
    -emit-library \
    -module-name Observation \
    -Xlinker -install_name \
    -Xlinker @executable_path/Frameworks/libswiftObservation.dylib \
    -o libswiftObservation.dylib \
    Observation.swift
  if command -v ldid >/dev/null 2>&1; then
    ldid -S libswiftObservation.dylib
  fi

  # SwiftUI overlay (DebugReplaceableView/LazyState/Bindable/onChange/Glass...).
  # Must be built against the iOS 16.1 SDK swiftinterface so the declarations
  # do not collide with the SDK's own; on the macOS runner the default SDK is
  # iOS 18.5, whose SwiftUI already declares LazyState/Bindable/etc. Skip when
  # the SDK interface already contains them (build on device instead).
  if grep -q "struct LazyState" "$SDK/System/Library/Frameworks/SwiftUI.framework/Modules/SwiftUI.swiftmodule/arm64-apple-ios.swiftinterface" 2>/dev/null; then
    echo "note: SDK already declares LazyState; skipping SwiftUI overlay (build on device with 16.1 SDK)"
  else
    "$SWIFTC" \
      -target arm64-apple-ios16.0 \
      -sdk "$SDK" \
      -emit-module \
      -module-name Observation \
      -emit-module-path Observation.swiftmodule \
      Observation.swift
    "$SWIFTC" \
      -target arm64-apple-ios16.0 \
      -sdk "$SDK" \
      -emit-library \
      -swift-version 5 \
      -module-name SwiftUIOverlay \
      -module-abi-name SwiftUI \
      -I . \
      -Xlinker -install_name \
      -Xlinker @executable_path/Frameworks/libswiftSwiftUI.dylib \
      -o libswiftSwiftUI.dylib \
      SwiftUIOverlay.swift
    if command -v ldid >/dev/null 2>&1; then
      ldid -S libswiftSwiftUI.dylib
    fi
  fi
fi

file libiOS16Compat.dylib libswiftObservation.dylib libswiftSwiftUI.dylib 2>/dev/null || file libiOS16Compat.dylib
