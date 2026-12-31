# diskhopper

A native storage analyzer and cleanup utility for macOS. Read-only analysis first, safe recovery-oriented cleanup second, with a hard-coded safety model as the final barrier.

```
scan      map every path and its real allocated size
report    classify storage as SAFE / REVIEW / PROTECTED
explain   why a path uses its space
clean     remove caches; REVIEW -> Trash, SAFE -> permanent only behind gates
```

## Safety model

Every path is classified on three axes, checked **again at delete time**:

- **SAFE** - deterministic, regenerable (build caches, system logs). Moves to **Trash** by default; permanent deletion is allowed only with `--force` and only if Time Machine has a backup destination.
- **REVIEW** - potentially removable, review before deleting (node_modules, Xcode data, package caches). Always goes to **Trash**, never permanent.
- **PROTECTED** - never offered for cleanup: user documents, home, system, secrets. 21 hard-coded protection roots support the policy; unclassified paths are protected by default.
- Project trees (`.git`, `package.json`, `Cargo.toml`, ...) are detected and protected as a single unit.

Deletion refuses symlink targets and missing paths, re-checks protected-path rules against canonicalized paths at delete time, treats a canceled or failed Trash operation as a failure, and appends sessions to an optional audit file. The cleaner never shells out - only direct filesystem/CoreServices APIs.

Nothing is ever recommended for deletion if a protection rule matches.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
# or run directly:
./build/tests/core_tests      # 57 checks
```

Requires macOS (CoreServices), CMake >= 3.20, and a C++17 compiler.

## Usage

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

## Benchmarks

Measured on Apple Silicon, macOS 27, AppleClang 21, Release build. Allocated size uses `st_blocks * 512` (sparse-aware); hard links are counted once. The scanner shards the walk across worker threads (`--threads N`, default = CPU count).

| Path | Items | Allocated | Scan time | Throughput |
| --- | --- | --- | --- | --- |
| `~/Documents` | 6,876 | - | 0.03 s | ~230k items/s |
| `~/` (home) | 866,630 | 50.2 GB | 6.39 s | ~136k items/s |

Home scan counts 866k items including 31.7k symlinks; the previous single-threaded walk took 26.78 s (~32k items/s), so parallelism is ~4x faster here.

## Layout

```
core/     C++17 libraries (scanner, rules, classifier, cleaner, platform, safety)
cli/      diskhopper executable
macos/    SwiftUI app (v0.5)
rules/    (rule source data for generation)
docs/     (design notes)
tests/    core_tests - 57 checks via CTest
```

## Roadmap

- v0.1 scanner + JSON  - done
- v0.2 classifier, safety model, report/explain - done
- v0.3 cleaner with Trash-first + Time Machine gate - done
- v0.4 developer rule packs (pip/uv/brew/yarn/pnpm/bun/pods, codex/opencode/dart cache layout, .config/.docker/.netrc protection) - done
- v0.5 SwiftUI app - done
- v0.6 automation-ready CLI (JSON report/clean, structured refusals) + launchd schedule guide - done (see `docs/SCHEDULING.md`)

### Next up

- User config file for allow/deny paths, extra protection rules, and custom cache rules
- Scan progress reporting, cancellation, and out-of-order result guards in the SwiftUI app
- Refresh GUI state after cleaning and confirm before permanent deletion
- `diskhopper schedule install/uninstall/status` wrapper for launchd setup
- CI build/test pipeline, versioned JSON schema, and notarized release packaging

## SwiftUI GUI

```bash
swift build
./.build/debug/DiskhopperApp
```

- Runs on top of the same C++ core (parallel scanner, safety model, rules)
- REVIEW items move to Trash; SAFE items move to Trash by default
- Permanent delete of SAFE items is only allowed when Time Machine has a destination
- Audit log written to `~/.diskhopper/audit.log`
- Auto-scans on launch; paths can be browsed or typed and scanned

The CLI remains the canonical reference for all safety invariants.

## v0.6: Scheduled auto-clean (macOS launchd)

See [docs/SCHEDULING.md](docs/SCHEDULING.md) for setup. Safety gates apply: REVIEW→Trash, SAFE requires Time Machine + explicit consent.
