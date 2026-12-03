# OpenCode iOS 16.1 backport

This repository builds a small compatibility dylib used by the official
OpenCode iOS app when it is run on iOS 16.1 (rootless).

## Where the runner lives

The build runs on GitHub's hosted **macOS** runner. Nothing needs to be
installed in WSL: the workflow is a file in this repository
(`.github/workflows/macos.yml`), and GitHub executes it on its own macOS VM.

The `gh` CLI is only used from the local machine (Windows or WSL) to trigger
and watch the run.

## Local prerequisites

```powershell
scoop install gh
gh auth login
```

## Build

```powershell
gh workflow run macos.yml
gh run list --workflow macos.yml
gh run watch
```

The workflow uploads `libiOS16Compat` as an artifact. Download it with:

```powershell
gh run download <run-id> -n libiOS16Compat
```

## Optional: SwiftDump

Trigger the `swiftdump` job with a direct IPA URL:

```powershell
gh workflow run macos.yml `
  -f run_swiftdump=true `
  -f ipa_url=https://example.com/OpenCode.ipa
```

The dump is uploaded as the `swiftdump` artifact.

## Current compatibility shims

- `ContiguousArray<AnyObject>` pre-specialized entry points (`_Ts5`) forward
  to the iOS 16.1 generic implementations using the metadata for
  `ContiguousArray<AnyObject>`, not the metadata for `AnyObject`.
- Missing Swift/ObjC runtime symbols are provided by `compat.c`/`compat.m`.
- `_swift_retain_xN` / `_swift_release_xN` helpers are in `rr.S`.
- `___chkstk_darwin` is in `chkstk.S`.
