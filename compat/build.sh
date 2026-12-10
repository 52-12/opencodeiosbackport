#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"

if [ -n "${IPHONEOS_SDK:-}" ]; then
  # Downloaded 16.x SDK (e.g. Theos iPhoneOS16.5.sdk on the runner):
  # its headers lack the mincore/dispatch decls that conflict with
  # our custom decls on 18.x SDKs, so no COMPAT_HAVE_SDK_DECLS.
  SDK="$IPHONEOS_SDK"
  SDKDEFS=""
else
  SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
  SDKDEFS="-DCOMPAT_HAVE_SDK_DECLS"
fi
CC="$(xcrun --sdk iphoneos --find clang)"
CXX="$(xcrun --sdk iphoneos --find clang++)"

# __swift57_hooks table (device build links hooks.o; missing here made
# runner-built dylibs silently lack the getTypeByMangledName hook).
"$CXX" \
  -target arm64-apple-ios16.0 \
  -isysroot "$SDK" \
  -O2 -c hooks.cpp -o hooks.o

# Device build links -lswiftCore -lswift_Concurrency -lc++ from the
# 16.1 SDK's usr/lib/swift; runner SDKs may not ship that dir (dyld
# cache only), so only add when present (undefined,dynamic_lookup
# resolves them at load either way).
EXTRA_LIBS=""
if [ -d "$SDK/usr/lib/swift" ]; then
  EXTRA_LIBS="-L$SDK/usr/lib/swift -lswiftCore -lswift_Concurrency -lc++"
fi

"$CC" \
  -target arm64-apple-ios16.0 \
  -isysroot "$SDK" \
  $SDKDEFS \
  -O2 \
  -dynamiclib \
  -install_name @executable_path/Frameworks/libiOS16Compat.dylib \
  -Wl,-undefined,dynamic_lookup \
  -framework UIKit \
  -framework Foundation \
  $EXTRA_LIBS \
  -o libiOS16Compat.dylib \
  compat.c compat.m chkstk.S rr.S thunks.S ts5_newbuffer.c typeref_table.c hooks.o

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

# Symbols/UIKitTraits overlays: same module-abi-name trick as the
# SwiftUI overlay. On runners with iOS >=17 SDKs the real frameworks
# already declare these types -> duplicate-definition failure is
# expected and non-fatal (build on device with the 16.1 SDK instead).
if [ -n "$SWIFTC" ]; then
  if "$SWIFTC" \
      -target arm64-apple-ios16.0 \
      -sdk "$SDK" \
      -emit-library \
      -swift-version 5 \
      -enable-library-evolution \
      -module-name SymbolsCompat \
      -module-abi-name Symbols \
      -Xlinker -install_name \
      -Xlinker @executable_path/Frameworks/libswiftSymbolsCompat.dylib \
      -o libswiftSymbolsCompat.dylib \
      Symbols.swift 2>/dev/null; then
    if command -v ldid >/dev/null 2>&1; then
      ldid -S libswiftSymbolsCompat.dylib
    fi
  else
    echo "note: SymbolsCompat overlay build failed against this SDK; skipping (build on device with 16.1 SDK)"
    rm -f libswiftSymbolsCompat.dylib
  fi

  if "$SWIFTC" \
      -target arm64-apple-ios16.0 \
      -sdk "$SDK" \
      -emit-library \
      -swift-version 5 \
      -enable-library-evolution \
      -module-name UIKitCompat \
      -module-abi-name UIKit \
      -Xlinker -install_name \
      -Xlinker @executable_path/Frameworks/libswiftUIKitCompat.dylib \
      -o libswiftUIKitCompat.dylib \
      UIKitTraits.swift 2>/dev/null; then
    if command -v ldid >/dev/null 2>&1; then
      ldid -S libswiftUIKitCompat.dylib
    fi
  else
    echo "note: UIKitCompat overlay build failed against this SDK; skipping (build on device with 16.1 SDK)"
    rm -f libswiftUIKitCompat.dylib
  fi
fi

file libiOS16Compat.dylib libswiftObservation.dylib libswiftSwiftUI.dylib 2>/dev/null || file libiOS16Compat.dylib
