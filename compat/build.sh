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
  compat.c compat.m chkstk.S rr.S thunks.S

if command -v ldid >/dev/null 2>&1; then
  ldid -S libiOS16Compat.dylib
fi

file libiOS16Compat.dylib
