## Scheduled auto-clean (macOS launchd)

Diskhopper enforces the same safety gates non-interactively as interactively: REVIEW → Trash, SAFE → Trash unless `--force` + a Time Machine backup destination are present; protections and symlink checks are re-evaluated at delete time on every run.

There are two built-in ways to manage a schedule with no manual plist editing and no hard-coded `/Users/...` paths:
1. **In the Diskhopper GUI**: open the **Automation** tab → **Automatic cleanup (launchd)** card.
2. **In Terminal**: the `diskhopper schedule` subcommand (bundled inside `Diskhopper.app` or built with CMake).

Both call the exact same C++ backend (`core/platform/src/Schedule.cpp`) and enforce the exact same gates.

### GUI: Automation tab (schedule toggle + bundled CLI)

The SwiftUI app bundles the C++ CLI at `Diskhopper.app/Contents/Helpers/diskhopper` and exposes a dedicated **Automation** tab (in the top segmented picker, always reachable even while a scan is running).

**Command-line tool card ("Install CLI"):**
- Clicking **Install CLI** creates `~/.local/bin` if needed and makes `~/.local/bin/diskhopper` a **symlink** to `Diskhopper.app/Contents/Helpers/diskhopper` (resolved via `dh_bundled_cli_path()`; falls back to `build/cli/diskhopper` when running via `swift run` during development).
- **No `sudo` or password prompt** — everything is inside your home directory.
- **Never clobbers user binaries**: existing symlinks pointing elsewhere are re-pointed on Re-link, but a regular file at `~/.local/bin/diskhopper` is left untouched with an explanatory message.
- Shows whether `~/.local/bin` is on your `PATH` (checking `PATH` and shell rc files like `~/.zshrc` / `~/.zprofile`) and offers a one-click **Copy PATH command** (`export PATH="$HOME/.local/bin:$PATH"`).
- **Remove Link** deletes only the symlink at `~/.local/bin/diskhopper`.

**Automatic cleanup (launchd) card:**
- Queries status via `dh_schedule_status` on a background thread (so the UI never blocks on `launchctl print`).
- Configure interval (1h / 6h / 12h / Daily / Weekly), folder (defaults to `~`, supports `~` expansion), categories (`REVIEW` / `SAFE`), max items per run (`topN`), `RunAtLoad` (default **off**), and `Permanently delete SAFE items` (`--force`, only enabled when Time Machine has a destination and auto-enables `SAFE`).
- **Enable Automatic Cleanup** / **Update Schedule** opens a confirmation dialog summarizing all settings, then calls `dh_schedule_install` with `apply = 1` (writes plist atomically, `bootout` old if loaded, `enable` + `bootstrap`). It uses the bundled CLI binary path, so `ProgramArguments[0]` is stable. Install never calls `launchctl kickstart` — however, if you explicitly enable `RunAtLoad`, launchd itself runs the job as soon as it loads.
- **Disable & Remove** asks for confirmation and calls `dh_schedule_uninstall` with `apply = 1` (unloads + removes plist, keeps logs and audit log).
- **Run Now** calls `dh_schedule_kickstart` (`launchctl kickstart -k gui/<uid>/<label>`) only when you click it.
- Surfaces status warnings (`--force` in scheduled args, plist exists but not loaded, missing binary/target folder) and provides an **Audit log** shortcut to reveal `~/.diskhopper/audit.log` in Finder.

### 1. `diskhopper schedule` (CLI)

```sh
diskhopper schedule install --dry-run                  # preview plan + plist (exit 0, touches nothing)
diskhopper schedule install                           # preview + confirmation_required (exit 1, touches nothing)
diskhopper schedule install --yes                      # write plist to ~/Library/LaunchAgents and bootstrap it
diskhopper schedule install --yes --interval 12h --top 50
diskhopper schedule status                            # human-readable status
diskhopper schedule status --json                      # machine-readable status
diskhopper schedule uninstall --dry-run                # preview removal
diskhopper schedule uninstall --yes                    # bootout service + remove plist
```

Defaults for `schedule install`:
- **Target**: your home directory (`~`) — never the launchd working directory (`/`). Pass `PATH` (supports `~`) to scan a specific folder.
- **Categories**: `--review` only (Trash). Pass `--safe` alone for SAFE-only, or `--review --safe` for both. Without `--force`, SAFE items also go to **Trash**.
- **Interval**: `86400` seconds (24h). `--interval` accepts plain seconds or a suffix `s`/`m`/`h`/`d` (e.g. `30m`, `12h`, `7d`); minimum is `300` seconds (5 minutes).
- **Cap per run**: `--top 10` items (sorted by largest allocated size first).
- **Audit log**: `~/.diskhopper/audit.log` is always enabled for scheduled runs (`--audit FILE` overrides it; parent directory is created on install).
- **Logs**: `~/Library/Logs/diskhopper-auto.log` (stdout) and `~/Library/Logs/diskhopper-auto.err` (stderr), or `<label>.log` / `<label>.err` when using a custom `--label`. Their parent directories are created on install.
- **RunAtLoad**: `false` unless `--run-at-load` is passed. `schedule install` never invokes `launchctl kickstart`. Note that when `RunAtLoad` *is* `true`, launchd itself starts the job immediately upon `bootstrap`/load (as well as at login).
- **Label**: `com.diskhopper.auto` unless `--label NAME` is passed. Labels are restricted to `[A-Za-z0-9.-]` starting with an alphanumeric and containing no `..`, so labels can never traverse outside `LaunchAgents`.

Other `schedule` flags:
- `--binary FILE` — path to the `diskhopper` executable stored in `ProgramArguments[0]`. Defaults to the canonical path of the running binary (`_NSGetExecutablePath`). Use this when installing from `build/` but pointing the job at an installed binary.
- `--agents-dir DIR` — override `~/Library/LaunchAgents` (useful for sandboxing/testing).
- `--json` — structured JSON on every subcommand. `--json` takes precedence over `--quiet`. On refusals/previews, stdout is always a **single** valid JSON object.

### Keep the binary path stable

If you install a schedule from `build/cli/diskhopper` and later run `rm -rf build`, the LaunchAgent's binary disappears and `schedule status` will warn about it. Pick one of these stable locations:

- **Bundled app CLI (recommended for DMG users)**: keep `Diskhopper.app` in `/Applications` and let schedules point to `/Applications/Diskhopper.app/Contents/Helpers/diskhopper` (this is what the GUI's Automation tab writes by default). Or link it into `~/.local/bin` with the GUI's **Install CLI** button (or manually) and pass `--binary ~/.local/bin/diskhopper`. Note: `~/.local/bin/diskhopper` created by **Install CLI** is a symlink into the `.app`; if you move or delete `Diskhopper.app`, the symlink breaks, whereas the resolved canonical path inside `/Applications/Diskhopper.app/...` is recorded directly when scheduling from the GUI.
- **CMake install prefix**:
  ```sh
  cmake --install build --prefix ~/.local
  ~/.local/bin/diskhopper schedule install --yes --binary ~/.local/bin/diskhopper --interval 12h
  ```

Do **not** run `schedule install` or `schedule uninstall` with `sudo` — LaunchAgents are per-user agents, and running cleanup as root bypasses user permissions. The wrapper refuses `--yes` when `geteuid() == 0` with code `root_not_allowed`.

### Running a scheduled job right now / inspecting it

`schedule install` loads the job but intentionally does **not** start it immediately. To trigger a run on demand:

```sh
launchctl kickstart -k "gui/$(id -u)/com.diskhopper.auto"
tail -f ~/Library/Logs/diskhopper-auto.log
```

Reinstalling with the same label automatically `bootout`s the old service before bootstrapping the new plist and runs `launchctl enable` (so a previously disabled job becomes enabled again).

What happens under the hood on `install --yes`:
1. Validates spec (absolute program/target, interval ≥ 300s, positive `--top`, valid label, `--force` only with `--safe`, Time Machine destination when `--force`).
2. If already loaded, unloads (`launchctl bootout gui/<uid>/<label>`, falling back to `launchctl unload <plist>`).
3. Creates `LaunchAgents`, log, and audit parent directories as needed.
4. Atomically writes the plist (temp file → `chmod 0644` → rename). `0644` (not group/world writable) is required by launchd.
5. Runs `launchctl enable gui/<uid>/<label>` and `launchctl bootstrap gui/<uid> <plist>` (falling back to `launchctl load <plist>` if `bootstrap` fails).
6. If loading fails, restores the previous plist contents (and re-bootstraps it only if it was loaded before), or removes the newly written plist if there wasn't one — then exits `1` with the launchctl error.

`launchctl` is always executed via `posix_spawnp` with an explicit argument vector — never concatenated into a shell command.

### C bridge API (used by SwiftUI)

`core/bridge/include/diskhopper/bridge/diskhopper.h` exposes opaque C handles around the same `Schedule.cpp` functions:
- `dh_schedule_manager_create(home_dir, agents_dir, launchctl_bin)` / `dh_schedule_manager_destroy` — `NULL`/empty arguments select real user defaults. Passing custom `home_dir`, `agents_dir`, and a mock `launchctl_bin` executable allows fully sandboxed testing without touching real `~/Library/LaunchAgents` or real `launchd` (all `launchctl` calls, including `print` and `kickstart`, go through the injected runner; default audit/log paths derive from `home_dir`).
- `dh_schedule_status` + `dh_schedule_status_*` getters — read-only snapshot including parsed flags/target/interval/top-N/audit path and warnings.
- `dh_schedule_install` / `dh_schedule_uninstall` → `DhScheduleResult` — `apply == 0` is a pure dry-run (zero file writes, zero `launchctl` calls); `apply != 0` enforces root refusal (`geteuid() == 0`), executable binary and existing target directory checks, label validation, and the Time Machine gate for `force` before touching launchd.
- `dh_schedule_kickstart` — explicit `launchctl kickstart -k` only (never called by install).
- `dh_bundled_cli_path` — resolves `<App>.app/Contents/Helpers/diskhopper` relative to the running executable (`Contents/MacOS/`), returning `""` when not running inside an app bundle with the helper present.

`bridge_tests` covers this bridge against a temp home, temp `LaunchAgents` dir, and a mock `launchctl` shell script (38 checks total).

### `schedule status` fields and warnings

`status` is read-only and always exits `0` when the query itself succeeded (check `loaded` and `plist_exists` in JSON).

JSON keys:
- `action` (`"status"`), `label`, `plist_path`, `plist_exists` (bool)
- `loaded` (bool: `launchctl print gui/<uid>/<label>` succeeded), `running` (bool), `pid` (number, `0` if not running)
- `last_exit_code` (number or `null`), `interval_seconds` (from plist, `0` if unknown), `run_at_load` (bool)
- `program_arguments` (string array from plist, `[]` if unreadable)
- `stdout_log`, `stderr_log` (strings from plist)
- `warnings` (string array):
  - plist exists on disk but job is not loaded in launchd
  - `--force` present in scheduled arguments (permanent SAFE deletion enabled)
  - scheduled binary no longer exists on disk
  - target directory no longer exists

### `clean` flags used by scheduled runs

Generated `ProgramArguments` look like:
```
<binary> clean --review [--safe] [--force] --top N --yes --audit <audit_file> <target>
```
Because `--yes` is baked into the plist, every gate that protects against unattended runs is enforced **before** the plist is written (explicit `--yes` on install, Time Machine gate for `--force`, and per-run Time Machine + protection re-checks).

Related `clean` flags for manual automation:
- `--json` — machine-readable output for scan/report/clean/schedule (dry-run emits a planned session); JSON payloads include `schema_version: 1` and an `action` field
- `--quiet` / `-q` — suppress human-readable output (errors/refusals still go to stderr; `--json` overrides `--quiet`)
- `--dry-run` — plan only; no changes (`--yes` not required)
- `--top N` — for `clean`, caps the number of selected items (default: 10)

### Exit codes and refusals

- `0` — `clean` succeeded with zero failed items, dry-run, or nothing cleanable (`note: "nothing_cleanable"`); `schedule ... --dry-run`; `schedule install/uninstall --yes` succeeded; `schedule status` query ran.
- `1` — execution failed (including any failed item in `clean`, i.e. `failed > 0`) or a safety gate refused to run:
  - `confirmation_required` — missing `--yes` on `clean`, `schedule install`, or `schedule uninstall`.
  - `time_machine_required` — `--force` without a Time Machine destination (`clean` or `schedule install`).
  - `binary_not_found` / `target_not_found` — `schedule install` binary missing/not executable, or target directory missing.
  - `root_not_allowed` — `schedule install/uninstall --yes` run as root.
  - `launchctl` load failure — `message` contains `launchctl bootstrap failed: ...` and rollback details.
- `2` — invalid command-line arguments (bad subcommand, unknown flag, non-integer/out-of-range `--top`/`--depth`/`--threads`, bad `--interval`, invalid `--label`, `--top 0` on schedule, `--force` without `--safe` on `schedule install`).

`clean --json` refusals emit:
```json
{"error":true,"code":"confirmation_required","message":"...","planned":3,"planned_bytes":123456}
```

`schedule install --json` without `--yes` emits a single object containing the full preview (`plist_path`, `program_arguments`, `interval_seconds`, `plist_xml`, `steps`, etc.) plus `"error":true,"code":"confirmation_required","message":"..."`.

### Manual plist (advanced / reference)

If you prefer managing launchd manually, create `~/Library/LaunchAgents/com.diskhopper.auto.plist` yourself:

```xml
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>Label</key>
  <string>com.diskhopper.auto</string>
  <key>ProgramArguments</key>
  <array>
    <string>/Users/YOUR_USER/.local/bin/diskhopper</string>
    <string>clean</string>
    <string>--review</string>
    <string>--top</string>
    <string>50</string>
    <string>--yes</string>
    <string>--audit</string>
    <string>/Users/YOUR_USER/.diskhopper/audit.log</string>
    <string>/Users/YOUR_USER</string>
  </array>
  <key>StartInterval</key>
  <integer>86400</integer>
  <key>RunAtLoad</key>
  <false/>
  <key>ProcessType</key>
  <string>Background</string>
  <key>StandardOutPath</key>
  <string>/Users/YOUR_USER/Library/Logs/diskhopper-auto.log</string>
  <key>StandardErrorPath</key>
  <string>/Users/YOUR_USER/Library/Logs/diskhopper-auto.err</string>
</dict>
</plist>
```

Load/unload manually:
```bash
plutil -lint ~/Library/LaunchAgents/com.diskhopper.auto.plist
chmod 644 ~/Library/LaunchAgents/com.diskhopper.auto.plist
launchctl bootstrap "gui/$(id -u)" ~/Library/LaunchAgents/com.diskhopper.auto.plist
launchctl bootout "gui/$(id -u)/com.diskhopper.auto"
```

Notes:
- Replace `/Users/YOUR_USER` with real absolute paths (launchd does not expand `~`), and XML-escape `&`, `<`, `>` in paths.
- Ensure log directories (`~/Library/Logs`, `~/.diskhopper`) exist and the plist is not group/world writable.
- Never include `--safe --force` in an automatic schedule unless you have a verified, always-present Time Machine backup and fully understand the impact.
