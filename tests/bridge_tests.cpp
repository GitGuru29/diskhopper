#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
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

    std::printf("bridge_tests: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
