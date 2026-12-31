#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

#include "diskhopper/bridge/diskhopper.h"

namespace fs = std::filesystem;

static int checks = 0;
static int failures = 0;

void check(bool cond, const char* msg) {
    ++checks;
    if (!cond) {
        ++failures;
        std::printf("FAIL: %s\n", msg);
    }
}

void write_file(const fs::path& p, size_t bytes) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    std::string data(bytes, 'x');
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

std::vector<std::string> bucket_paths(DhScan* scan, int bucket) {
    std::vector<std::string> out;
    const size_t n = dh_scan_cleanable_count(scan, bucket);
    for (size_t i = 0; i < n; ++i) {
        const char* p = dh_scan_cleanable_path(scan, bucket, i);
        if (p != nullptr) out.emplace_back(p);
    }
    return out;
}

bool contains_path(const std::vector<std::string>& list, const fs::path& p) {
    const std::string target = p.string();
    for (const auto& item : list) {
        if (item == target) return true;
    }
    return false;
}

bool nested_in_any(const std::vector<std::string>& list) {
    for (size_t i = 0; i < list.size(); ++i) {
        for (size_t j = 0; j < list.size(); ++j) {
            if (i == j) continue;
            const std::string base = list[j] + "/";
            if (list[i].compare(0, base.size(), base) == 0) return true;
        }
    }
    return false;
}

int main() {
    const fs::path root =
        fs::temp_directory_path() / "diskhopper_bridge_tests_home";
    std::error_code ec;
    fs::remove_all(root, ec);

    const fs::path brew = root / "Library/Caches/Homebrew";
    const fs::path ssh = root / ".ssh";
    const fs::path npm = root / ".npm";
    const fs::path projModules = root / "myproj/node_modules/pkg";

    write_file(brew / "pkg.tar.gz", 4096);
    write_file(ssh / "id_ed25519", 1024);
    write_file(npm / "_cacache/entry", 8192);
    write_file(root / "myproj/package.json", 64);
    write_file(projModules / "index.js", 4096);

    DhEngine* engine = dh_engine_create(root.c_str());
    check(engine != nullptr, "bridge: engine created");

    // Cancelled token aborts scan cooperatively without hanging.
    DhCancelToken* token = dh_cancel_token_create();
    check(token != nullptr, "bridge: cancel token created");
    dh_cancel_token_cancel(token);
    DhScan* cancelled = dh_scan_with_cancel(engine, root.c_str(), 2, token);
    check(cancelled != nullptr && dh_scan_was_cancelled(cancelled) != 0,
          "bridge: pre-cancelled scan flagged cancelled");
    if (cancelled) dh_scan_destroy(cancelled);
    dh_cancel_token_destroy(token);

    DhScan* scan = dh_scan(engine, root.c_str(), 2);
    check(scan != nullptr, "bridge: scan handle returned");
    check(scan != nullptr && dh_scan_error(scan)[0] == '\0',
          "bridge: scan succeeded without error");

    const fs::path canonRoot = fs::weakly_canonical(root);
    if (scan != nullptr) {
        const char* r1 = dh_scan_root(scan);
        std::string first(r1);
        const char* r2 = dh_scan_root(scan);
        check(first == canonRoot.string() && std::string(r2) == canonRoot.string(),
              "bridge: dh_scan_root returns stable non-dangling string");

        const std::vector<std::string> safe = bucket_paths(scan, DhBucketSafe);
        const std::vector<std::string> review =
            bucket_paths(scan, DhBucketReview);
        check(contains_path(safe, canonRoot / "Library/Caches/Homebrew"),
              "bridge: SAFE cleanable includes Homebrew cache");
        check(contains_path(review, canonRoot / ".npm"),
              "bridge: REVIEW cleanable includes npm cache");
        check(!contains_path(review, canonRoot / ".ssh") &&
                  !contains_path(safe, canonRoot / ".ssh"),
              "bridge: protected .ssh never in cleanable lists");
        check(!nested_in_any(safe) && !nested_in_any(review),
              "bridge: no nested overlapping items within cleanable lists");
        check(dh_scan_cleanable_path(scan, DhBucketProtected, 0) == nullptr &&
                  dh_scan_cleanable_path(scan, DhBucketSafe, 9999) == nullptr,
              "bridge: out-of-range cleanable lookups return null");

        // dh_clean_items allowlist: protected and unknown paths are ignored.
        const std::string bad0 = ssh.string();
        const std::string bad1 = root.string();
        const std::string bad2 = projModules.string();
        const char* bad_paths[] = {bad0.c_str(), bad1.c_str(), bad2.c_str()};
        DhCleanResult* refused =
            dh_clean_items(scan, bad_paths, 3, 1, nullptr);
        check(refused != nullptr && dh_clean_planned(refused) == 0,
              "bridge: dh_clean_items ignores protected/unlisted paths");
        if (refused) dh_clean_destroy(refused);
        check(fs::exists(ssh / "id_ed25519") &&
                  fs::exists(projModules / "index.js"),
              "bridge: protected paths untouched by clean_items");

        // SAFE permanent path still passes through the Time Machine gate.
        const std::string brewStr = brew.string();
        const char* safe_paths[] = {brewStr.c_str()};
        DhCleanResult* cleaned =
            dh_clean_items(scan, safe_paths, 1, 1, nullptr);
        check(cleaned != nullptr, "bridge: dh_clean_items returns result");
        if (cleaned != nullptr) {
            if (dh_time_machine_available() == 0) {
                check(dh_clean_succeeded(cleaned) == 0 &&
                          dh_clean_failed(cleaned) == 1 &&
                          fs::exists(brew / "pkg.tar.gz"),
                      "bridge: permanent SAFE blocked without Time Machine");
            } else {
                check(dh_clean_succeeded(cleaned) == 1 &&
                          !fs::exists(brew),
                      "bridge: permanent SAFE succeeded with Time Machine");
            }
            dh_clean_destroy(cleaned);
        }
        check(fs::exists(ssh / "id_ed25519"),
              "bridge: .ssh still untouched after SAFE clean");

        dh_scan_destroy(scan);
    }

    dh_engine_destroy(engine);
    fs::remove_all(root, ec);

    // ---- Schedule bridge (sandboxed paths + mock launchctl only) ----
    const fs::path sched_root =
        fs::temp_directory_path() /
        ("diskhopper_bridge_schedule_tests_" + std::to_string(::getpid()));
    fs::remove_all(sched_root, ec);
    fs::create_directories(sched_root, ec);

    const fs::path fake_home = sched_root / "home";
    const fs::path agents_dir = sched_root / "LaunchAgents";
    const fs::path target_dir = fake_home / "Library/Caches";
    fs::create_directories(target_dir, ec);

    fs::path fake_bin = sched_root / "bin/diskhopper";
    write_file(fake_bin, 64);
    fs::permissions(fake_bin,
                    fs::perms::owner_all | fs::perms::group_exec |
                        fs::perms::others_exec,
                    fs::perm_options::replace, ec);

    fs::path nonexec_bin = sched_root / "bin/not-executable";
    write_file(nonexec_bin, 64);

    // Mock launchctl script: state kept in files under sched_root only.
    fs::path mock_lc = sched_root / "mock-launchctl";
    {
        std::ofstream sh(mock_lc, std::ios::binary | std::ios::trunc);
        sh << "#!/bin/sh\n"
           << "DIR=\"" << sched_root.string() << "\"\n"
           << "LOG=\"$DIR/launchctl_calls.log\"\n"
           << "echo \"$@\" >> \"$LOG\"\n"
           << "sub=\"$1\"; shift\n"
           << "case \"$sub\" in\n"
           << "  print)\n"
           << "    if [ -f \"$DIR/loaded\" ]; then\n"
           << "      echo \"state = not running\"\n"
           << "      echo \"last exit code = 0\"\n"
           << "      exit 0\n"
           << "    fi\n"
           << "    exit 113 ;;\n"
           << "  bootout|unload)\n"
           << "    rm -f \"$DIR/loaded\"; exit 0 ;;\n"
           << "  enable|kickstart)\n"
           << "    exit 0 ;;\n"
           << "  bootstrap|load)\n"
           << "    if [ -f \"$DIR/fail_bootstrap\" ]; then\n"
           << "      echo \"Bootstrap failed: 5: Input/output error\" >&2\n"
           << "      exit 5\n"
           << "    fi\n"
           << "    touch \"$DIR/loaded\"; exit 0 ;;\n"
           << "  *) exit 64 ;;\n"
           << "esac\n";
    }
    fs::permissions(mock_lc, fs::perms::owner_all | fs::perms::group_exec |
                                 fs::perms::others_exec,
                    fs::perm_options::replace, ec);

    auto slurp = [](const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    };

    // Null-handle safety
    DhScheduleStatus* null_st = dh_schedule_status(nullptr, "com.diskhopper.auto");
    check(null_st != nullptr && dh_schedule_status_loaded(null_st) == 0,
          "bridge schedule: null manager status is safe");
    dh_schedule_status_destroy(null_st);
    DhScheduleResult* null_res =
        dh_schedule_uninstall(nullptr, "com.diskhopper.auto", 1);
    check(null_res != nullptr && dh_schedule_result_ok(null_res) == 0,
          "bridge schedule: null manager uninstall returns error result");
    dh_schedule_result_destroy(null_res);
    dh_schedule_result_destroy(nullptr);
    dh_schedule_status_destroy(nullptr);

    DhScheduleManager* mgr = dh_schedule_manager_create(
        fake_home.c_str(), agents_dir.c_str(), mock_lc.c_str());
    check(mgr != nullptr, "bridge schedule: manager created");

    const std::string label = "com.diskhopper.btest";
    const fs::path expected_plist = agents_dir / (label + ".plist");
    const std::string bin_str = fake_bin.string();
    const std::string target_str = target_dir.string();

    // Initial status on empty sandbox
    DhScheduleStatus* s0 = dh_schedule_status(mgr, label.c_str());
    check(s0 != nullptr && dh_schedule_status_plist_exists(s0) == 0 &&
              dh_schedule_status_loaded(s0) == 0 &&
              dh_schedule_status_warnings_count(s0) == 0,
          "bridge schedule: initial status is not installed");
    dh_schedule_status_destroy(s0);

    // Dry-run install: valid plan XML, zero files written, zero launchctl calls
    auto launchctl_log_size = [&]() {
        std::error_code sz_ec;
        if (!fs::exists(sched_root / "launchctl_calls.log", sz_ec)) return size_t{0};
        return static_cast<size_t>(fs::file_size(sched_root / "launchctl_calls.log"));
    };
    const size_t log_before_dry = launchctl_log_size();
    DhScheduleResult* dry = dh_schedule_install(
        mgr, label.c_str(), bin_str.c_str(), target_str.c_str(), 3600, 25, 1, 1, 0, 0,
        nullptr, 0);
    check(dry != nullptr && dh_schedule_result_ok(dry) == 1 &&
              std::string(dh_schedule_result_plist_xml(dry)).find(label) !=
                  std::string::npos,
          "bridge schedule: install dry-run returns rendered plist");
    check(!fs::exists(expected_plist) && launchctl_log_size() == log_before_dry,
          "bridge schedule: dry-run performs zero writes and zero launchctl calls");
    dh_schedule_result_destroy(dry);

    // Validation gates on install
    DhScheduleResult* bad_label = dh_schedule_install(
        mgr, "../evil", bin_str.c_str(), target_str.c_str(), 3600, 10, 1, 0, 0, 0,
        nullptr, 1);
    check(bad_label && dh_schedule_result_ok(bad_label) == 0 &&
              !fs::exists(sched_root / "evil.plist"),
          "bridge schedule: traversal label rejected");
    dh_schedule_result_destroy(bad_label);

    DhScheduleResult* bad_force = dh_schedule_install(
        mgr, label.c_str(), bin_str.c_str(), target_str.c_str(), 3600, 10, 1, 0, 1, 0,
        nullptr, 1);
    check(bad_force && dh_schedule_result_ok(bad_force) == 0,
          "bridge schedule: --force without --safe rejected");
    dh_schedule_result_destroy(bad_force);

    DhScheduleResult* bad_interval = dh_schedule_install(
        mgr, label.c_str(), bin_str.c_str(), target_str.c_str(), 60, 10, 1, 0, 0, 0,
        nullptr, 1);
    check(bad_interval && dh_schedule_result_ok(bad_interval) == 0,
          "bridge schedule: interval below 300s rejected");
    dh_schedule_result_destroy(bad_interval);

    DhScheduleResult* bad_bin = dh_schedule_install(
        mgr, label.c_str(), nonexec_bin.c_str(), target_str.c_str(), 3600, 10, 1, 0, 0,
        0, nullptr, 0);
    check(bad_bin && dh_schedule_result_ok(bad_bin) == 0,
          "bridge schedule: non-executable binary rejected");
    dh_schedule_result_destroy(bad_bin);

    DhScheduleResult* bad_target = dh_schedule_install(
        mgr, label.c_str(), bin_str.c_str(),
        (sched_root / "no-such-dir").c_str(), 3600, 10, 1, 0, 0, 0, nullptr, 0);
    check(bad_target && dh_schedule_result_ok(bad_target) == 0,
          "bridge schedule: nonexistent target folder rejected");
    dh_schedule_result_destroy(bad_target);

    // Apply install with fake launchd
    DhScheduleResult* inst = dh_schedule_install(
        mgr, label.c_str(), bin_str.c_str(), target_str.c_str(), 3600, 25, 1, 1, 0, 0,
        nullptr, 1);
    check(inst != nullptr && dh_schedule_result_ok(inst) == 1 &&
              fs::exists(expected_plist) && fs::exists(sched_root / "loaded"),
          "bridge schedule: apply writes plist and loads via mock launchctl");
    dh_schedule_result_destroy(inst);

    const std::string calls_after_install =
        slurp(sched_root / "launchctl_calls.log");
    check(calls_after_install.find("bootstrap") != std::string::npos &&
              calls_after_install.find("enable") != std::string::npos &&
              calls_after_install.find("kickstart") == std::string::npos,
          "bridge schedule: install bootstraps and enables but never kickstarts");
    check(dh_schedule_kickstart(mgr, label.c_str()) == 1 &&
              slurp(sched_root / "launchctl_calls.log").find("kickstart -k gui/") !=
                  std::string::npos,
          "bridge schedule: explicit kickstart bridge runs only when requested");

    const std::string canon_bin =
        fs::weakly_canonical(fake_bin, ec).string();
    const std::string canon_target =
        fs::weakly_canonical(target_dir, ec).string();
    DhScheduleStatus* s1 = dh_schedule_status(mgr, label.c_str());
    check(s1 != nullptr && dh_schedule_status_plist_exists(s1) == 1 &&
              dh_schedule_status_loaded(s1) == 1 &&
              dh_schedule_status_interval_seconds(s1) == 3600 &&
              dh_schedule_status_top_n(s1) == 25 &&
              dh_schedule_status_clean_review(s1) == 1 &&
              dh_schedule_status_clean_safe(s1) == 1 &&
              dh_schedule_status_force(s1) == 0 &&
              std::string(dh_schedule_status_program(s1)) == canon_bin &&
              std::string(dh_schedule_status_target(s1)) == canon_target &&
              std::string(dh_schedule_status_audit_path(s1)) ==
                  (fake_home / ".diskhopper/audit.log").string(),
          "bridge schedule: status parses installed plist fields accurately");
    dh_schedule_status_destroy(s1);

    // --force warnings surfaced in status when a forced plist is on disk
    DhScheduleResult* force_plan = dh_schedule_install(
        mgr, label.c_str(), bin_str.c_str(), target_str.c_str(), 3600, 10, 1, 1, 1, 0,
        nullptr, 0);
    check(force_plan != nullptr && dh_schedule_result_ok(force_plan) == 1,
          "bridge schedule: forced dry-run plan allowed for preview");
    if (force_plan) {
        write_file(expected_plist, 0);
        std::ofstream out(expected_plist, std::ios::binary | std::ios::trunc);
        out << dh_schedule_result_plist_xml(force_plan);
    }
    dh_schedule_result_destroy(force_plan);
    DhScheduleStatus* sf = dh_schedule_status(mgr, label.c_str());
    bool has_force_warning = false;
    if (sf) {
        for (size_t i = 0; i < dh_schedule_status_warnings_count(sf); ++i) {
            if (std::string(dh_schedule_status_warning(sf, i)).find("--force") !=
                std::string::npos) {
                has_force_warning = true;
            }
        }
    }
    check(sf != nullptr && dh_schedule_status_force(sf) == 1 && has_force_warning,
          "bridge schedule: status warns about --force in scheduled args");
    dh_schedule_status_destroy(sf);

    // Restore non-force plist via apply, and check Time Machine gate on apply
    inst = dh_schedule_install(mgr, label.c_str(), bin_str.c_str(),
                               target_str.c_str(), 3600, 25, 1, 1, 0, 0, nullptr, 1);
    dh_schedule_result_destroy(inst);
    DhScheduleResult* tm_apply = dh_schedule_install(
        mgr, label.c_str(), bin_str.c_str(), target_str.c_str(), 3600, 10, 1, 1, 1, 0,
        nullptr, 1);
    if (dh_time_machine_available() == 0) {
        check(tm_apply && dh_schedule_result_ok(tm_apply) == 0 &&
                  std::string(dh_schedule_result_error(tm_apply))
                          .find("Time Machine") != std::string::npos,
              "bridge schedule: --force apply blocked without Time Machine");
    } else {
        check(tm_apply && dh_schedule_result_ok(tm_apply) == 1,
              "bridge schedule: --force apply allowed with Time Machine");
    }
    dh_schedule_result_destroy(tm_apply);

    // Bootstrap failure rolls back cleanly (fresh label has no previous plist)
    const std::string fail_label = "com.diskhopper.failtest";
    const fs::path fail_plist = agents_dir / (fail_label + ".plist");
    write_file(sched_root / "fail_bootstrap", 1);
    DhScheduleResult* failed_inst = dh_schedule_install(
        mgr, fail_label.c_str(), bin_str.c_str(), target_str.c_str(), 3600, 10, 1, 0,
        0, 0, nullptr, 1);
    check(failed_inst && dh_schedule_result_ok(failed_inst) == 0 &&
              std::string(dh_schedule_result_error(failed_inst))
                      .find("launchctl bootstrap failed") != std::string::npos &&
              !fs::exists(fail_plist),
          "bridge schedule: bootstrap failure rolls back and returns error");
    dh_schedule_result_destroy(failed_inst);
    fs::remove(sched_root / "fail_bootstrap", ec);

    // Uninstall dry-run touches nothing; uninstall apply removes and unloads
    inst = dh_schedule_install(mgr, label.c_str(), bin_str.c_str(),
                               target_str.c_str(), 3600, 25, 1, 0, 0, 0, nullptr, 1);
    dh_schedule_result_destroy(inst);
    const size_t log_size_before = slurp(sched_root / "launchctl_calls.log").size();
    DhScheduleResult* un_dry =
        dh_schedule_uninstall(mgr, label.c_str(), 0);
    check(un_dry && dh_schedule_result_ok(un_dry) == 1 &&
              fs::exists(expected_plist) &&
              slurp(sched_root / "launchctl_calls.log").size() == log_size_before,
          "bridge schedule: uninstall dry-run leaves files and launchd untouched");
    dh_schedule_result_destroy(un_dry);

    DhScheduleResult* un_apply = dh_schedule_uninstall(mgr, label.c_str(), 1);
    check(un_apply && dh_schedule_result_ok(un_apply) == 1 &&
              dh_schedule_result_plist_removed(un_apply) == 1 &&
              !fs::exists(expected_plist) && !fs::exists(sched_root / "loaded"),
          "bridge schedule: uninstall apply removes plist and unloads job");
    dh_schedule_result_destroy(un_apply);

    dh_schedule_manager_destroy(mgr);
    fs::remove_all(sched_root, ec);
    check(!fs::exists(sched_root), "bridge schedule: sandbox cleaned up");

    std::printf("bridge_tests: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
