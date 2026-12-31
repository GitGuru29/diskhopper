#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque handles: Swift treats each as UnsafeMutableRawPointer. */
typedef void DhEngine;
typedef void DhScan;
typedef void DhCleanResult;
typedef void DhCancelToken;

/* Bucket selectors (imported into Swift as Int32 constants). */
#define DhBucketSafe 0
#define DhBucketReview 1
#define DhBucketProtected 2

/* Engine holds the home directory used by the classifier. */
DhEngine* dh_engine_create(const char* home_dir);
void dh_engine_destroy(DhEngine* engine);

/* Cooperative cancellation token for long scans. Safe to call cancel() from
   any thread; pass the same token to dh_scan_with_cancel() and destroy it after
   the scan has returned. */
DhCancelToken* dh_cancel_token_create(void);
void dh_cancel_token_cancel(DhCancelToken* token);
void dh_cancel_token_destroy(DhCancelToken* token);

/* Scan + classify a path. Returns a handle; NULL if the engine was NULL.
   On failure dh_scan_error() returns the reason. Call dh_scan_destroy(). */
DhScan* dh_scan(DhEngine* engine, const char* path, int threads);
DhScan* dh_scan_with_cancel(DhEngine* engine, const char* path, int threads,
                            DhCancelToken* token);
int dh_scan_was_cancelled(const DhScan* scan);
const char* dh_scan_error(const DhScan* scan);
void dh_scan_destroy(DhScan* scan);

const char* dh_scan_root(const DhScan* scan);
uint64_t dh_scan_apparent(const DhScan* scan);
uint64_t dh_scan_allocated(const DhScan* scan);
uint64_t dh_scan_files(const DhScan* scan);
uint64_t dh_scan_dirs(const DhScan* scan);
uint64_t dh_scan_symlinks(const DhScan* scan);
uint64_t dh_scan_errors(const DhScan* scan);

uint64_t dh_scan_bucket_bytes(const DhScan* scan, int bucket);

/* Cleanable entries discovered for a bucket (Safe or Review). */
size_t dh_scan_cleanable_count(const DhScan* scan, int bucket);
const char* dh_scan_cleanable_path(const DhScan* scan, int bucket,
                                   size_t index);
const char* dh_scan_cleanable_rule_id(const DhScan* scan, int bucket,
                                      size_t index);
const char* dh_scan_cleanable_rule_name(const DhScan* scan, int bucket,
                                        size_t index);
uint64_t dh_scan_cleanable_size(const DhScan* scan, int bucket,
                                size_t index);

/* Largest immediate subdirectories of the scanned root (for the breakdown UI). */
size_t dh_scan_largest_count(const DhScan* scan);
const char* dh_scan_largest_name(const DhScan* scan, size_t index);
const char* dh_scan_largest_path(const DhScan* scan, size_t index);
const char* dh_scan_largest_label(const DhScan* scan, size_t index);
uint64_t dh_scan_largest_bytes(const DhScan* scan, size_t index);
int dh_scan_largest_level(const DhScan* scan, size_t index);

/* Execute cleanup on a scanned snapshot.
   include_safe / include_review select buckets.
   permanent_safe: SAFE items are permanently deleted (requires the Time
   Machine gate) instead of being moved to Trash.
   audit_path: append an audit log to this file ("" disables).
   Call dh_clean_destroy() on the result. */
DhCleanResult* dh_clean(DhScan* scan, int include_safe, int include_review,
                        int permanent_safe, const char* audit_path);

/* Execute cleanup on an explicit subset of paths from this scan.
   Every path must appear in this scan's SAFE or REVIEW cleanable list; unknown
   paths are ignored. Nested duplicates are deduplicated. REVIEW items always
   go to Trash; permanent_safe only affects SAFE items and still requires the
   Time Machine gate. */
DhCleanResult* dh_clean_items(DhScan* scan, const char* const* paths,
                              size_t count, int permanent_safe,
                              const char* audit_path);

size_t dh_clean_planned(const DhCleanResult* result);
size_t dh_clean_succeeded(const DhCleanResult* result);
size_t dh_clean_failed(const DhCleanResult* result);
uint64_t dh_clean_bytes_freed(const DhCleanResult* result);
uint64_t dh_clean_bytes_failed(const DhCleanResult* result);
const char* dh_clean_first_error(const DhCleanResult* result);
void dh_clean_destroy(DhCleanResult* result);

int dh_time_machine_available(void);

/* Scheduled cleanup management (macOS launchd wrapper).
   All functions are safe on NULL handles. Status/install/uninstall return a
   non-NULL result object unless out of memory; check dh_schedule_result_ok(). */
typedef void DhScheduleManager;
typedef void DhScheduleStatus;
typedef void DhScheduleResult;

/* Creates a schedule manager for launchd operations.
   - home_dir: base home directory (NULL/"" uses $HOME). Audit and log paths
     default under this directory.
   - agents_dir: LaunchAgents directory (NULL/"" uses <home>/Library/LaunchAgents).
     Pass a temporary directory in tests.
   - launchctl_bin: launchctl executable to run (NULL/"" uses "launchctl" on PATH).
     Pass a mock executable path in tests so real launchd is never touched.
   Call dh_schedule_manager_destroy() when done. */
DhScheduleManager* dh_schedule_manager_create(const char* home_dir,
                                              const char* agents_dir,
                                              const char* launchctl_bin);
void dh_schedule_manager_destroy(DhScheduleManager* manager);

/* Read-only query of plist on disk + live launchctl state. Runs launchctl print
   via posix_spawnp (never a shell); safe to call on a background thread. */
DhScheduleStatus* dh_schedule_status(DhScheduleManager* manager,
                                     const char* label);
void dh_schedule_status_destroy(DhScheduleStatus* status);
const char* dh_schedule_status_label(const DhScheduleStatus* status);
const char* dh_schedule_status_plist_path(const DhScheduleStatus* status);
int dh_schedule_status_plist_exists(const DhScheduleStatus* status);
int dh_schedule_status_loaded(const DhScheduleStatus* status);
int dh_schedule_status_running(const DhScheduleStatus* status);
long long dh_schedule_status_pid(const DhScheduleStatus* status);
int dh_schedule_status_has_last_exit_code(const DhScheduleStatus* status);
int dh_schedule_status_last_exit_code(const DhScheduleStatus* status);
int dh_schedule_status_plist_valid(const DhScheduleStatus* status);
uint64_t dh_schedule_status_interval_seconds(const DhScheduleStatus* status);
int dh_schedule_status_run_at_load(const DhScheduleStatus* status);
const char* dh_schedule_status_program(const DhScheduleStatus* status);
int dh_schedule_status_top_n(const DhScheduleStatus* status);
int dh_schedule_status_clean_review(const DhScheduleStatus* status);
int dh_schedule_status_clean_safe(const DhScheduleStatus* status);
int dh_schedule_status_force(const DhScheduleStatus* status);
const char* dh_schedule_status_target(const DhScheduleStatus* status);
const char* dh_schedule_status_audit_path(const DhScheduleStatus* status);
size_t dh_schedule_status_warnings_count(const DhScheduleStatus* status);
const char* dh_schedule_status_warning(const DhScheduleStatus* status,
                                       size_t index);

/* Installs/updates a launchd schedule.
   - apply == 0: pure dry-run plan; performs zero file writes and zero launchctl
     invocations. Still validates spec, binary executability, and target dir.
   - apply != 0: writes the plist atomically (0644), unloads previous instance if
     loaded, enables and bootstraps the job. NEVER kickstarts a clean run.
   Safety gates (always enforced here regardless of caller):
   - label must pass valid_schedule_label() (no path traversal)
   - binary must exist and be executable; target must be an existing directory
   - force requires clean_safe and a Time Machine destination when apply != 0
   - refuses apply != 0 when running as root (LaunchAgents are per-user)
   - REVIEW always goes to Trash; SAFE also goes to Trash unless force != 0.
   Call dh_schedule_result_destroy() on the returned result. */
DhScheduleResult* dh_schedule_install(DhScheduleManager* manager,
                                      const char* label,
                                      const char* binary_path,
                                      const char* target,
                                      uint32_t interval_seconds,
                                      int top_n,
                                      int clean_review,
                                      int clean_safe,
                                      int force,
                                      int run_at_load,
                                      const char* audit_path,
                                      int apply);

/* Unloads the job (if loaded) and removes its plist when apply != 0.
   Log and audit files are left in place. Never fails on missing job. */
DhScheduleResult* dh_schedule_uninstall(DhScheduleManager* manager,
                                        const char* label,
                                        int apply);

/* Explicitly starts an immediate run of an already-loaded job via
   launchctl kickstart -k gui/<uid>/<label>. Never called by install itself.
   Returns 1 on success (exit 0), 0 on failure or invalid arguments. */
int dh_schedule_kickstart(DhScheduleManager* manager, const char* label);

void dh_schedule_result_destroy(DhScheduleResult* result);
int dh_schedule_result_ok(const DhScheduleResult* result);
int dh_schedule_result_changed(const DhScheduleResult* result);
int dh_schedule_result_plist_written(const DhScheduleResult* result);
int dh_schedule_result_plist_removed(const DhScheduleResult* result);
const char* dh_schedule_result_error(const DhScheduleResult* result);
const char* dh_schedule_result_plist_path(const DhScheduleResult* result);
const char* dh_schedule_result_plist_xml(const DhScheduleResult* result);
size_t dh_schedule_result_steps_count(const DhScheduleResult* result);
const char* dh_schedule_result_step(const DhScheduleResult* result,
                                    size_t index);

/* Returns the CLI binary bundled inside Diskhopper.app (Contents/Helpers/
   diskhopper next to ../MacOS/), or "" if not running from a bundle that
   contains it. */
const char* dh_bundled_cli_path(void);

#ifdef __cplusplus
}
#endif