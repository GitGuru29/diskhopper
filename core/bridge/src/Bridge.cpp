#include "diskhopper/bridge/diskhopper.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "diskhopper/classifier/Classifier.hpp"
#include "diskhopper/cleaner/Cleaner.hpp"
#include "diskhopper/platform/Trash.hpp"
#include "diskhopper/rules/CleanupRule.hpp"
#include "diskhopper/scanner/Scanner.hpp"

namespace fs = std::filesystem;

struct DhEngineImpl {
    std::string home;
};

struct BucketRule {
    std::string path;
    std::string rule_id;
    std::string rule_name;
    uint64_t bytes = 0;
    diskhopper::SafetyLevel level = diskhopper::SafetyLevel::Protected;
};

struct LargestEntry {
    std::string name;
    std::string path;
    std::string label;
    uint64_t bytes = 0;
    int level = DhBucketProtected;
};

struct DhScanImpl {
    bool cancelled = false;
    std::string error;
    std::string root_string;
    diskhopper::ScanResult result;
    std::unique_ptr<diskhopper::Classifier> classifier;
    diskhopper::Report report;
    std::vector<BucketRule> safe;
    std::vector<BucketRule> review;
    std::vector<LargestEntry> largest;
};

struct DhCleanResultImpl {
    size_t planned = 0;
    size_t succeeded = 0;
    size_t failed = 0;
    uint64_t bytes_freed = 0;
    uint64_t bytes_failed = 0;
    std::string first_error;
};

namespace {

struct CancelToken {
    std::atomic<bool> cancelled{false};
};

void collect_level(const diskhopper::DirNode& node,
                   diskhopper::SafetyLevel target,
                   bool ancestor_selected,
                   std::vector<BucketRule>& out) {
    const bool selected = node.direct_match && node.level == target;
    if (selected && !ancestor_selected) {
        BucketRule rule;
        rule.path = node.path.string();
        rule.rule_id = node.rule_id;
        rule.rule_name = node.rule_name;
        rule.bytes = node.allocated;
        rule.level = node.level;
        out.push_back(std::move(rule));
    }
    for (const auto& child : node.children) {
        collect_level(*child, target, ancestor_selected || selected, out);
    }
}

int bucket_for_level(diskhopper::SafetyLevel level) {
    switch (level) {
        case diskhopper::SafetyLevel::Safe:
            return DhBucketSafe;
        case diskhopper::SafetyLevel::Review:
            return DhBucketReview;
        default:
            return DhBucketProtected;
    }
}

void collect_largest(const diskhopper::DirNode& root,
                     std::vector<LargestEntry>& out) {
    for (const auto& child : root.children) {
        if (child->allocated == 0) continue;
        LargestEntry entry;
        entry.name = child->name;
        entry.path = child->path.string();
        entry.label = child->rule_name.empty() ? "Folder" : child->rule_name;
        entry.bytes = child->allocated;
        entry.level = bucket_for_level(child->level);
        out.push_back(std::move(entry));
    }
    std::sort(out.begin(), out.end(),
              [](const LargestEntry& a, const LargestEntry& b) {
                  return a.bytes > b.bytes;
              });
    constexpr size_t kMaxLargest = 12;
    if (out.size() > kMaxLargest) out.resize(kMaxLargest);
}

bool is_within(const fs::path& candidate, const fs::path& base) {
    auto cb = candidate.begin();
    auto bb = base.begin();
    for (; bb != base.end(); ++bb, ++cb) {
        if (cb == candidate.end() || *cb != *bb) return false;
    }
    return true;
}

void sort_biggest_first(std::vector<BucketRule>& rules) {
    std::sort(rules.begin(), rules.end(),
              [](const BucketRule& a, const BucketRule& b) {
                  return a.bytes > b.bytes;
              });
}

}  // namespace

extern "C" {

DhEngine* dh_engine_create(const char* home_dir) {
    try {
        DhEngineImpl* engine = new DhEngineImpl();
        engine->home = (home_dir != nullptr) ? home_dir : "";
        return reinterpret_cast<DhEngine*>(engine);
    } catch (...) {
        return nullptr;
    }
}

void dh_engine_destroy(DhEngine* engine) {
    delete reinterpret_cast<DhEngineImpl*>(engine);
}

DhCancelToken* dh_cancel_token_create(void) {
    try {
        return reinterpret_cast<DhCancelToken*>(new CancelToken());
    } catch (...) {
        return nullptr;
    }
}

void dh_cancel_token_cancel(DhCancelToken* token) {
    if (token == nullptr) return;
    reinterpret_cast<CancelToken*>(token)->cancelled.store(true);
}

void dh_cancel_token_destroy(DhCancelToken* token) {
    delete reinterpret_cast<CancelToken*>(token);
}

DhScan* dh_scan(DhEngine* engine, const char* path, int threads) {
    return dh_scan_with_cancel(engine, path, threads, nullptr);
}

DhScan* dh_scan_with_cancel(DhEngine* engine, const char* path, int threads,
                            DhCancelToken* token) {
    if (engine == nullptr || path == nullptr || path[0] == '\0') {
        return nullptr;
    }
    try {
        const std::string home = reinterpret_cast<const DhEngineImpl*>(engine)->home;
        const CancelToken* cancel = reinterpret_cast<const CancelToken*>(token);

        DhScanImpl* scan = new DhScanImpl();
        diskhopper::Scanner scanner;
        diskhopper::Scanner::Options options;
        options.threads = threads > 0 ? static_cast<size_t>(threads) : 0;
        if (cancel != nullptr) {
            options.should_cancel = [cancel]() {
                return cancel->cancelled.load();
            };
        }
        scan->result = scanner.scan(fs::path(path), options);
        scan->root_string = scan->result.root.string();
        if (scan->result.cancelled) {
            scan->cancelled = true;
            return reinterpret_cast<DhScan*>(scan);
        }
        if (scan->result.tree == nullptr) {
            scan->error = "scan failed: " + fs::path(path).string();
            if (!scan->result.errors.empty()) {
                scan->error += " - " + scan->result.errors.front();
            }
            return reinterpret_cast<DhScan*>(scan);
        }
        scan->classifier = std::make_unique<diskhopper::Classifier>(
            home, diskhopper::default_cleanup_rules(),
            diskhopper::default_protection_rules());
        scan->classifier->apply(*scan->result.tree);
        scan->report = scan->classifier->summarize(*scan->result.tree, 1);
        collect_level(*scan->result.tree, diskhopper::SafetyLevel::Safe, false,
                      scan->safe);
        collect_level(*scan->result.tree, diskhopper::SafetyLevel::Review, false,
                      scan->review);
        collect_largest(*scan->result.tree, scan->largest);
        sort_biggest_first(scan->safe);
        sort_biggest_first(scan->review);
        return reinterpret_cast<DhScan*>(scan);
    } catch (...) {
        return nullptr;
    }
}

int dh_scan_was_cancelled(const DhScan* scan) {
    const DhScanImpl* impl = reinterpret_cast<const DhScanImpl*>(scan);
    return (impl != nullptr && impl->cancelled) ? 1 : 0;
}

const char* dh_scan_error(const DhScan* scan) {
    const DhScanImpl* impl = reinterpret_cast<const DhScanImpl*>(scan);
    return (impl != nullptr) ? impl->error.c_str() : "no scan";
}

void dh_scan_destroy(DhScan* scan) {
    delete reinterpret_cast<DhScanImpl*>(scan);
}

const char* dh_scan_root(const DhScan* scan) {
    const DhScanImpl* impl = reinterpret_cast<const DhScanImpl*>(scan);
    return (impl != nullptr) ? impl->root_string.c_str() : "";
}

uint64_t dh_scan_apparent(const DhScan* scan) {
    const DhScanImpl* impl = reinterpret_cast<const DhScanImpl*>(scan);
    return (impl != nullptr) ? impl->result.apparent : 0;
}

uint64_t dh_scan_allocated(const DhScan* scan) {
    const DhScanImpl* impl = reinterpret_cast<const DhScanImpl*>(scan);
    return (impl != nullptr) ? impl->result.allocated : 0;
}

uint64_t dh_scan_files(const DhScan* scan) {
    const DhScanImpl* impl = reinterpret_cast<const DhScanImpl*>(scan);
    return (impl != nullptr) ? impl->result.stats.file_count : 0;
}

uint64_t dh_scan_dirs(const DhScan* scan) {
    const DhScanImpl* impl = reinterpret_cast<const DhScanImpl*>(scan);
    return (impl != nullptr) ? impl->result.stats.dir_count : 0;
}

uint64_t dh_scan_symlinks(const DhScan* scan) {
    const DhScanImpl* impl = reinterpret_cast<const DhScanImpl*>(scan);
    return (impl != nullptr) ? impl->result.stats.symlink_count : 0;
}

uint64_t dh_scan_errors(const DhScan* scan) {
    const DhScanImpl* impl = reinterpret_cast<const DhScanImpl*>(scan);
    return (impl != nullptr) ? impl->result.stats.errors : 0;
}

uint64_t dh_scan_bucket_bytes(const DhScan* scan, int bucket) {
    const DhScanImpl* impl = reinterpret_cast<const DhScanImpl*>(scan);
    if (impl == nullptr) return 0;
    switch (bucket) {
    case DhBucketSafe:
        return impl->report.safe_bytes;
    case DhBucketReview:
        return impl->report.review_bytes;
    default:
        return impl->report.protected_bytes;
    }
}

size_t dh_scan_cleanable_count(const DhScan* scan, int bucket) {
    const DhScanImpl* impl = reinterpret_cast<const DhScanImpl*>(scan);
    if (impl == nullptr) return 0;
    switch (bucket) {
    case DhBucketSafe:
        return impl->safe.size();
    case DhBucketReview:
        return impl->review.size();
    default:
        return 0;
    }
}

static const std::vector<BucketRule>* rules_for_bucket(const DhScanImpl* impl,
                                                int bucket) {
    if (impl == nullptr) return nullptr;
    if (bucket == DhBucketSafe) return &impl->safe;
    if (bucket == DhBucketReview) return &impl->review;
    return nullptr;
}

const char* dh_scan_cleanable_path(const DhScan* scan, int bucket,
                                   size_t index) {
    const std::vector<BucketRule>* rules =
        rules_for_bucket(reinterpret_cast<const DhScanImpl*>(scan), bucket);
    if (rules == nullptr || index >= rules->size()) return nullptr;
    return (*rules)[index].path.c_str();
}

const char* dh_scan_cleanable_rule_id(const DhScan* scan, int bucket,
                                      size_t index) {
    const std::vector<BucketRule>* rules =
        rules_for_bucket(reinterpret_cast<const DhScanImpl*>(scan), bucket);
    if (rules == nullptr || index >= rules->size()) return nullptr;
    return (*rules)[index].rule_id.c_str();
}

const char* dh_scan_cleanable_rule_name(const DhScan* scan, int bucket,
                                        size_t index) {
    const std::vector<BucketRule>* rules =
        rules_for_bucket(reinterpret_cast<const DhScanImpl*>(scan), bucket);
    if (rules == nullptr || index >= rules->size()) return nullptr;
    return (*rules)[index].rule_name.c_str();
}

uint64_t dh_scan_cleanable_size(const DhScan* scan, int bucket,
                                size_t index) {
    const std::vector<BucketRule>* rules =
        rules_for_bucket(reinterpret_cast<const DhScanImpl*>(scan), bucket);
    if (rules == nullptr || index >= rules->size()) return 0;
    return (*rules)[index].bytes;
}

static const LargestEntry* largest_at(const DhScan* scan, size_t index) {
    const DhScanImpl* impl = reinterpret_cast<const DhScanImpl*>(scan);
    if (impl == nullptr || index >= impl->largest.size()) return nullptr;
    return &impl->largest[index];
}

size_t dh_scan_largest_count(const DhScan* scan) {
    const DhScanImpl* impl = reinterpret_cast<const DhScanImpl*>(scan);
    return impl != nullptr ? impl->largest.size() : 0;
}

const char* dh_scan_largest_name(const DhScan* scan, size_t index) {
    const LargestEntry* e = largest_at(scan, index);
    return e != nullptr ? e->name.c_str() : "";
}

const char* dh_scan_largest_path(const DhScan* scan, size_t index) {
    const LargestEntry* e = largest_at(scan, index);
    return e != nullptr ? e->path.c_str() : "";
}

const char* dh_scan_largest_label(const DhScan* scan, size_t index) {
    const LargestEntry* e = largest_at(scan, index);
    return e != nullptr ? e->label.c_str() : "";
}

uint64_t dh_scan_largest_bytes(const DhScan* scan, size_t index) {
    const LargestEntry* e = largest_at(scan, index);
    return e != nullptr ? e->bytes : 0;
}

int dh_scan_largest_level(const DhScan* scan, size_t index) {
    const LargestEntry* e = largest_at(scan, index);
    return e != nullptr ? e->level : DhBucketProtected;
}

DhCleanResult* run_clean_plan(DhScanImpl* impl,
                              std::vector<diskhopper::CleanupItem>&& items,
                              int permanent_safe, const char* audit_path) {
    diskhopper::Cleaner::Options options;
    options.allow_permanent = permanent_safe != 0;
    options.protection_check = [classifier = impl->classifier.get()](
                                   const fs::path& path) {
        return !classifier->is_protected(path);
    };
    options.permanent_gate = diskhopper::time_machine_available;
    options.trash_fn = diskhopper::move_to_trash;
    options.audit_path = (audit_path != nullptr && audit_path[0] != '\0')
                             ? fs::path(audit_path)
                             : fs::path();

    const diskhopper::CleanupSessionResult outcome =
        diskhopper::Cleaner::run(items, options);

    DhCleanResultImpl* result = new DhCleanResultImpl();
    result->planned = outcome.planned;
    result->succeeded = outcome.succeeded;
    result->failed = outcome.failed;
    result->bytes_freed = outcome.bytes_freed;
    result->bytes_failed = outcome.bytes_failed;
    for (const auto& item : outcome.items) {
        if (!item.success) {
            result->first_error = item.note;
            break;
        }
    }
    return reinterpret_cast<DhCleanResult*>(result);
}

DhCleanResult* dh_clean(DhScan* scan, int include_safe, int include_review,
                        int permanent_safe, const char* audit_path) {
    DhScanImpl* impl = reinterpret_cast<DhScanImpl*>(scan);
    if (impl == nullptr || impl->result.tree == nullptr) return nullptr;
    try {
        std::vector<diskhopper::CleanupItem> items;
        std::vector<fs::path> claimed;
        auto add = [&](const BucketRule& rule,
                       diskhopper::CleanupActionKind action) {
            const fs::path candidate = fs::path(rule.path).lexically_normal();
            for (const auto& base : claimed) {
                if (is_within(candidate, base)) return;
            }
            diskhopper::CleanupItem item;
            item.path = candidate;
            item.rule_id = rule.rule_id;
            item.rule_name = rule.rule_name;
            item.level = rule.level;
            item.bytes = rule.bytes;
            item.action = action;
            items.push_back(std::move(item));
            claimed.push_back(candidate);
        };
        if (include_review != 0) {
            for (const auto& rule : impl->review) {
                add(rule, diskhopper::CleanupActionKind::Trash);
            }
        }
        if (include_safe != 0) {
            const diskhopper::CleanupActionKind action =
                permanent_safe != 0 ? diskhopper::CleanupActionKind::Delete
                                    : diskhopper::CleanupActionKind::Trash;
            for (const auto& rule : impl->safe) {
                add(rule, action);
            }
        }
        return run_clean_plan(impl, std::move(items), permanent_safe, audit_path);
    } catch (...) {
        return nullptr;
    }
}

DhCleanResult* dh_clean_items(DhScan* scan, const char* const* paths,
                              size_t count, int permanent_safe,
                              const char* audit_path) {
    DhScanImpl* impl = reinterpret_cast<DhScanImpl*>(scan);
    if (impl == nullptr || impl->result.tree == nullptr ||
        (paths == nullptr && count > 0)) {
        return nullptr;
    }
    try {
        auto canonical_norm = [](const fs::path& p) {
            std::error_code ec;
            fs::path resolved = fs::weakly_canonical(p, ec);
            if (!ec && !resolved.empty()) return resolved.lexically_normal();
            return p.lexically_normal();
        };

        std::vector<fs::path> requested_paths;
        requested_paths.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            if (paths[i] != nullptr && paths[i][0] != '\0') {
                requested_paths.push_back(canonical_norm(fs::path(paths[i])));
            }
        }

        std::vector<diskhopper::CleanupItem> items;
        std::vector<fs::path> claimed;

        auto add_matching = [&](const std::vector<BucketRule>& pool,
                                diskhopper::SafetyLevel expected_level) {
            for (const auto& rule : pool) {
                if (rule.level != expected_level) continue;
                const fs::path candidate =
                    canonical_norm(fs::path(rule.path));
                bool requested = false;
                for (const auto& req : requested_paths) {
                    if (req == candidate) {
                        requested = true;
                        break;
                    }
                }
                if (!requested) continue;

                bool overlap = false;
                for (const auto& base : claimed) {
                    if (is_within(candidate, base)) {
                        overlap = true;
                        break;
                    }
                }
                if (overlap) continue;

                diskhopper::CleanupItem item;
                item.path = candidate;
                item.rule_id = rule.rule_id;
                item.rule_name = rule.rule_name;
                item.level = rule.level;
                item.bytes = rule.bytes;
                item.action = (expected_level == diskhopper::SafetyLevel::Safe &&
                               permanent_safe != 0)
                                  ? diskhopper::CleanupActionKind::Delete
                                  : diskhopper::CleanupActionKind::Trash;
                items.push_back(std::move(item));
                claimed.push_back(candidate);
            }
        };

        add_matching(impl->review, diskhopper::SafetyLevel::Review);
        add_matching(impl->safe, diskhopper::SafetyLevel::Safe);

        return run_clean_plan(impl, std::move(items), permanent_safe, audit_path);
    } catch (...) {
        return nullptr;
    }
}

size_t dh_clean_planned(const DhCleanResult* result) {
    const DhCleanResultImpl* impl =
        reinterpret_cast<const DhCleanResultImpl*>(result);
    return (impl != nullptr) ? impl->planned : 0;
}

size_t dh_clean_succeeded(const DhCleanResult* result) {
    const DhCleanResultImpl* impl =
        reinterpret_cast<const DhCleanResultImpl*>(result);
    return (impl != nullptr) ? impl->succeeded : 0;
}

size_t dh_clean_failed(const DhCleanResult* result) {
    const DhCleanResultImpl* impl =
        reinterpret_cast<const DhCleanResultImpl*>(result);
    return (impl != nullptr) ? impl->failed : 0;
}

uint64_t dh_clean_bytes_freed(const DhCleanResult* result) {
    const DhCleanResultImpl* impl =
        reinterpret_cast<const DhCleanResultImpl*>(result);
    return (impl != nullptr) ? impl->bytes_freed : 0;
}

uint64_t dh_clean_bytes_failed(const DhCleanResult* result) {
    const DhCleanResultImpl* impl =
        reinterpret_cast<const DhCleanResultImpl*>(result);
    return (impl != nullptr) ? impl->bytes_failed : 0;
}

const char* dh_clean_first_error(const DhCleanResult* result) {
    const DhCleanResultImpl* impl =
        reinterpret_cast<const DhCleanResultImpl*>(result);
    return (impl != nullptr) ? impl->first_error.c_str() : "";
}

void dh_clean_destroy(DhCleanResult* result) {
    delete reinterpret_cast<DhCleanResultImpl*>(result);
}

int dh_time_machine_available(void) {
    return diskhopper::time_machine_available() ? 1 : 0;
}

}  // extern "C"