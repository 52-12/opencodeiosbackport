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

# Observation framework replacement (Swift). Missing on iOS < 17.
SWIFTC="$(xcrun --sdk iphoneos --find swiftc 2>/dev/null || command -v swiftc || true)"
if [ -n "$SWIFTC" ]; then
  "$SWIFTC" \
    -target arm64-apple-ios16.0 \
    -isysroot "$SDK" \
    -emit-library \
    -module-name Observation \
    -Xlinker -install_name \
    -Xlinker @executable_path/Frameworks/libswiftObservation.dylib \
    -o libswiftObservation.dylib \
    Observation.swift
  if command -v ldid >/dev/null 2>&1; then
    ldid -S libswiftObservation.dylib
  fi
fi

file libiOS16Compat.dylib libswiftObservation.dylib 2>/dev/null || file libiOS16Compat.dylib
