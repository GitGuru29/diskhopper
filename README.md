<p align="center">
  <img src="assets/brand/logo.png" width="128" alt="Diskhopper logo">
</p>

<h1 align="center">diskhopper</h1>

<p align="center">A native macOS storage analyzer and safety-first cleanup utility (CLI + SwiftUI app).</p>

Read-only analysis first, safe recovery-oriented cleanup second, with a hard-coded safety model as the final barrier.

```
scan      map every path and its real allocated size
report    classify storage as SAFE / REVIEW / PROTECTED
explain   why a path uses its space
clean     remove caches; REVIEW -> Trash, SAFE -> permanent only behind gates
```

## Safety model

Every path is classified on three axes, checked **again at delete time**:

- **SAFE** - deterministic, regenerable (build caches, system logs). Moves to **Trash** by default; permanent deletion is allowed only with explicit opt-in (`--force` in CLI, `Delete SAFE permanently` in GUI) and only if Time Machine has a backup destination.
- **REVIEW** - potentially removable, review before deleting (node_modules, Xcode data, package caches). Always goes to **Trash**, never permanent.
- **PROTECTED** - never offered for cleanup: user documents, home, system, secrets. 21 hard-coded protection roots support the policy; unclassified paths are protected by default.
- Project trees (`.git`, `package.json`, `Cargo.toml`, ...) are detected and protected as a single unit.

Deletion refuses symlink targets and missing paths, re-checks protected-path rules against canonicalized paths at delete time, treats a canceled or failed Trash operation as a failure, and appends sessions to an optional audit file. The cleaner never shells out - only direct filesystem/CoreServices APIs.

Nothing is ever recommended for deletion if a protection rule matches.

## Build and test

Requires macOS, CMake >= 3.20, and a C++17 compiler (CoreServices is linked for Trash/Time Machine APIs).

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
# or run test binaries directly:
./build/tests/core_tests      # 61 checks (scanner, classifier, cleaner, cancel)
./build/tests/bridge_tests    # 16 checks (C bridge, dedupe, allowlist, cancel, gates)
```

## Usage (CLI)

```sh
diskhopper scan ~                    # tree of allocated sizes, JSON with --json
diskhopper report ~                  # SAFE / REVIEW / PROTECTED totals (--json supported)
diskhopper explain ~/Downloads       # what is this path really made of (human-readable)
diskhopper clean --review --yes ~    # send REVIEW caches to the Trash
diskhopper clean --review --dry-run --json ~  # preview a REVIEW plan as JSON
diskhopper clean --safe --force --dry-run ~   # preview permanent deletes of SAFE items
```

### Common flags

| Flag | Commands | Meaning |
| --- | --- | --- |
| `--depth N` | `scan` | Max tree depth to print / include in JSON (default: 2) |
| `--top N` | `report`, `explain`, `clean` | Top entries to list; for `clean`, also caps the plan at N items (default: 10) |
| `--threads N` | all | Scanner worker threads (default: CPU count) |
| `--json` | `scan`, `report`, `clean` | Emit machine-readable JSON |
| `--quiet` / `-q` | all | Suppress human-readable stdout (errors still go to stderr) |
| `--safe` / `--review` | `clean` | Select categories to clean (at least one required) |
| `--dry-run` | `clean` | Print/emit the plan without touching files or requiring `--yes` |
| `--yes` | `clean` | Actually execute the plan (required unless `--dry-run`) |
| `--force` | `clean` | Permanently delete SAFE items instead of Trash (requires Time Machine destination) |
| `--audit FILE` | `clean` | Append a per-path session audit log to `FILE` |

### `clean` exit codes and JSON refusals

`clean` returns `0` only when the run succeeded (completed, dry-run, or nothing cleanable), and `1` when execution failed or a safety gate refused to run (`2` for command-line parsing errors). Refusals emit structured JSON when `--json` is set, e.g.:

```json
{"error":true,"code":"confirmation_required","message":"confirmation required; rerun with --yes to execute","planned":3,"planned_bytes":123456}
```

Refusal `code` values:
- `confirmation_required` - missing `--yes`
- `time_machine_required` - `--force` requested but Time Machine has no configured destination

When nothing matches the plan, `--json` emits `{"planned":0,...,"note":"nothing_cleanable"}` with exit code `0`.

## SwiftUI macOS app

### Build a `.app` bundle and DMG (with icon)

```sh
bash scripts/build_macos_app.sh
```

This renders the vector logo and `.icns`, builds the release SwiftUI executable via SwiftPM, assembles and ad-hoc code-signs `build/app-bundle/Diskhopper.app`, and produces a drag-and-drop DMG (`Diskhopper-0.6.0-macOS-arm64.dmg`) with an `/Applications` symlink and volume icon.

Run or install it:

```sh
open build/app-bundle/Diskhopper.app
# or copy to /Applications/Diskhopper.app and open from Spotlight/Launchpad
```

The bundle is ad-hoc signed for local use (not notarized), so macOS Gatekeeper may ask you to right-click **Open** on first launch. All safety gates still apply inside the GUI; for scheduled/unattended use prefer the CLI.

### Development build via SwiftPM

```sh
swift build
swift run DiskhopperApp        # or .build/debug/DiskhopperApp
```

Logo resources are bundled through SwiftPM (`Resources/logo.png`); the `.app` script also places `AppIcon.icns` and `logo.png` into `Contents/Resources` and sets `CFBundleIconFile`.

### App icon and logo

The brand icon is a native vector drawing (AppKit/CoreGraphics) — emerald-to-teal squircle with a disk platter and a hop arrow — so every size from 16px to 1024px is rendered crisply without external services.

```sh
swift scripts/render_icon.swift
```

Outputs:
- `assets/brand/logo.png` — README / brand preview
- `macos/Sources/DiskhopperApp/Resources/logo.png` — in-app header logo
- `macos/AppBundle/AppIcon.icns` — macOS bundle icon

### GUI features and UX

- **Header & status**: brand logo, Time Machine status pill (`Time Machine ready` vs `Trash-only mode`).
- **Path bar**: type a path (supports `~`), Browse (`⌘O`), Rescan (`⌘R`), quick-scan chips for common cache roots (Home, Caches, Xcode, `.npm`, `.cache`, Cargo, Gradle — shown when present).
- **Cancellable scans & stale-result safety**: linear progress bar, Cancel (`Esc`), Restart while scanning; new scans cooperatively cancel older ones via a C `DhCancelToken`, results carry a generation counter so out-of-order completions are discarded, and C handles are ARC-managed (`@unchecked Sendable` boxes) so closing a window or rescanning never causes use-after-free.
- **Overview**: metric cards (total allocated, cleanable, SAFE, REVIEW), SAFE/REVIEW/PROTECTED proportional bar, and skipped-unreadable item count.
- **Cleanable tab**:
  - Per-item checkboxes (click row or checkbox to toggle) with category toggles replaced by explicit selection counts.
  - Search filter plus `All / SAFE / REVIEW` segmented filter, `Select shown` / `Deselect shown` buttons, and context menu (`Select Only This`, `Uncheck`/`Check`, `Reveal in Finder`, `Scan This Folder`, `Copy Path`).
  - Non-overlapping discovery (skips descendants of an already-selected parent rule so sizes are not double-counted and parents aren't trashed out from under children).
- **Largest folders tab**: top immediate subdirectories with size bars, safety color coding, and one-click `Scan` drill-down + Finder reveal.
- **Cleaning & confirmation**: confirmation sheet states exact Trash vs permanent counts; `Delete SAFE permanently` is only enabled when Time Machine has a destination and SAFE items are checked. Only explicitly selected paths run through `dh_clean_items()`, which re-validates that every path belongs to the scan's cleanable allowlist, deduplicates overlaps, always sends REVIEW to Trash, and re-runs `Cleaner` delete-time protection, symlink, and Time Machine gates.
- **Non-blocking result summary**: inline banner with items moved/deleted, bytes reclaimed, failure count and first error message, `Open Trash` shortcut when items went to Trash, and automatic post-clean rescan that preserves still-valid selections.
- **Audit log**: every GUI clean session appends to `~/.diskhopper/audit.log` (click the footer audit button to reveal it in Finder).

The CLI remains the canonical reference for all safety invariants.

## Benchmarks

Measured on Apple Silicon, macOS 27, AppleClang 21, Release build. Allocated size uses `st_blocks * 512` (sparse-aware); hard links are counted once. The scanner shards the walk across worker threads (`--threads N`, default = CPU count).

| Path | Items | Allocated | Scan time | Throughput |
| --- | --- | --- | --- | --- |
| `~/Documents` | 6,876 | - | 0.03 s | ~230k items/s |
| `~/` (home) | 866,630 | 50.2 GB | 6.39 s | ~136k items/s |

Home scan counts 866k items including 31.7k symlinks; the previous single-threaded walk took 26.78 s (~32k items/s), so parallelism is ~4x faster here.

## Layout

```
core/          C++17 libraries (scanner, rules, classifier, cleaner, platform, safety, C bridge)
cli/           diskhopper executable
macos/         SwiftUI app sources, bundled logo resource, and AppBundle templates (Info.plist, AppIcon.icns)
assets/brand/  Brand logo PNG
scripts/       render_icon.swift (logo/.icns generator) and build_macos_app.sh (.app + DMG packager)
rules/         (rule source data for generation)
docs/          Design notes and scheduling guide
tests/         core_tests (61 checks) and bridge_tests (16 checks) via CTest
```

## Roadmap

- v0.1 scanner + JSON  - done
- v0.2 classifier, safety model, report/explain - done
- v0.3 cleaner with Trash-first + Time Machine gate - done
- v0.4 developer rule packs (pip/uv/brew/yarn/pnpm/bun/pods, codex/opencode/dart cache layout, .config/.docker/.netrc protection) - done
- v0.5 SwiftUI app - done
- v0.6 automation-ready CLI (JSON report/clean, structured refusals), launchd schedule guide, and refreshed SwiftUI UX (icon/branding, per-item selection, search, cancellable guarded scans, non-overlapping clean lists, auto-refresh, `.app`/DMG packaging) - done (see `docs/SCHEDULING.md`)

### Next up

- User config file for allow/deny paths, extra protection rules, and custom cache rules
- Scan progress percentage / live bytes counter in the SwiftUI app and CLI
- `diskhopper schedule install/uninstall/status` wrapper for launchd setup
- CI build/test pipeline, versioned JSON schema, and notarized release packaging

## Scheduled auto-clean (macOS launchd)

See [docs/SCHEDULING.md](docs/SCHEDULING.md) for setup. Safety gates apply: REVIEW→Trash, SAFE requires Time Machine + explicit consent.
