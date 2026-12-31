#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "diskhopper/classifier/Classifier.hpp"
#include "diskhopper/cleaner/Cleaner.hpp"
#include "diskhopper/platform/Schedule.hpp"
#include "diskhopper/rules/CleanupRule.hpp"
#include "diskhopper/scanner/Scanner.hpp"

namespace dh = diskhopper;
namespace fs = std::filesystem;

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& message) {
    ++checks;
    if (!condition) {
        ++failures;
        std::printf("FAIL: %s\n", message.c_str());
    }
}

void write_bytes(const fs::path& path, uint64_t bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    char buffer[4096];
    std::memset(buffer, 0, sizeof(buffer));
    while (bytes > 0) {
        const size_t n = bytes > sizeof(buffer) ? sizeof(buffer) : static_cast<size_t>(bytes);
        out.write(buffer, static_cast<std::streamsize>(n));
        bytes -= n;
    }
}

fs::path build_fixture() {
    fs::path root = fs::temp_directory_path() / "diskhopper_tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "Library/Caches/com.google.Chrome", ec);
    fs::create_directories(root / "Library/Caches/pip", ec);
    fs::create_directories(root / "Library/Developer/Xcode/DerivedData", ec);
    fs::create_directories(root / "Documents/notes", ec);
    fs::create_directories(root / "Downloads/AeroDrop/src", ec);
    fs::create_directories(root / "Downloads/AeroDrop/.git", ec);
    fs::create_directories(root / "project/.git", ec);
    fs::create_directories(root / "project/src", ec);
    fs::create_directories(root / "node_modules/package", ec);
    fs::create_directories(root / "plain", ec);
    fs::create_directories(root / ".codex/.tmp", ec);
    fs::create_directories(root / ".docker", ec);

    write_bytes(root / "big.dat", 5u * 1024 * 1024);
    fs::create_hard_link(root / "big.dat", root / "hardlink.dat", ec);
    std::ofstream(root / "Library/Caches/com.google.Chrome/entry", std::ios::binary) << "x";
    std::ofstream(root / "Library/Caches/pip/wheel.whl", std::ios::binary) << "x";
    std::ofstream(root / "Library/Developer/Xcode/DerivedData/entry", std::ios::binary) << "x";
    std::ofstream(root / "Documents/notes/note.txt", std::ios::binary) << "note";
    std::ofstream(root / "Downloads/AeroDrop/src/main.c", std::ios::binary) << "main";
    std::ofstream(root / "project/src/main.c", std::ios::binary) << "main";
    std::ofstream(root / "node_modules/package/index.js", std::ios::binary) << "index";
    std::ofstream(root / ".codex/.tmp/bundle.tmp", std::ios::binary) << "tmp";
    std::ofstream(root / ".docker/config.json", std::ios::binary) << "{}";
    std::ofstream(root / "plain/data.bin", std::ios::binary) << "data";
    fs::create_directory_symlink(root, root / "loop", ec);
    return root;
}

void test_scan() {
    fs::path root = build_fixture();
    dh::Scanner scanner;
    dh::ScanResult result = scanner.scan(root);

    check(result.stats.file_count == 12, "scan: expected 12 files");
    check(result.stats.dir_count == 23, "scan: expected 23 directories");
    check(result.stats.symlink_count == 1, "scan: symlink counted, not followed");
    check(result.stats.hardlink_deduped == 1, "scan: hard link deduplicated");
    check(result.allocated >= 5u * 1024 * 1024, "scan: allocated counts big file");
    check(result.allocated < 6u * 1024 * 1024, "scan: hard link not double counted");
    check(result.stats.errors == 0, "scan: no errors");
    std::error_code canonical_ec;
    fs::path expected_root = fs::weakly_canonical(root, canonical_ec);
    check(result.tree->path == expected_root, "scan: root canonicalized");

    dh::Scanner::Options one;
    one.threads = 1;
    dh::ScanResult single = scanner.scan(root, one);
    dh::Scanner::Options many;
    many.threads = 8;
    dh::ScanResult parallel = scanner.scan(root, many);
    check(single.stats.file_count == parallel.stats.file_count,
          "scan: parallel file count matches single-threaded");
    check(single.stats.dir_count == parallel.stats.dir_count,
          "scan: parallel dir count matches single-threaded");
    check(single.allocated == parallel.allocated,
          "scan: parallel allocated matches single-threaded");
    check(single.apparent == parallel.apparent,
          "scan: parallel apparent matches single-threaded");
    check(single.stats.hardlink_deduped == parallel.stats.hardlink_deduped,
          "scan: parallel hardlink dedupe matches single-threaded");
}

const dh::DirNode* find_dir(const dh::DirNode& node, const std::string& name) {
    for (const auto& child : node.children) {
        if (child->name == name) return child.get();
    }
    return nullptr;
}

void test_classification() {
    fs::path root = build_fixture();
    dh::Scanner scanner;
    dh::ScanResult result = scanner.scan(root);

    dh::Classifier classifier(root, dh::default_cleanup_rules(), dh::default_protection_rules());
    classifier.apply(*result.tree);
    dh::Report report = classifier.summarize(*result.tree, 10);

    const dh::DirNode* chrome = find_dir(*find_dir(*find_dir(*result.tree, "Library"), "Caches"), "com.google.Chrome");
    check(chrome != nullptr && chrome->level == dh::SafetyLevel::Safe, "class: Chrome cache SAFE");

    const dh::DirNode* pip = find_dir(*find_dir(*find_dir(*result.tree, "Library"), "Caches"), "pip");
    check(pip != nullptr && pip->level == dh::SafetyLevel::Safe, "class: pip cache SAFE");

    const dh::DirNode* codex_tmp = find_dir(*find_dir(*result.tree, ".codex"), ".tmp");
    check(codex_tmp != nullptr && codex_tmp->level == dh::SafetyLevel::Review,
          "class: Codex temp REVIEW");

    const dh::DirNode* docker = find_dir(*result.tree, ".docker");
    check(docker != nullptr && docker->level == dh::SafetyLevel::Protected &&
              docker->rule_id == "prot-docker",
          "class: Docker config protected");

    const dh::DirNode* derived = find_dir(*find_dir(*find_dir(*find_dir(*result.tree, "Library"), "Developer"), "Xcode"), "DerivedData");
    check(derived != nullptr && derived->level == dh::SafetyLevel::Review, "class: DerivedData REVIEW");

    const dh::DirNode* documents = find_dir(*result.tree, "Documents");
    check(documents != nullptr && documents->level == dh::SafetyLevel::Protected, "class: Documents PROTECTED");

    const dh::DirNode* project = find_dir(*result.tree, "project");
    check(project != nullptr && project->level == dh::SafetyLevel::Protected, "class: project PROTECTED");
    check(project != nullptr && project->rule_id == "project.root", "class: project detected by marker");
    const dh::DirNode* project_src = project ? find_dir(*project, "src") : nullptr;
    check(project_src != nullptr && project_src->level == dh::SafetyLevel::Protected,
          "class: inside project protected");

    const dh::DirNode* aerodrop = find_dir(*find_dir(*result.tree, "Downloads"), "AeroDrop");
    check(aerodrop != nullptr && aerodrop->level == dh::SafetyLevel::Protected,
          "class: AeroDrop protected (Downloads + project)");

    const dh::DirNode* node_modules = find_dir(*result.tree, "node_modules");
    check(node_modules != nullptr && node_modules->level == dh::SafetyLevel::Review,
          "class: node_modules REVIEW");

    const dh::DirNode* plain = find_dir(*result.tree, "plain");
    check(plain != nullptr && plain->level == dh::SafetyLevel::Protected,
          "class: unclassified protected by default");
    check(plain != nullptr && plain->direct_match, "class: unclassified direct match");

    check(report.safe.find("chrome-cache") != report.safe.end(), "report: chrome-cache present");
    check(report.safe["chrome-cache"].bytes > 0, "report: chrome-cache bytes > 0");
    check(report.review.find("node_modules") != report.review.end(), "report: node_modules present");
    check(report.review.find("codex-tmp") != report.review.end(), "report: codex-tmp present");
    check(report.protected_roots.find("prot-documents") != report.protected_roots.end(),
          "report: Documents in protected roots");
    check(report.protected_roots.find("prot-docker") != report.protected_roots.end(),
          "report: Docker in protected roots");
    check(report.safe_bytes + report.review_bytes == report.safe["chrome-cache"].bytes +
              report.safe["pip-cache"].bytes +
              report.review["node_modules"].bytes + report.review["all-caches"].bytes +
              report.review["xcode-data"].bytes + report.review["xcode-derived"].bytes +
              report.review["codex-tmp"].bytes,
          "report: cleanable total is sum of rule totals");

    const fs::path canonical_root = result.root;
    std::error_code ec;
    fs::create_directory_symlink(canonical_root / "Documents",
                                 canonical_root / "Library/Caches/symlink_to_docs", ec);
    dh::DirNode symlink_cache;
    symlink_cache.path = canonical_root / "Library/Caches/symlink_to_docs";
    symlink_cache.name = "symlink_to_docs";
    dh::Classification described = classifier.describe(symlink_cache);
    check(described.level == dh::SafetyLevel::Protected &&
              described.rule_id == "prot-documents",
          "class: describe keeps symlinked Documents PROTECTED");
    check(classifier.is_protected(symlink_cache.path),
          "class: is_protected agrees with describe for symlinked Documents");

    dh::DirNode cache_node;
    cache_node.path = canonical_root / "Library/Caches/some-cache";
    cache_node.name = "some-cache";
    check(classifier.describe(cache_node).level == dh::SafetyLevel::Review,
          "class: describe classifies cache subtree as REVIEW");

    dh::DirNode unclassified;
    unclassified.path = canonical_root / "unclassified_dir";
    unclassified.name = "unclassified_dir";
    check(classifier.describe(unclassified).name == "Other" &&
              classifier.describe(unclassified).level == dh::SafetyLevel::Protected,
          "class: describe preserves Other tag for unclassified user data");
}

void test_cleaner() {
    fs::path root = build_fixture();
    dh::Scanner scanner;
    dh::ScanResult result = scanner.scan(root);
    dh::Classifier classifier(root, dh::default_cleanup_rules(),
                              dh::default_protection_rules());
    classifier.apply(*result.tree);

    check(classifier.is_protected(root / "Documents"), "cleaner: Documents protected");
    check(classifier.is_protected(root / "Downloads/AeroDrop"),
          "cleaner: project inside Downloads protected");

    fs::path trash_dir = root / "TRASH";
    fs::create_directories(trash_dir);
    dh::Cleaner::Options options;
    options.allow_permanent = true;
    options.permanent_gate = [] { return true; };
    options.protection_check = [&](const fs::path& path) {
        return path != (root / "cleanable");
    };
    options.trash_fn = [&](const fs::path& path, std::string& error) {
        std::error_code ec;
        fs::rename(path, trash_dir / path.filename(), ec);
        if (ec) {
            error = ec.message();
            return false;
        }
        return true;
    };
    options.audit_path = root / "audit.log";

    fs::path trash_target = root / "trash_me";
    fs::path delete_target = root / "delete_me";
    fs::path blocked = root / "cleanable";
    fs::create_directories(trash_target);
    fs::create_directories(delete_target);
    fs::create_directories(blocked);
    write_bytes(trash_target / "a.dat", 1024);
    write_bytes(delete_target / "b.dat", 2048);
    write_bytes(blocked / "keep.dat", 4096);

    std::vector<dh::CleanupItem> items;
    items.push_back({trash_target, "trash-rule", "Trash Rule",
                     dh::SafetyLevel::Review, 1024,
                     dh::CleanupActionKind::Trash});
    items.push_back({delete_target, "delete-rule", "Delete Rule",
                     dh::SafetyLevel::Safe, 2048,
                     dh::CleanupActionKind::Delete});
    items.push_back({blocked, "blocked-rule", "Blocked Rule",
                     dh::SafetyLevel::Review, 123,
                     dh::CleanupActionKind::Trash});

    dh::CleanupSessionResult result_run = dh::Cleaner::run(items, options);
    check(result_run.succeeded == 2, "cleaner: two items succeeded");
    check(result_run.failed == 1, "cleaner: protected item refused");
    check(result_run.bytes_freed == 3072, "cleaner: freed bytes accounted");
    check(result_run.bytes_failed == 123, "cleaner: failed bytes accounted");
    check(!fs::exists(trash_target), "cleaner: trashed target gone");
    check(!fs::exists(delete_target), "cleaner: deleted target gone");
    check(fs::exists(trash_dir / "trash_me"), "cleaner: trash received file");
    check(fs::exists(blocked), "cleaner: protected item untouched");
    check(fs::exists(root / "audit.log"), "cleaner: audit log written");
    {
        std::ifstream audit(root / "audit.log");
        std::string contents((std::istreambuf_iterator<char>(audit)),
                             std::istreambuf_iterator<char>());
        check(contents.find("delete-rule") != std::string::npos,
              "cleaner: audit records deleted path");
        check(contents.find("FAIL") != std::string::npos,
              "cleaner: audit records refusal");
    }

    dh::Cleaner::Options refused;
    refused.allow_permanent = false;
    refused.trash_fn = options.trash_fn;
    dh::Cleaner::Options symlink_only;
    symlink_only.allow_permanent = true;
    symlink_only.trash_fn = options.trash_fn;

    items.clear();
    fs::path perm_target = root / "perm_me";
    fs::create_directories(perm_target);
    write_bytes(perm_target / "c.dat", 512);
    items.push_back({perm_target, "delete-rule", "Delete Rule",
                     dh::SafetyLevel::Safe, 1,
                     dh::CleanupActionKind::Delete});
    dh::CleanupSessionResult permanent_refused = dh::Cleaner::run(items, refused);
    check(permanent_refused.failed == 1 &&
              permanent_refused.items[0].note == "permanent deletion disabled",
          "cleaner: permanent deletion requires allow_permanent");
    check(fs::exists(perm_target), "cleaner: disabled permanent delete left target");

    items.clear();
    items.push_back({root / "no_such_path", "missing", "Missing",
                     dh::SafetyLevel::Review, 1,
                     dh::CleanupActionKind::Trash});
    dh::CleanupSessionResult missing =
        dh::Cleaner::run(items, symlink_only);
    check(missing.failed == 1 && missing.items[0].note.find("no longer exists") != std::string::npos,
          "cleaner: missing path refused");

    items.clear();
    items.push_back({root / "loop", "symlink", "Symlink",
                     dh::SafetyLevel::Review, 1,
                     dh::CleanupActionKind::Trash});
    dh::CleanupSessionResult symlink_res =
        dh::Cleaner::run(items, symlink_only);
    check(symlink_res.failed == 1 &&
              symlink_res.items[0].note.find("symlink") != std::string::npos,
          "cleaner: symlink target refused");
    check(fs::exists(root / "loop"), "cleaner: symlink untouched (loop survives)");

    fs::path cancel_target = root / "cancel_me";
    fs::create_directories(cancel_target);
    write_bytes(cancel_target / "cancel.dat", 256);
    dh::Cleaner::Options cancel_options;
    cancel_options.trash_fn = [](const fs::path&, std::string& error) {
        error = "trash operation was canceled";
        return false;
    };
    std::vector<dh::CleanupItem> cancel_items;
    cancel_items.push_back({cancel_target, "cancel-rule", "Cancel Rule",
                            dh::SafetyLevel::Review, 256,
                            dh::CleanupActionKind::Trash});
    dh::CleanupSessionResult cancel_res = dh::Cleaner::run(cancel_items, cancel_options);
    check(cancel_res.succeeded == 0 && cancel_res.failed == 1 &&
              cancel_res.bytes_freed == 0,
          "cleaner: canceled/failed trash reports failure and no freed bytes");
    check(fs::exists(cancel_target / "cancel.dat"),
          "cleaner: canceled trash leaves target untouched");
}

void test_scan_cancel() {
    fs::path root = fs::temp_directory_path() / "diskhopper_cancel_tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    for (int i = 0; i < 60; ++i) {
        fs::path dir = root / ("dir_" + std::to_string(i)) / "sub";
        fs::create_directories(dir, ec);
        write_bytes(dir / "file.bin", 512);
    }

    dh::Scanner scanner;
    dh::Scanner::Options immediate;
    immediate.threads = 4;
    immediate.should_cancel = []() { return true; };
    dh::ScanResult cancelled = scanner.scan(root, immediate);
    check(cancelled.cancelled, "scan cancel: immediate cancel flagged");
    check(cancelled.tree != nullptr, "scan cancel: returns tree without deadlock");

    int calls = 0;
    dh::Scanner::Options partial;
    partial.threads = 1;
    partial.should_cancel = [&]() { return ++calls > 10; };
    dh::ScanResult partial_result = scanner.scan(root, partial);
    check(partial_result.tree != nullptr, "scan cancel: mid-scan cancel completes cleanly");

    dh::Scanner::Options never;
    never.threads = 2;
    never.should_cancel = []() { return false; };
    dh::ScanResult complete = scanner.scan(root, never);
    check(!complete.cancelled && complete.stats.file_count == 60,
          "scan cancel: non-cancelled scan counts all files");

    fs::remove_all(root, ec);
}

}

struct FakeLaunchd {
    bool loaded = false;
    bool running = false;
    int last_exit_code = 0;
    bool has_last_exit = false;
    bool fail_bootstrap = false;
    std::vector<std::vector<std::string>> calls;

    dh::CommandResult run(const std::vector<std::string>& args) {
        calls.push_back(args);
        dh::CommandResult r;
        r.exit_code = 0;
        if (args.size() < 2) {
            r.exit_code = 64;
            r.output = "usage: launchctl <subcommand>";
            return r;
        }
        const std::string& sub = args[1];
        if (sub == "print") {
            if (loaded) {
                std::ostringstream ss;
                ss << "gui/501/test.label = {\n"
                   << "\tstate = " << (running ? "running" : "not running") << "\n";
                if (running) ss << "\tpid = 4242\n";
                if (has_last_exit) ss << "\tlast exit code = " << last_exit_code << "\n";
                ss << "}\n";
                r.output = ss.str();
            } else {
                r.exit_code = 113;
                r.output = "Could not find service \"test.label\" in domain for user gui: 501\n";
            }
        } else if (sub == "bootout" || sub == "unload") {
            loaded = false;
            running = false;
        } else if (sub == "bootstrap" || sub == "load") {
            if (fail_bootstrap) {
                r.exit_code = 5;
                r.output = "Bootstrap failed: 5: Input/output error";
                loaded = false;
            } else {
                loaded = true;
            }
        }
        return r;
    }

    int count_subcommand(const std::string& sub) const {
        int n = 0;
        for (const auto& c : calls) {
            if (c.size() > 1 && c[1] == sub) ++n;
        }
        return n;
    }

    int first_index(const std::string& sub) const {
        for (size_t i = 0; i < calls.size(); ++i) {
            if (calls[i].size() > 1 && calls[i][1] == sub) return static_cast<int>(i);
        }
        return -1;
    }

    int last_index(const std::string& sub) const {
        for (int i = static_cast<int>(calls.size()) - 1; i >= 0; --i) {
            if (calls[static_cast<size_t>(i)].size() > 1 &&
                calls[static_cast<size_t>(i)][1] == sub) {
                return i;
            }
        }
        return -1;
    }
};

bool vec_contains(const std::vector<std::string>& v, const std::string& needle) {
    for (const auto& s : v) if (s == needle) return true;
    return false;
}

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void test_schedule() {
    // Label validation
    check(dh::valid_schedule_label("com.diskhopper.auto"), "schedule: default label valid");
    check(dh::valid_schedule_label("local-1_test") == false,
          "schedule: underscore in label rejected by label policy");
    check(!dh::valid_schedule_label("") && !dh::valid_schedule_label(".hidden") &&
              !dh::valid_schedule_label("a..b") && !dh::valid_schedule_label("../evil") &&
              !dh::valid_schedule_label("foo/bar") &&
              !dh::valid_schedule_label("a; touch /tmp/pwn"),
          "schedule: traversal, shell metacharacters, and bad labels rejected");

    // Interval parsing
    uint32_t interval = 0;
    check(dh::parse_interval_seconds("86400", interval) && interval == 86400,
          "schedule: plain seconds interval");
    check(dh::parse_interval_seconds("30m", interval) && interval == 1800,
          "schedule: minutes suffix");
    check(dh::parse_interval_seconds("12h", interval) && interval == 43200,
          "schedule: hours suffix");
    check(dh::parse_interval_seconds("2d", interval) && interval == 172800,
          "schedule: days suffix");
    check(dh::parse_interval_seconds("45S", interval) && interval == 45,
          "schedule: case-insensitive seconds suffix");
    check(!dh::parse_interval_seconds("", interval) &&
              !dh::parse_interval_seconds("0", interval) &&
              !dh::parse_interval_seconds("-60", interval) &&
              !dh::parse_interval_seconds("+60", interval) &&
              !dh::parse_interval_seconds("1.5h", interval) &&
              !dh::parse_interval_seconds("10x", interval) &&
              !dh::parse_interval_seconds("3600 ", interval) &&
              !dh::parse_interval_seconds("999999999999999h", interval),
          "schedule: invalid/overflowing intervals rejected");

    // XML escaping + plist round trip
    dh::ScheduleSpec spec;
    spec.label = "com.diskhopper.test";
    spec.program = "/tmp/disk hopper & co/bin/diskhopper";
    spec.target = "/Users/test/Cache & <Data> \"special\"  ";
    spec.interval_seconds = 3600;
    spec.top_n = 25;
    spec.clean_review = true;
    spec.clean_safe = true;
    spec.force = false;
    spec.run_at_load = true;
    spec.audit_path = "/Users/test/.diskhopper/audit & log.txt";
    spec.stdout_path = "/Users/test/Library/Logs/dh out.log";
    spec.stderr_path = "/Users/test/Library/Logs/dh err.log";

    const auto prog_args = dh::schedule_program_arguments(spec);
    check(!vec_contains(prog_args, "--force") && vec_contains(prog_args, "--review") &&
              vec_contains(prog_args, "--safe") && vec_contains(prog_args, "--yes") &&
              vec_contains(prog_args, "--audit") && prog_args.back() == spec.target.string(),
          "schedule: program arguments include clean flags, audit, and no --force by default");

    spec.force = true;
    check(vec_contains(dh::schedule_program_arguments(spec), "--force"),
          "schedule: --force included in arguments only when requested");
    spec.force = false;

    const std::string xml = dh::render_schedule_plist(spec);
    check(xml.find("Cache &amp; &lt;Data&gt;") != std::string::npos &&
              xml.find("<Data>") == std::string::npos,
          "schedule: rendered plist XML-escapes special characters");
    check(dh::xml_unescape("&amp;lt;") == "&lt;",
          "schedule: xml_unescape is single-pass (no double decoding)");

    dh::ParsedSchedulePlist parsed = dh::parse_schedule_plist(xml);
    check(parsed.valid && parsed.label == spec.label &&
              parsed.interval_seconds == 3600 && parsed.run_at_load &&
              parsed.program_arguments == prog_args &&
              parsed.stdout_path == spec.stdout_path.string() &&
              parsed.stderr_path == spec.stderr_path.string(),
          "schedule: plist round-trips exact arguments, label, interval, and logs");
    check(!dh::parse_schedule_plist("<plist><dict>").valid &&
              !dh::parse_schedule_plist("not xml").valid,
          "schedule: malformed XML rejected by parser");

    // Spec validation
    std::string verr;
    dh::ScheduleSpec bad = spec;
    bad.program = "relative/diskhopper";
    check(!dh::validate_schedule_spec(bad, verr), "schedule: relative binary rejected");
    bad = spec;
    bad.target = "relative-target";
    check(!dh::validate_schedule_spec(bad, verr), "schedule: relative target rejected");
    bad = spec;
    bad.interval_seconds = 60;
    check(!dh::validate_schedule_spec(bad, verr), "schedule: sub-5-minute interval rejected");
    bad = spec;
    bad.force = true;
    bad.clean_safe = false;
    check(!dh::validate_schedule_spec(bad, verr), "schedule: --force without --safe rejected");
    bad = spec;
    bad.clean_safe = false;
    bad.clean_review = false;
    check(!dh::validate_schedule_spec(bad, verr), "schedule: no categories selected rejected");
    bad = spec;
    bad.top_n = 0;
    check(!dh::validate_schedule_spec(bad, verr), "schedule: non-positive top rejected");

    // Sandbox paths under temp dir only
    fs::path sandbox = fs::temp_directory_path() /
                       ("diskhopper_schedule_tests_" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(sandbox, ec);
    fs::create_directories(sandbox, ec);

    dh::SchedulePaths paths;
    paths.home = sandbox / "home";
    paths.agents_dir = sandbox / "LaunchAgents";
    paths.uid = 501;

    dh::ScheduleSpec clean_spec = spec;
    clean_spec.program = sandbox / "bin" / "diskhopper";
    clean_spec.target = sandbox / "target";
    clean_spec.audit_path = sandbox / "audit.log";
    clean_spec.stdout_path = sandbox / "logs" / "out.log";
    clean_spec.stderr_path = sandbox / "logs" / "err.log";

    // Dry-run makes zero writes and runs zero external commands
    FakeLaunchd fake;
    dh::CommandRunner runner = [&](const std::vector<std::string>& a) {
        return fake.run(a);
    };
    const dh::ScheduleActionResult dry =
        dh::install_schedule(clean_spec, paths, false, runner);
    check(dry.ok && !dry.applied && !dry.changed && !dry.plist_text.empty(),
          "schedule: install dry-run reports a valid plan");
    check(!fs::exists(paths.agents_dir) && fake.calls.empty(),
          "schedule: install dry-run touches neither filesystem nor launchctl");

    // Real install with fake launchd
    const dh::ScheduleActionResult inst =
        dh::install_schedule(clean_spec, paths, true, runner);
    const fs::path plist_file = paths.agents_dir / (clean_spec.label + ".plist");
    check(inst.ok && inst.applied && inst.plist_written && fs::exists(plist_file),
          "schedule: apply writes plist and bootstraps service");
    check(fake.loaded && fake.count_subcommand("bootstrap") == 1 &&
              fake.count_subcommand("enable") == 1 &&
              fake.count_subcommand("kickstart") == 0,
          "schedule: apply loads and enables job but never kickstarts a clean immediately");

    fs::perms perms = fs::status(plist_file).permissions();
    check((perms & fs::perms::owner_write) != fs::perms::none &&
              (perms & fs::perms::group_write) == fs::perms::none &&
              (perms & fs::perms::others_write) == fs::perms::none,
          "schedule: plist permissions are owner-writable only (launchd requirement)");

    // Reload when already loaded must bootout before bootstrap
    const size_t calls_before_reinstall = fake.calls.size();
    fake.calls.clear();
    const dh::ScheduleActionResult reinst =
        dh::install_schedule(clean_spec, paths, true, runner);
    const int bootout_idx = fake.first_index("bootout");
    const int boot_idx = fake.last_index("bootstrap");
    check(reinst.ok && reinst.was_loaded && bootout_idx >= 0 && boot_idx > bootout_idx &&
              fake.calls.size() >= 2,
          "schedule: reinstall boots out previous instance before bootstrapping new one");
    (void)calls_before_reinstall;

    // query_schedule parses launchctl print fields
    fake.running = true;
    fake.has_last_exit = true;
    fake.last_exit_code = 0;
    const dh::LaunchdStatus st = dh::query_schedule(clean_spec.label, paths, runner);
    check(st.plist_exists && st.loaded && st.running && st.pid == 4242 &&
              st.has_last_exit_code && st.last_exit_code == 0,
          "schedule: query_schedule parses loaded/running/pid/last exit code");

    // Uninstall dry-run is side-effect free, apply removes file and unloads
    const size_t calls_before_uninstall_dry = fake.calls.size();
    const dh::ScheduleActionResult uninst_dry =
        dh::uninstall_schedule(clean_spec.label, paths, false, runner);
    check(uninst_dry.ok && !uninst_dry.applied && fs::exists(plist_file) &&
              fake.calls.size() == calls_before_uninstall_dry,
          "schedule: uninstall dry-run neither unloads nor deletes plist");

    const dh::ScheduleActionResult uninst =
        dh::uninstall_schedule(clean_spec.label, paths, true, runner);
    check(uninst.ok && uninst.applied && uninst.changed && uninst.plist_removed &&
              uninst.was_loaded && !fs::exists(plist_file) && !fake.loaded,
          "schedule: uninstall apply unloads job and removes plist");

    const dh::ScheduleActionResult uninst_again =
        dh::uninstall_schedule(clean_spec.label, paths, true, runner);
    check(uninst_again.ok && !uninst_again.changed && !uninst_again.plist_removed,
          "schedule: repeated uninstall is idempotent");

    // Bootstrap failure rolls back cleanly
    FakeLaunchd failing;
    failing.fail_bootstrap = true;
    dh::CommandRunner fail_runner = [&](const std::vector<std::string>& a) {
        return failing.run(a);
    };
    const dh::ScheduleActionResult failed_fresh =
        dh::install_schedule(clean_spec, paths, true, fail_runner);
    check(!failed_fresh.ok && !fs::exists(plist_file) &&
              failed_fresh.error.find("bootstrap failed") != std::string::npos,
          "schedule: failed bootstrap on fresh install removes unbootstrapped plist and errors");

    fs::create_directories(paths.agents_dir, ec);
    const std::string old_content = "OLD PLIST CONTENT";
    {
        std::ofstream out(plist_file, std::ios::binary | std::ios::trunc);
        out << old_content;
    }
    failing.calls.clear();
    const dh::ScheduleActionResult failed_overwrite =
        dh::install_schedule(clean_spec, paths, true, fail_runner);
    check(!failed_overwrite.ok && slurp(plist_file) == old_content && !failing.loaded,
          "schedule: failed overwrite restores previous plist and leaves service unloaded");

    // Invalid label never reaches outside agents_dir even if caller bypasses CLI
    const dh::ScheduleActionResult bad_label =
        dh::install_schedule([&]() {
            dh::ScheduleSpec s = clean_spec;
            s.label = "../../escape";
            return s;
        }(), paths, true, runner);
    check(!bad_label.ok && !fs::exists(sandbox / "escape.plist"),
          "schedule: path-traversal label rejected at library boundary");

    // run_process executes directly without a shell
    const fs::path sentinel = sandbox / "should_not_exist_sentinel";
    const std::string literal = "$(touch " + sentinel.string() + ") & echo";
    dh::CommandResult echo_res = dh::run_process({"/bin/echo", literal});
    check(echo_res.exit_code == 0 && echo_res.output.find(literal) != std::string::npos &&
              !fs::exists(sentinel),
          "schedule: run_process passes shell metacharacters literally (no shell)");

    dh::CommandResult streams_res =
        dh::run_process({"/bin/sh", "-c", "printf out; printf err >&2; exit 7"});
    check(streams_res.exit_code == 7 && streams_res.output.find("out") != std::string::npos &&
              streams_res.output.find("err") != std::string::npos,
          "schedule: run_process captures combined stdout/stderr and exit status");

    dh::CommandResult missing_res =
        dh::run_process({"/nonexistent/diskhopper-missing-binary-xyz"});
    check(missing_res.exit_code == -1 && !missing_res.output.empty(),
          "schedule: run_process handles missing executable gracefully");

    fs::remove_all(sandbox, ec);
}

int main() {
    test_scan();
    test_classification();
    test_cleaner();
    test_scan_cancel();
    test_schedule();
    std::printf("core_tests: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}