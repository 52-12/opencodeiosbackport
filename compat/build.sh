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
  compat.c compat.m chkstk.S rr.S thunks.S ts5_newbuffer.c typeref_table.c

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
  # Attempt the overlay build; the macOS runner's iOS 18.5 SDK swiftinterface
  # layout differs (and its Swift 6.x compiler activates the _TaskModifier2
  # section), so a failure there is non-fatal: build the overlay on device
  # with the 16.1 SDK instead.
  if "$SWIFTC" \
      -target arm64-apple-ios16.0 \
      -sdk "$SDK" \
      -emit-module \
      -module-name Observation \
      -emit-module-path Observation.swiftmodule \
      Observation.swift 2>/dev/null && \
    "$SWIFTC" \
      -target arm64-apple-ios16.0 \
      -sdk "$SDK" \
      -emit-library \
      -swift-version 5 \
      -enable-library-evolution \
      -module-name SwiftUIOverlay \
      -module-abi-name SwiftUI \
      -I . \
      -Xlinker -install_name \
      -Xlinker @executable_path/Frameworks/libswiftSwiftUI.dylib \
      -o libswiftSwiftUI.dylib \
      SwiftUIOverlay.swift; then
    if command -v ldid >/dev/null 2>&1; then
      ldid -S libswiftSwiftUI.dylib
    fi
  else
    echo "note: SwiftUI overlay build failed against this SDK; skipping (build on device with 16.1 SDK)"
    rm -f libswiftSwiftUI.dylib
  fi
fi

file libiOS16Compat.dylib libswiftObservation.dylib libswiftSwiftUI.dylib 2>/dev/null || file libiOS16Compat.dylib
