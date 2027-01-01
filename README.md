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
schedule  manage a per-user launchd auto-clean agent (install/uninstall/status)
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
./build/tests/core_tests      # 98 checks (scanner, classifier, cleaner, cancel, launchd schedule)
./build/tests/bridge_tests    # 38 checks (C bridge, dedupe, allowlist, cancel, gates, schedule bridge)
```

Optional CLI install (so scheduled jobs point at a stable binary instead of `build/`):

```sh
cmake --install build --prefix ~/.local   # installs ~/.local/bin/diskhopper
```

## Usage (CLI)

```sh
diskhopper scan ~                    # tree of allocated sizes, JSON with --json
diskhopper report ~                  # SAFE / REVIEW / PROTECTED totals (--json supported)
diskhopper explain ~/Downloads       # what is this path really made of (human-readable)
diskhopper clean --review --yes ~    # send REVIEW caches to the Trash
diskhopper clean --review --dry-run --json ~  # preview a REVIEW plan as JSON
diskhopper clean --safe --force --dry-run ~   # preview permanent deletes of SAFE items
diskhopper schedule install --dry-run --interval 12h   # preview a launchd agent (writes nothing)
diskhopper schedule install --yes --interval 12h       # install + load per-user LaunchAgent
diskhopper schedule status --json                      # plist + live launchd state as JSON
diskhopper schedule uninstall --yes                    # unload + remove the LaunchAgent
```

### Common flags

| Flag | Commands | Meaning |
| --- | --- | --- |
| `--depth N` | `scan` | Max tree depth to print / include in JSON (default: 2, range 0–1000) |
| `--top N` | `report`, `explain`, `clean`, `schedule install` | Top entries to list; for `clean`/scheduled runs, caps items per run (default: 10) |
| `--threads N` | `scan`, `report`, `explain`, `clean` | Scanner worker threads (default: CPU count, range 0–1024) |
| `--json` | `scan`, `report`, `clean`, `schedule` | Emit machine-readable JSON (`--json` wins over `--quiet`) |
| `--quiet` / `-q` | all | Suppress human-readable stdout (errors/refusals still go to stderr) |
| `--safe` / `--review` | `clean`, `schedule install` | Select categories (`clean` requires at least one; `schedule install` defaults to `--review` when neither is given) |
| `--dry-run` | `clean`, `schedule install`, `schedule uninstall` | Print/emit the plan without touching files, loading launchd jobs, or requiring `--yes` (exits `0`) |
| `--yes` | `clean`, `schedule install`, `schedule uninstall` | Actually execute the clean plan or apply the schedule change |
| `--force` | `clean`, `schedule install` | Permanently delete SAFE items instead of Trash (requires `--safe` + Time Machine destination) |
| `--audit FILE` | `clean`, `schedule install` | Append a per-path session audit log (`schedule install` defaults to `~/.diskhopper/audit.log`) |
| `--interval T` | `schedule install` | Run interval in seconds or suffixed (`30m`, `12h`, `7d`); default `86400` (24h), minimum `300` (5m) |
| `--label NAME` | `schedule` | LaunchAgent label (default `com.diskhopper.auto`; letters/digits/`.`/`-`, no `..`) |
| `--binary FILE` | `schedule install` | Binary path written into the plist (default: current executable's canonical path) |
| `--run-at-load` | `schedule install` | Also set `RunAtLoad` so launchd runs the job as soon as it is loaded (on bootstrap and at login) (default: off) |
| `--agents-dir DIR` | `schedule` | Override `~/Library/LaunchAgents` directory |

### Exit codes and JSON refusals

Shared exit codes for `clean` and `schedule`:

- `0` — success: `clean` completed with 0 failed items, dry-run, or nothing cleanable; `schedule ... --dry-run` preview; `schedule install/uninstall --yes` applied; `schedule status` query succeeded (inspect `loaded` / `plist_exists`).
- `1` — execution failed (including partial clean failures where `failed > 0`), `launchctl bootstrap` failed, or a safety gate refused to run.
- `2` — invalid command-line arguments (unknown option/subcommand, non-numeric or out-of-range `--top`/`--depth`/`--threads`, invalid `--interval`, invalid `--label`, `--top 0` for schedule, `--force` without `--safe` on `schedule install`).

Refusals emit structured JSON when `--json` is set, e.g. for `clean`:

```json
{"error":true,"code":"confirmation_required","message":"confirmation required; rerun with --yes to execute","planned":3,"planned_bytes":123456}
```

For `schedule install` / `schedule uninstall`, a refusal is a **single** JSON object with `"applied":false` plus `"error":true,"code":"...","message":"..."` (for `schedule install` without `--yes` it also includes the full preview fields and `plist_xml`).

Refusal / gate `code` values:
- `confirmation_required` — missing `--yes` (exit `1`; use `--dry-run` for an exit-`0` preview)
- `time_machine_required` — `--force` requested but Time Machine has no configured destination (checked at schedule-install time and again at every clean run)
- `binary_not_found` — `schedule install` binary path is missing or not executable (exit `1`)
- `target_not_found` — `schedule install` target directory does not exist (exit `1`)
- `root_not_allowed` — `schedule install/uninstall --yes` attempted as root/sudo (LaunchAgents are per-user; exit `1`)

When nothing matches a `clean` plan, `--json` emits `{"planned":0,...,"note":"nothing_cleanable"}` with exit code `0`.

### Scheduled auto-clean (`diskhopper schedule`, macOS launchd)

`diskhopper schedule` writes `~/Library/LaunchAgents/<label>.plist`, loads it with `launchctl bootstrap gui/<uid>`, and manages it for you — no manual plist editing, no hard-coded usernames:

- **Safe by default**: default subcommand behavior is a preview — `install`/`uninstall` make **zero** filesystem changes and run **zero** `launchctl` commands unless `--yes` is passed (`--dry-run` previews and exits `0`). Install never runs a clean immediately (`RunAtLoad` defaults to `false` and nothing is `kickstart`ed).
- **Trash-first by default**: defaults to `--review` only, and without `--force` every selected category (even `SAFE`) goes to **Trash**. Adding `--force` requires `--safe` and a configured Time Machine destination at install time, and the cleaner re-checks Time Machine and all protection rules at run time.
- **Audited & logged**: every scheduled run appends per-path entries to `~/.diskhopper/audit.log` by default and writes stdout/stderr logs to `~/Library/Logs/diskhopper-auto.log` and `diskhopper-auto.err` (for custom `--label`, `~/Library/Logs/<label>.log` / `.err`).
- **Atomic & rollback-safe**: plist XML is properly escaped, written atomically with `0644` permissions, and rolled back (previous plist restored, or new unbootstrapped plist removed) if `launchctl` fails to load it. `ProcessType` is set to `Background`.
- **Safe process execution**: `launchctl` is spawned via `posix_spawnp` with an argument vector (never through a shell).
- **Idempotent uninstall**: `schedule uninstall --yes` boots out the service and removes its plist; logs and audit files are left intact.

Useful extras:
```sh
# Stable binary location so rebuilding/deleting build/ doesn't break the schedule:
cmake --install build --prefix ~/.local
~/.local/bin/diskhopper schedule install --yes --binary ~/.local/bin/diskhopper --interval 12h

# Trigger a run right now (not run automatically on install):
launchctl kickstart -k "gui/$(id -u)/com.diskhopper.auto"

# Multiple independent schedules with separate labels:
diskhopper schedule install --yes --label com.diskhopper.caches --review ~/Library/Caches

# Remove them:
diskhopper schedule uninstall --yes --label com.diskhopper.caches
diskhopper schedule uninstall --yes
```

See [docs/SCHEDULING.md](docs/SCHEDULING.md) for full `status` fields, JSON schemas, and manual plist notes.

## SwiftUI macOS app

### Build a `.app` bundle and DMG (with icon)

```sh
bash scripts/build_macos_app.sh
```

This renders the vector logo and `.icns`, builds the C++ `diskhopper` CLI via CMake and the release SwiftUI executable via SwiftPM, places the CLI inside `Diskhopper.app/Contents/Helpers/diskhopper` (in `Helpers/`, not `MacOS/`, to avoid a case-insensitive filename collision with `Diskhopper` on default APFS), ad-hoc code-signs the inner CLI first and then the outer `.app`, verifies the signature (`codesign --verify --deep --strict`), smoke-tests the bundled CLI, and produces a drag-and-drop DMG (`Diskhopper-0.6.0-macOS-arm64.dmg`) with an `/Applications` symlink and volume icon.

Because the CLI is bundled at a fixed relative location inside the `.app`, schedules created by the app point to `Diskhopper.app/Contents/Helpers/diskhopper` — a stable path that doesn't break when `build/` is deleted (keep `Diskhopper.app` in `/Applications` so that path stays put).

Run or install it:

```sh
open build/app-bundle/Diskhopper.app
# or copy to /Applications/Diskhopper.app and open from Spotlight/Launchpad
```

The bundle is ad-hoc signed for local use (not notarized), so macOS Gatekeeper may ask you to right-click **Open** on first launch. All safety gates apply inside the GUI, including scheduled runs.

### Using `diskhopper` in Terminal from the app (Install CLI)

DMG users get both the GUI and the CLI in one download — the CLI binary lives inside `Diskhopper.app/Contents/Helpers/diskhopper`. To call it directly from Terminal:

1. Open **Diskhopper → Automation tab → Command-line tool**.
2. Click **Install CLI**. This creates a symlink at `~/.local/bin/diskhopper` pointing to the bundled CLI (no `sudo`, no password). It never overwrites a non-symlink file you already have at that path, and never touches the app bundle itself.
3. If `~/.local/bin` isn't on your `PATH` yet, click **Copy PATH command** and paste it into Terminal (or add `export PATH="$HOME/.local/bin:$PATH"` to `~/.zshrc`).

In the app you can also **Remove Link** to delete just that symlink (logs and schedules are unaffected).

You can also link to it manually if you prefer:
```sh
mkdir -p ~/.local/bin
ln -sf /Applications/Diskhopper.app/Contents/Helpers/diskhopper ~/.local/bin/diskhopper
```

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
- **Automation tab** (always visible at the top, even before scanning finishes):
  - **Command-line tool card**: shows the bundled CLI path, whether `~/.local/bin/diskhopper` is linked, and whether `~/.local/bin` appears on your `PATH`; buttons to **Install CLI** / **Re-link CLI**, **Remove Link** (removes only the symlink), and **Copy PATH command**.
  - **Automatic cleanup (launchd) card**: live status badge (`Off`, `Enabled`, `Running`, or `Not loaded` when a plist exists on disk but isn't loaded), last exit code, parsed target/interval/categories/top-N/mode, and warnings (e.g. `--force` enabled, missing binary or target folder, unloaded plist).
  - **Schedule settings**: interval presets (1h, 6h, 12h, Daily, Weekly — and displays any custom interval already in the plist) plus a **custom interval** field (`30m`, `2h`, `7d` or seconds, minimum 5 minutes), target folder (default `~`, with Browse or `Use scan path`), `REVIEW` and `SAFE` checkboxes, per-run item cap, `RunAtLoad` toggle (off by default; label explains it runs immediately on load as well as at login), and a `Permanently delete SAFE items` toggle that is disabled unless Time Machine has a backup destination.
  - **Confirmed, non-surprising actions**: Enable/Update and Disable & Remove both show a confirmation dialog spelling out folder, interval, categories, Trash vs permanent behavior, binary path, and whether a run starts immediately. Enabling bootstraps `com.diskhopper.auto` via the C bridge (`dh_schedule_install`) without kickstarting a run (unless `RunAtLoad` is on, which launchd runs on load). **Run Now** is a separate, explicit button (`dh_schedule_kickstart` → `launchctl kickstart -k`). **Disable & Remove** (`dh_schedule_uninstall`) boots out the agent and removes its plist while keeping logs and audit history.
  - **Logs & files** menu: Reveal audit log, plist, or schedule log files in Finder.
  - The GUI never edits plists by hand: it calls the C bridge schedule API (`dh_schedule_manager_*`, `dh_schedule_status`, `dh_schedule_install`, `dh_schedule_uninstall`) which shares the exact `Schedule.cpp` implementation, validation, and rollback logic used by `diskhopper schedule`.

The CLI and the C++ `Schedule` backend remain the canonical reference for all safety invariants.

## Benchmarks

Measured on Apple Silicon, macOS 27, AppleClang 21, Release build. Allocated size uses `st_blocks * 512` (sparse-aware); hard links are counted once. The scanner shards the walk across worker threads (`--threads N`, default = CPU count).

| Path | Items | Allocated | Scan time | Throughput |
| --- | --- | --- | --- | --- |
| `~/Documents` | 6,876 | - | 0.03 s | ~230k items/s |
| `~/` (home) | 866,630 | 50.2 GB | 6.39 s | ~136k items/s |

Home scan counts 866k items including 31.7k symlinks; the previous single-threaded walk took 26.78 s (~32k items/s), so parallelism is ~4x faster here.

## Layout

```
core/          C++17 libraries (scanner, rules, classifier, cleaner, platform + launchd schedule, safety, C bridge incl. schedule bridge)
cli/           diskhopper executable (scan, report, explain, clean, schedule)
macos/         SwiftUI app sources (incl. AutomationView + ScheduleAutomation), bundled logo resource, and AppBundle templates
assets/brand/  Brand logo PNG
scripts/       render_icon.swift (logo/.icns generator) and build_macos_app.sh (bundles CLI in Contents/Helpers, signs, builds .app + DMG)
rules/         (rule source data for generation)
docs/          Design notes and scheduling guide
tests/         core_tests (98 checks) and bridge_tests (38 checks) via CTest
```

## Roadmap

- v0.1 scanner + JSON  - done
- v0.2 classifier, safety model, report/explain - done
- v0.3 cleaner with Trash-first + Time Machine gate - done
- v0.4 developer rule packs (pip/uv/brew/yarn/pnpm/bun/pods, codex/opencode/dart cache layout, .config/.docker/.netrc protection) - done
- v0.5 SwiftUI app - done
- v0.6 automation-ready CLI (JSON report/clean, structured refusals, `diskhopper schedule` launchd wrapper), launchd schedule guide, GUI **Automation** tab (schedule toggle via C bridge + bundled CLI + **Install CLI** helper), and refreshed SwiftUI UX (icon/branding, per-item selection, search, cancellable guarded scans, non-overlapping clean lists, auto-refresh, `.app`/DMG packaging) - done (see `docs/SCHEDULING.md`)

### Next up

- User config file for allow/deny paths, extra protection rules, and custom cache rules
- Richer scan progress (percent / live bytes) in the SwiftUI app; CLI now prints a live stderr progress line (files + allocated bytes) during scans
- Run and badge the GitHub Actions CI workflow (`.github/workflows/ci.yml`) on PRs/main; keep JSON schema stable (`schema_version: 1` + `action` on scan/report/clean/schedule JSON)
- Notarized/Developer ID release packaging (helper script: `scripts/notarize_macos_app.sh`; requires Apple Developer ID + notarization profile)
