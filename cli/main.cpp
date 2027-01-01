#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <mutex>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <unistd.h>
#endif

#include "diskhopper/classifier/Classifier.hpp"
#include "diskhopper/cleaner/Cleaner.hpp"
#include "diskhopper/platform/Schedule.hpp"
#include "diskhopper/platform/Trash.hpp"
#include "diskhopper/platform/UserPaths.hpp"
#include "diskhopper/rules/CleanupRule.hpp"
#include "diskhopper/scanner/Scanner.hpp"

namespace {

const char* kVersion = "0.6.0";

bool stdout_is_tty() {
#if defined(__APPLE__)
    return ::isatty(::fileno(stdout)) != 0;
#else
    return false;
#endif
}

struct Options {
    std::filesystem::path root = ".";
    bool root_given = false;
    int max_depth = 2;
    int top_n = 10;
    int threads = 0;
    bool json = false;
    bool quiet = false;
    bool help = false;
    bool version = false;
    bool clean_safe = false;
    bool clean_review = false;
    bool force = false;
    bool dry_run = false;
    bool yes = false;
    std::filesystem::path audit_path;
    // schedule subcommand options
    std::string schedule_sub;
    uint32_t interval_seconds = diskhopper::kDefaultScheduleInterval;
    std::string label = diskhopper::kDefaultScheduleLabel;
    std::filesystem::path binary_path;
    std::filesystem::path agents_dir;
    bool run_at_load = false;
};

struct ParsedArgs {
    std::string command;
    Options opts;
    bool ok = true;
};

void print_report_json(const diskhopper::ScanResult& scan_result,
                        const diskhopper::Report& report);
void print_clean_session_json(const diskhopper::CleanupSessionResult& result,
                            bool dry_run = false);
void print_clean_refusal_json(const std::string& code, const std::string& message,
                              const std::vector<diskhopper::CleanupItem>* items = nullptr);

void usage() {
    std::printf(
        "diskhopper %s - storage analyzer\n"
        "\n"
        "Usage:\n"
        "  diskhopper scan [OPTIONS] [PATH]\n"
        "  diskhopper report [OPTIONS] [PATH]\n"
        "  diskhopper explain [OPTIONS] [PATH]\n"
        "  diskhopper clean [OPTIONS] [PATH]\n"
        "  diskhopper schedule <install|uninstall|status> [OPTIONS] [PATH]\n"
        "\n"
        "Commands:\n"
        "  scan         Scan a directory tree and report sizes\n"
        "  report       Classify storage as SAFE / REVIEW / PROTECTED\n"
        "  explain      Break down why a path uses its space\n"
        "  clean        Remove caches; REVIEW goes to Trash, SAFE only with --force\n"
        "  schedule     Manage a per-user launchd cleanup agent (macOS)\n"
        "\n"
        "Schedule subcommands:\n"
        "  install      Preview launchd agent (default; --yes writes and loads it)\n"
        "               Defaults to --review, target ~, interval 24h, audit enabled\n"
        "  uninstall    Preview removal (default; --yes unloads and removes plist)\n"
        "  status       Show installed plist and live launchd state (read-only)\n"
        "\n"
        "Options:\n"
        "  --depth N      Max tree depth to print (default 2)\n"
        "  --top N        Top entries to list / clean items cap (default 10)\n"
        "  --threads N    Scanner worker threads (default: CPU count)\n"
        "  --json         Emit machine-readable JSON (scan/report/clean/schedule)\n"
        "  --quiet, -q    Suppress human-readable output (errors go to stderr)\n"
        "  --safe         Include SAFE items in a clean plan\n"
        "  --review       Include REVIEW items in a clean plan\n"
        "  --force        Permanently delete SAFE items (requires Time Machine)\n"
        "  --dry-run      Show the plan without changing anything\n"
        "  --audit FILE   Append a session audit log to FILE\n"
        "  --yes          Execute the plan / apply schedule changes\n"
        "  --interval T   Schedule interval: seconds or 30m/12h/7d (default 24h, min 300s)\n"
        "  --label NAME   Launchd label (default com.diskhopper.auto)\n"
        "  --binary FILE  Absolute path to diskhopper binary written into the plist\n"
        "  --agents-dir D Override ~/Library/LaunchAgents directory\n"
        "  --run-at-load  Also run the scheduled job when loaded at login\n"
        "  --help         Show this help\n"
        "  --version      Show version\n",
        kVersion);
}

std::string human(uint64_t bytes) {
    const char* units[] = {"B", "KB", "MB", "GB", "TB", "PB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    const int max_unit = static_cast<int>(sizeof(units) / sizeof(units[0])) - 1;
    while (value >= 1024.0 && unit < max_unit) {
        value /= 1024.0;
        ++unit;
    }
    char buf[64];
    if (unit == 0) {
        std::snprintf(buf, sizeof(buf), "%.0f %s", value, units[unit]);
    } else {
        std::snprintf(buf, sizeof(buf), "%.1f %s", value, units[unit]);
    }
    return buf;
}

bool parse_int_range(const char* text, int min_value, int max_value, int& out) {
    if (text == nullptr || text[0] == '\0') return false;
    std::string s(text);
    size_t start = (s[0] == '-') ? 1 : 0;
    if (start >= s.size()) return false;
    for (size_t j = start; j < s.size(); ++j) {
        if (s[j] < '0' || s[j] > '9') return false;
    }
    try {
        size_t consumed = 0;
        long value = std::stol(s, &consumed, 10);
        if (consumed != s.size() || value < min_value || value > max_value) return false;
        out = static_cast<int>(value);
        return true;
    } catch (...) {
        return false;
    }
}

ParsedArgs parse_args(int argc, char** argv) {
    ParsedArgs out;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "scan" || arg == "report" || arg == "explain" || arg == "clean" ||
            arg == "schedule") {
            out.command = arg;
        } else if (out.command == "schedule" && out.opts.schedule_sub.empty() &&
                   (arg == "install" || arg == "uninstall" || arg == "status")) {
            out.opts.schedule_sub = arg;
        } else if (arg == "--depth") {
            if (i + 1 >= argc || !parse_int_range(argv[i + 1], 0, 1000, out.opts.max_depth)) {
                std::fprintf(stderr, "error: --depth requires an integer between 0 and 1000\n");
                out.ok = false;
                return out;
            }
            ++i;
        } else if (arg == "--top") {
            if (i + 1 >= argc || !parse_int_range(argv[i + 1], 0, 1000000, out.opts.top_n)) {
                std::fprintf(stderr, "error: --top requires an integer between 0 and 1000000\n");
                out.ok = false;
                return out;
            }
            ++i;
        } else if (arg == "--threads") {
            if (i + 1 >= argc || !parse_int_range(argv[i + 1], 0, 1024, out.opts.threads)) {
                std::fprintf(stderr, "error: --threads requires an integer between 0 and 1024\n");
                out.ok = false;
                return out;
            }
            ++i;
        } else if (arg == "--interval") {
            if (i + 1 >= argc ||
                !diskhopper::parse_interval_seconds(argv[i + 1], out.opts.interval_seconds)) {
                std::fprintf(stderr, "error: --interval expects seconds or a duration like 30m, 12h, 7d\n");
                out.ok = false;
                return out;
            }
            ++i;
        } else if (arg == "--label") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: --label requires a value\n");
                out.ok = false;
                return out;
            }
            out.opts.label = argv[++i];
        } else if (arg == "--binary") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: --binary requires a value\n");
                out.ok = false;
                return out;
            }
            out.opts.binary_path = argv[++i];
        } else if (arg == "--agents-dir") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: --agents-dir requires a value\n");
                out.ok = false;
                return out;
            }
            out.opts.agents_dir = argv[++i];
        } else if (arg == "--run-at-load") {
            out.opts.run_at_load = true;
        } else if (arg == "--audit") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: --audit requires a value\n");
                out.ok = false;
                return out;
            }
            out.opts.audit_path = argv[++i];
        } else if (arg == "--json") {
            out.opts.json = true;
        } else if (arg == "--quiet" || arg == "-q") {
            out.opts.quiet = true;
        } else if (arg == "--safe") {
            out.opts.clean_safe = true;
        } else if (arg == "--review") {
            out.opts.clean_review = true;
        } else if (arg == "--force") {
            out.opts.force = true;
        } else if (arg == "--dry-run") {
            out.opts.dry_run = true;
        } else if (arg == "--yes") {
            out.opts.yes = true;
        } else if (arg == "--help") {
            out.opts.help = true;
        } else if (arg == "--version") {
            out.opts.version = true;
        } else if (arg.size() > 1 && arg[0] == '-') {
            std::fprintf(stderr, "error: unknown option '%s'\n", arg.c_str());
            out.ok = false;
            return out;
        } else {
            if (out.command == "schedule") {
                if (out.opts.schedule_sub.empty()) {
                    std::fprintf(stderr, "error: expected schedule subcommand (install, uninstall, or status) before '%s'\n",
                                 arg.c_str());
                    out.ok = false;
                    return out;
                }
                if (out.opts.root_given || arg == "install" || arg == "uninstall" ||
                    arg == "status") {
                    std::fprintf(stderr, "error: unexpected extra argument '%s' for schedule\n",
                                 arg.c_str());
                    out.ok = false;
                    return out;
                }
            }
            out.opts.root = arg;
            out.opts.root_given = true;
        }
    }
    return out;
}

std::vector<const diskhopper::DirNode*> sorted_children(const diskhopper::DirNode& node) {
    std::vector<const diskhopper::DirNode*> children;
    children.reserve(node.children.size());
    for (const auto& child : node.children) children.push_back(child.get());
    std::sort(children.begin(), children.end(),
              [](const diskhopper::DirNode* a, const diskhopper::DirNode* b) {
                  return a->allocated > b->allocated;
              });
    return children;
}

bool empty_node(const diskhopper::DirNode& node) {
    return node.allocated == 0 && node.file_count == 0 && node.children.empty();
}

void print_tree(const diskhopper::DirNode& node, int depth, int max_depth) {
    std::string indent(static_cast<size_t>(depth) * 2, ' ');
    std::printf("%s%s  %s\n", indent.c_str(), node.name.c_str(), human(node.allocated).c_str());
    if (depth >= max_depth) return;
    for (const diskhopper::DirNode* child : sorted_children(node)) {
        if (!empty_node(*child)) {
            print_tree(*child, depth + 1, max_depth);
        }
    }
}

std::string json_escape(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (unsigned char c : input) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20) {
                    char buf[7];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
                break;
        }
    }
    return out;
}

void print_json(const diskhopper::DirNode& node, int depth) {
    std::printf("{\"name\":\"%s\",\"apparent\":%llu,\"allocated\":%llu,"
                "\"files\":%llu,\"dirs\":%llu",
                json_escape(node.name).c_str(),
                static_cast<unsigned long long>(node.apparent),
                static_cast<unsigned long long>(node.allocated),
                static_cast<unsigned long long>(node.file_count),
                static_cast<unsigned long long>(node.dir_count));
    if (depth > 0) {
        std::printf(",\"children\":[");
        bool first = true;
        for (const diskhopper::DirNode* child : sorted_children(node)) {
            if (!first) std::printf(",");
            first = false;
            print_json(*child, depth - 1);
        }
        std::printf("]");
    }
    std::printf("}");
}

void print_summary(const diskhopper::ScanResult& result, double seconds) {
    std::printf("diskhopper %s\n", kVersion);
    std::printf("Scanning: %s\n\n", result.root.string().c_str());
    std::printf("Files: %llu   Directories: %llu   Symlinks: %llu   Other: %llu\n",
                static_cast<unsigned long long>(result.stats.file_count),
                static_cast<unsigned long long>(result.stats.dir_count),
                static_cast<unsigned long long>(result.stats.symlink_count),
                static_cast<unsigned long long>(result.stats.other_count));
    if (result.stats.hardlink_deduped > 0) {
        std::printf("Hard-linked files counted once: %llu\n",
                    static_cast<unsigned long long>(result.stats.hardlink_deduped));
    }
    std::printf("Apparent:  %s\n", human(result.apparent).c_str());
    std::printf("Allocated: %s\n", human(result.allocated).c_str());

    const uint64_t items =
        result.stats.file_count + result.stats.dir_count +
        result.stats.symlink_count + result.stats.other_count;
    if (seconds > 0.0 && items > 0) {
        std::printf("Scanned %llu items in %.2fs (%.0f items/s)\n",
                    static_cast<unsigned long long>(items), seconds,
                    static_cast<double>(items) / seconds);
    }
    if (result.stats.errors > 0) {
        std::printf("\nErrors: %llu\n", static_cast<unsigned long long>(result.stats.errors));
        const size_t shown = std::min<size_t>(result.errors.size(), 5);
        for (size_t i = 0; i < shown; ++i) {
            std::printf("  %s\n", result.errors[i].c_str());
        }
        if (result.errors.size() > shown) {
            std::printf("  ... and %zu more\n", result.errors.size() - shown);
        }
    }
}

std::vector<std::pair<std::string, diskhopper::RuleTotal>> sorted_totals(
    const std::map<std::string, diskhopper::RuleTotal>& totals) {
    std::vector<std::pair<std::string, diskhopper::RuleTotal>> rows(totals.begin(), totals.end());
    std::sort(rows.begin(), rows.end(),
              [](const auto& a, const auto& b) { return a.second.bytes > b.second.bytes; });
    return rows;
}

void print_rule_table(const std::map<std::string, diskhopper::RuleTotal>& totals,
                      const std::string& prefix) {
    size_t width = 0;
    for (const auto& [id, total] : totals) {
        width = std::max(width, total.name.size());
    }
    std::string prefix_path = prefix + "/";
    for (const auto& [id, total] : sorted_totals(totals)) {
        if (total.bytes == 0) continue;
        std::printf("  %-*s  %8s   %s\n",
                    static_cast<int>(width), total.name.c_str(),
                    human(total.bytes).c_str(), prefix_path.c_str());
    }
}

void print_report(const diskhopper::ScanResult& scan_result,
                  const diskhopper::Report& report,
                  const std::vector<diskhopper::CleanupRule>& protections) {
    std::printf("diskhopper %s - storage report\n", kVersion);
    std::printf("Scanning: %s\n\n", scan_result.root.string().c_str());
    std::printf("Files: %llu   Directories: %llu   Symlinks: %llu   Other: %llu\n",
                static_cast<unsigned long long>(scan_result.stats.file_count),
                static_cast<unsigned long long>(scan_result.stats.dir_count),
                static_cast<unsigned long long>(scan_result.stats.symlink_count),
                static_cast<unsigned long long>(scan_result.stats.other_count));
    std::printf("Allocated: %s   (%llu files)\n\n",
                human(scan_result.allocated).c_str(),
                static_cast<unsigned long long>(scan_result.stats.file_count));

    std::printf("SAFE - regenerable, deterministic\n");
    print_rule_table(report.safe, "~");
    std::printf("  SAFE TOTAL:             %s\n", human(report.safe_bytes).c_str());

    std::printf("\nREVIEW - potentially removable, check first\n");
    print_rule_table(report.review, "~");
    std::printf("  REVIEW TOTAL:           %s\n", human(report.review_bytes).c_str());

    std::printf("\nEstimated cleanable: %s\n",
                human(report.safe_bytes + report.review_bytes).c_str());

    std::printf("\nPROTECTED - never offered for cleanup\n");
    std::printf("  Protected total:        %s\n", human(report.protected_bytes).c_str());
    size_t shown = 0;
    for (const auto& [id, total] : sorted_totals(report.protected_roots)) {
        if (shown >= 6) break;
        if (total.bytes == 0) continue;
        std::string target;
        for (const auto& rule : protections) {
            if (rule.id == id) {
                target = rule.value;
                break;
            }
        }
        if (target.empty()) target = id;
        std::printf("  %-28s %8s   ~/%s\n", total.name.c_str(),
                    human(total.bytes).c_str(), target.c_str());
        ++shown;
    }
    if (report.default_protected_bytes > 0) {
        std::printf("  %-28s %8s   (unclassified, protected by default)\n",
                    "Other / unclassified", human(report.default_protected_bytes).c_str());
    }

    if (!report.top_cleanable.empty()) {
        std::printf("\nLargest cleanable locations:\n");
        for (const diskhopper::DirNode* node : report.top_cleanable) {
            std::printf("  %8s  %-22s  %s\n",
                        human(node->allocated).c_str(),
                        node->rule_name.c_str(),
                        node->path.string().c_str());
        }
    }

    std::printf("\nProtection: %zu hard-coded rules.\n", protections.size());
    std::printf("Nothing was deleted. This report is read-only.\n");
}

uint64_t own_bytes(const diskhopper::DirNode& node) {
    uint64_t own = node.allocated;
    for (const auto& child : node.children) own -= child->allocated;
    return own;
}

const char* explain_tag(const diskhopper::Classification& classification) {
    if (classification.name == "Project") return "PROJECT";
    if (classification.name == "Other") return "OTHER";
    switch (classification.level) {
        case diskhopper::SafetyLevel::Safe:
            return "SAFE";
        case diskhopper::SafetyLevel::Review:
            return "REVIEW";
        default:
            return "PROTECTED";
    }
}

struct ExplainTotals {
    uint64_t project = 0;
    uint64_t safe = 0;
    uint64_t review = 0;
    uint64_t other = 0;
};

void collect_totals(const diskhopper::DirNode& node,
                    const diskhopper::Classifier& classifier,
                    ExplainTotals& totals) {
    const diskhopper::Classification c = classifier.describe(node);
    if (c.name == "Project") {
        totals.project += node.allocated;
        return;
    }
    const uint64_t own = own_bytes(node);
    if (c.name == "Other") {
        totals.other += own;
    } else if (c.level == diskhopper::SafetyLevel::Safe) {
        totals.safe += own;
    } else if (c.level == diskhopper::SafetyLevel::Review) {
        totals.review += own;
    } else {
        totals.other += own;
    }
    for (const auto& child : node.children) collect_totals(*child, classifier, totals);
}

void print_drill(const diskhopper::DirNode& kid,
                 const diskhopper::Classifier& classifier,
                 int max_drill) {
    if (own_bytes(kid) * 4 >= kid.allocated) return;
    std::vector<const diskhopper::DirNode*> inside;
    inside.reserve(kid.children.size());
    for (const auto& child : kid.children) inside.push_back(child.get());
    std::sort(inside.begin(), inside.end(),
              [](const diskhopper::DirNode* a, const diskhopper::DirNode* b) {
                  return a->allocated > b->allocated;
              });
    size_t shown = 0;
    uint64_t hidden_bytes = 0;
    size_t hidden_count = 0;
    for (const diskhopper::DirNode* inner : inside) {
        if (empty_node(*inner)) continue;
        if (shown >= static_cast<size_t>(max_drill)) {
            hidden_bytes += inner->allocated;
            ++hidden_count;
            continue;
        }
        const diskhopper::Classification c = classifier.describe(*inner);
        std::printf("      %8s  %-20s  [%-7s]\n",
                    human(inner->allocated).c_str(),
                    inner->name.c_str(),
                    explain_tag(c));
        ++shown;
    }
    if (hidden_count > 0) {
        std::printf("      %8s  ... and %zu more inside\n",
                    human(hidden_bytes).c_str(), hidden_count);
    }
}

void print_explain_children(const diskhopper::DirNode& node,
                            const diskhopper::Classifier& classifier,
                            int max_children) {
    std::vector<const diskhopper::DirNode*> kids;
    kids.reserve(node.children.size());
    for (const auto& child : node.children) kids.push_back(child.get());
    std::sort(kids.begin(), kids.end(),
              [](const diskhopper::DirNode* a, const diskhopper::DirNode* b) {
                  return a->allocated > b->allocated;
              });

    size_t shown = 0;
    uint64_t hidden_bytes = 0;
    size_t hidden_count = 0;
    for (const diskhopper::DirNode* kid : kids) {
        if (empty_node(*kid)) continue;
        if (shown >= static_cast<size_t>(max_children)) {
            hidden_bytes += kid->allocated;
            ++hidden_count;
            continue;
        }
        const diskhopper::Classification c = classifier.describe(*kid);
        std::printf("  %8s  %-24s  [%-7s]  %s\n",
                    human(kid->allocated).c_str(),
                    kid->name.c_str(),
                    explain_tag(c),
                    c.reason.c_str());
        if (c.name == "Other") {
            print_drill(*kid, classifier, 3);
        }
        ++shown;
    }
    if (hidden_count > 0) {
        std::printf("  %8s  ... and %zu more items\n",
                    human(hidden_bytes).c_str(), hidden_count);
    }
}

void print_explain(const diskhopper::ScanResult& scan_result,
                   const diskhopper::Classifier& classifier,
                   int max_children) {
    const diskhopper::DirNode& root = *scan_result.tree;
    std::printf("diskhopper %s - explain\n", kVersion);
    std::printf("Path: %s\n", root.path.string().c_str());
    std::printf("  Total: %s - %s\n", human(root.allocated).c_str(), root.reason.c_str());
    std::printf("  %llu files, %llu dirs\n\n",
                static_cast<unsigned long long>(scan_result.stats.file_count),
                static_cast<unsigned long long>(scan_result.stats.dir_count));

    std::printf("Breakdown of what this path contains:\n");
    print_explain_children(root, classifier, max_children);

    ExplainTotals totals;
    collect_totals(root, classifier, totals);
    std::printf("\nTotals:  PROJECT %s  |  REVIEW %s  |  SAFE %s  |  OTHER %s\n",
                human(totals.project).c_str(), human(totals.review).c_str(),
                human(totals.safe).c_str(), human(totals.other).c_str());
    std::printf("Nothing was deleted. This report is read-only.\n");
}

void collect_clean_items(const diskhopper::DirNode& node, bool ancestor_selected,
                         bool pick_safe, bool pick_review, bool force,
                         std::vector<diskhopper::CleanupItem>& out) {
    const bool selected =
        node.direct_match &&
        ((node.level == diskhopper::SafetyLevel::Safe && pick_safe) ||
         (node.level == diskhopper::SafetyLevel::Review && pick_review));
    if (selected && !ancestor_selected) {
        diskhopper::CleanupItem item;
        item.path = node.path;
        item.rule_id = node.rule_id;
        item.rule_name = node.rule_name;
        item.level = node.level;
        item.bytes = node.allocated;
        item.action = node.level == diskhopper::SafetyLevel::Safe && force
                          ? diskhopper::CleanupActionKind::Delete
                          : diskhopper::CleanupActionKind::Trash;
        out.push_back(item);
    }
    for (const auto& child : node.children) {
        collect_clean_items(*child, ancestor_selected || selected,
                            pick_safe, pick_review, force, out);
    }
}

const char* action_label(diskhopper::CleanupActionKind action) {
    return action == diskhopper::CleanupActionKind::Trash ? "Trash" : "Delete";
}

uint64_t print_clean_plan(const std::vector<diskhopper::CleanupItem>& items) {
    uint64_t total = 0;
    uint64_t trash_bytes = 0;
    uint64_t delete_bytes = 0;
    for (const auto& item : items) {
        std::printf("  %8s  [%-6s]  %-22s  %-7s  %s\n",
                    human(item.bytes).c_str(),
                    item.level == diskhopper::SafetyLevel::Safe ? "SAFE" : "REVIEW",
                    item.rule_name.c_str(),
                    action_label(item.action),
                    item.path.string().c_str());
        total += item.bytes;
        if (item.action == diskhopper::CleanupActionKind::Trash) {
            trash_bytes += item.bytes;
        } else {
            delete_bytes += item.bytes;
        }
    }
    std::printf("Total cleanable: %s  (Trash %s, Delete %s)\n",
                human(total).c_str(), human(trash_bytes).c_str(),
                human(delete_bytes).c_str());
    return total;
}

void print_clean_session(const diskhopper::CleanupSessionResult& result,
                         const std::filesystem::path& audit_path) {
    std::printf("\nSession result:\n");
    std::printf("  Planned:  %zu\n", result.planned);
    std::printf("  Succeeded: %zu   Failed: %zu\n", result.succeeded, result.failed);
    if (result.bytes_freed > 0) {
        std::printf("  Freed:    %s\n", human(result.bytes_freed).c_str());
    }
    if (result.failed > 0) {
        std::printf("  Not freed: %s\n", human(result.bytes_failed).c_str());
        const size_t shown = std::min<size_t>(result.items.size(), 5);
        size_t printed = 0;
        for (const auto& item : result.items) {
            if (item.success) continue;
            std::printf("    FAIL  %s  (%s)\n",
                        item.path.string().c_str(), item.note.c_str());
            if (++printed >= shown) break;
        }
    }
    if (!audit_path.empty()) {
        std::printf("  Audit log: %s\n", audit_path.string().c_str());
    }
}

bool run_clean_command(const ParsedArgs& args) {
    if (!args.opts.clean_safe && !args.opts.clean_review) {
        std::fprintf(stderr, "error: select --safe and/or --review\n");
        usage();
        return false;
    }

    const std::filesystem::path home = diskhopper::home_directory();
    diskhopper::Classifier classifier(home,
                                      diskhopper::default_cleanup_rules(),
                                      diskhopper::default_protection_rules());
    diskhopper::Scanner scanner;
    diskhopper::Scanner::Options scan_options;
    scan_options.threads = static_cast<size_t>(args.opts.threads);
    diskhopper::ScanResult scan_result = scanner.scan(args.opts.root, scan_options);
    if (!scan_result.tree) {
        std::fprintf(stderr, "error: unable to scan '%s'\n", args.opts.root.c_str());
        return false;
    }
    classifier.apply(*scan_result.tree);

    std::vector<diskhopper::CleanupItem> items;
    collect_clean_items(*scan_result.tree, false, args.opts.clean_safe,
                        args.opts.clean_review, args.opts.force, items);
    std::sort(items.begin(), items.end(),
              [](const diskhopper::CleanupItem& a, const diskhopper::CleanupItem& b) {
                  return a.bytes > b.bytes;
              });
    if (items.size() > static_cast<size_t>(args.opts.top_n)) {
        items.resize(static_cast<size_t>(args.opts.top_n));
    }

    if (items.empty()) {
        if (args.opts.json) {
            std::printf("{\"schema_version\":1,\"action\":\"clean\",\"dry_run\":%s,"
                        "\"planned\":0,\"succeeded\":0,\"failed\":0,"
                        "\"bytes_freed\":0,\"bytes_failed\":0,"
                        "\"items\":[],\"note\":\"nothing_cleanable\"}\n",
                        args.opts.dry_run ? "true" : "false");
        } else if (!args.opts.quiet) {
            std::printf("Nothing is cleanable under '%s' with the selected rules.\n",
                        scan_result.root.string().c_str());
        }
        return true;
    }

    if (!args.opts.quiet && !args.opts.json) {
        std::printf("Plan for %s:\n", scan_result.root.string().c_str());
        print_clean_plan(items);
    }

    const bool has_delete = std::any_of(
        items.begin(), items.end(), [](const diskhopper::CleanupItem& item) {
            return item.action == diskhopper::CleanupActionKind::Delete;
        });

    if (args.opts.dry_run) {
        if (args.opts.json) {
            diskhopper::CleanupSessionResult dr;
            dr.planned = items.size();
            dr.succeeded = 0;
            dr.failed = 0;
            dr.bytes_freed = 0;
            dr.bytes_failed = 0;
            dr.items.clear();
            for (const auto& it : items) {
                diskhopper::CleanupItemResult ir;
                ir.path = it.path;
                ir.rule_id = it.rule_id;
                ir.bytes = it.bytes;
                ir.action = it.action;
                ir.success = false;
                ir.note = "dry-run";
                dr.items.push_back(ir);
            }
            print_clean_session_json(dr, true);
            std::printf("\n");
        } else if (!args.opts.quiet) {
            std::printf("\nNo files were modified. (dry run)\n");
        }
        return true;
    }
    if (has_delete && !args.opts.force) {
        const char* msg = "SAFE items require --force for permanent deletion";
        if (args.opts.json) {
            print_clean_refusal_json("force_required", msg, &items);
            std::printf("\n");
        } else if (!args.opts.quiet) {
            std::printf("\nNo files were modified. %s.\n", msg);
        } else {
            std::fprintf(stderr, "error: %s\n", msg);
        }
        return false;
    }
    if (has_delete && !diskhopper::time_machine_available()) {
        const char* msg = "Time Machine has no backup destination; refusing permanent deletion";
        if (args.opts.json) {
            print_clean_refusal_json("time_machine_required", msg, &items);
            std::printf("\n");
        } else if (!args.opts.quiet) {
            std::printf("\nRefusing permanent deletion: Time Machine has no backup destination.\n");
            std::printf("No files were modified. Add a Time Machine backup, or drop --force.\n");
        } else {
            std::fprintf(stderr, "error: %s\n", msg);
        }
        return false;
    }
    if (!args.opts.yes) {
        const char* msg = "confirmation required; rerun with --yes to execute";
        if (args.opts.json) {
            print_clean_refusal_json("confirmation_required", msg, &items);
            std::printf("\n");
        } else if (!args.opts.quiet) {
            std::printf("\nNo files were modified. Add --yes to execute.\n");
        } else {
            std::fprintf(stderr, "error: %s\n", msg);
        }
        return false;
    }

    diskhopper::Cleaner::Options options;
    options.allow_permanent = args.opts.force;
    options.protection_check = [&](const std::filesystem::path& path) {
        return !classifier.is_protected(path);
    };
    options.permanent_gate = [] { return diskhopper::time_machine_available(); };
    options.trash_fn = diskhopper::move_to_trash;
    options.audit_path = args.opts.audit_path;

    diskhopper::CleanupSessionResult result =
        diskhopper::Cleaner::run(items, options);
    if (args.opts.json) {
        print_clean_session_json(result);
        std::printf("\n");
    } else if (!args.opts.quiet) {
        print_clean_session(result, options.audit_path);
    }
    return result.failed == 0;
}


void print_report_json(const diskhopper::ScanResult& scan_result,
                        const diskhopper::Report& report) {
    std::printf("{");
    std::printf("\"schema_version\":1,\"action\":\"report\",");
    std::printf("\"root\":\"%s\",", json_escape(scan_result.root.string()).c_str());
    std::printf("\"allocated\":%llu,\"files\":%llu,\"dirs\":%llu,\"symlinks\":%llu,\"errors\":%llu,",
                static_cast<unsigned long long>(scan_result.allocated),
                static_cast<unsigned long long>(scan_result.stats.file_count),
                static_cast<unsigned long long>(scan_result.stats.dir_count),
                static_cast<unsigned long long>(scan_result.stats.symlink_count),
                static_cast<unsigned long long>(scan_result.stats.errors));
    std::printf("\"safe_bytes\":%llu,\"review_bytes\":%llu,\"protected_bytes\":%llu,",
                static_cast<unsigned long long>(report.safe_bytes),
                static_cast<unsigned long long>(report.review_bytes),
                static_cast<unsigned long long>(report.protected_bytes));
    std::printf("\"safe\":[");
    bool first = true;
    for (const auto& [id, total] : sorted_totals(report.safe)) {
        if (total.bytes == 0) continue;
        if (!first) std::printf(",");
        first = false;
        std::printf("{\"id\":\"%s\",\"name\":\"%s\",\"bytes\":%llu,\"level\":\"safe\"}",
                    json_escape(id).c_str(), json_escape(total.name).c_str(),
                    static_cast<unsigned long long>(total.bytes));
    }
    std::printf("],\"review\":[");
    first = true;
    for (const auto& [id, total] : sorted_totals(report.review)) {
        if (total.bytes == 0) continue;
        if (!first) std::printf(",");
        first = false;
        std::printf("{\"id\":\"%s\",\"name\":\"%s\",\"bytes\":%llu,\"level\":\"review\"}",
                    json_escape(id).c_str(), json_escape(total.name).c_str(),
                    static_cast<unsigned long long>(total.bytes));
    }
    std::printf("],\"protected\":[");
    first = true;
    for (const auto& [id, total] : sorted_totals(report.protected_roots)) {
        if (total.bytes == 0) continue;
        if (!first) std::printf(",");
        first = false;
        std::printf("{\"id\":\"%s\",\"name\":\"%s\",\"bytes\":%llu,\"level\":\"protected\"}",
                    json_escape(id).c_str(), json_escape(total.name).c_str(),
                    static_cast<unsigned long long>(total.bytes));
    }
    std::printf("]}");
}

void print_clean_refusal_json(const std::string& code, const std::string& message,
                              const std::vector<diskhopper::CleanupItem>* items) {
    std::printf("{");
    std::printf("\"schema_version\":1,\"action\":\"clean\",\"dry_run\":false,");
    std::printf("\"error\":true,\"code\":\"%s\",\"message\":\"%s\"",
                json_escape(code).c_str(), json_escape(message).c_str());
    if (items != nullptr) {
        uint64_t total = 0;
        for (const auto& item : *items) total += item.bytes;
        std::printf(",\"planned\":%zu,\"planned_bytes\":%llu",
                    items->size(), static_cast<unsigned long long>(total));
    }
    std::printf("}");
}

void print_clean_session_json(const diskhopper::CleanupSessionResult& result,
                            bool dry_run) {
    std::printf("{");
    std::printf("\"schema_version\":1,\"action\":\"clean\",\"dry_run\":%s,",
                dry_run ? "true" : "false");
    std::printf("\"planned\":%zu,\"succeeded\":%zu,\"failed\":%zu,",
                result.planned, result.succeeded, result.failed);
    std::printf("\"bytes_freed\":%llu,\"bytes_failed\":%llu,",
                static_cast<unsigned long long>(result.bytes_freed),
                static_cast<unsigned long long>(result.bytes_failed));
    std::printf("\"items\":[");
    bool first = true;
    for (const auto& item : result.items) {
        if (!first) std::printf(",");
        first = false;
        std::printf("{\"path\":\"%s\",\"rule_id\":\"%s\",\"bytes\":%llu,"
                    "\"action\":\"%s\",\"success\":%s,\"note\":\"%s\"}",
                    json_escape(item.path.string()).c_str(),
                    json_escape(item.rule_id).c_str(),
                    static_cast<unsigned long long>(item.bytes),
                    item.action == diskhopper::CleanupActionKind::Trash ? "trash" : "delete",
                    item.success ? "true" : "false",
                    json_escape(item.note).c_str());
    }
    std::printf("]}");
}

std::string json_string_array(const std::vector<std::string>& items) {
    std::string out = "[";
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out += ",";
        out += "\"" + json_escape(items[i]) + "\"";
    }
    out += "]";
    return out;
}

std::string json_command_matrix(
    const std::vector<std::vector<std::string>>& commands) {
    std::string out = "[";
    for (size_t i = 0; i < commands.size(); ++i) {
        if (i > 0) out += ",";
        out += json_string_array(commands[i]);
    }
    out += "]";
    return out;
}

std::string human_interval(uint64_t seconds) {
    std::string suffix;
    if (seconds > 0 && seconds % 86400 == 0) {
        suffix = " (" + std::to_string(seconds / 86400) + "d)";
    } else if (seconds > 0 && seconds % 3600 == 0) {
        suffix = " (" + std::to_string(seconds / 3600) + "h)";
    } else if (seconds > 0 && seconds % 60 == 0) {
        suffix = " (" + std::to_string(seconds / 60) + "m)";
    }
    return std::to_string(seconds) + "s" + suffix;
}

std::string join_plain(const std::vector<std::string>& parts) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) out += " ";
        out += parts[i];
    }
    return out;
}

bool vector_has(const std::vector<std::string>& values, const std::string& needle) {
    return std::find(values.begin(), values.end(), needle) != values.end();
}

std::string read_text_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

int schedule_invalid(const Options& opts, const std::string& message) {
    if (opts.json) {
        std::printf("{\"schema_version\":1,\"action\":\"schedule\",\"error\":true,\"code\":\"invalid_argument\",\"message\":\"%s\"}\n",
                    json_escape(message).c_str());
    } else {
        std::fprintf(stderr, "error: %s\n", message.c_str());
    }
    return 2;
}

int schedule_runtime_error(const Options& opts, const std::string& action,
                           const std::string& code, const std::string& message) {
    if (opts.json) {
        std::printf("{\"schema_version\":1,\"action\":\"%s\",\"applied\":false,\"error\":true,\"code\":\"%s\","
                    "\"message\":\"%s\"}\n",
                    json_escape(action).c_str(), json_escape(code).c_str(),
                    json_escape(message).c_str());
    } else {
        std::fprintf(stderr, "error: %s\n", message.c_str());
    }
    return 1;
}

void print_schedule_plan_human(const diskhopper::ScheduleSpec& spec,
                               const diskhopper::SchedulePaths& paths,
                               const diskhopper::ScheduleActionResult& plan) {
    std::printf("Scheduled cleanup: %s\n", spec.label.c_str());
    std::printf("  Plist:        %s\n", plan.plist_path.string().c_str());
    std::printf("  Target:       %s\n", spec.target.string().c_str());
    std::printf("  Interval:     every %s\n", human_interval(spec.interval_seconds).c_str());
    std::printf("  Run at load:  %s\n", spec.run_at_load ? "yes" : "no");
    std::printf("  Categories:   %s%s\n",
                spec.clean_review ? "REVIEW" : "",
                spec.clean_safe ? (spec.clean_review ? " + SAFE" : "SAFE") : "");
    std::printf("  Max items:    %d per run\n", spec.top_n);
    std::printf("  Mode:         %s\n",
                spec.force ? "SAFE permanent delete (Time Machine gated); REVIEW -> Trash"
                           : "Move to Trash only (recoverable from Finder)");
    std::printf("  Audit log:    %s\n", spec.audit_path.string().c_str());
    std::printf("  Stdout log:   %s\n", spec.stdout_path.string().c_str());
    std::printf("  Stderr log:   %s\n", spec.stderr_path.string().c_str());
    std::printf("  Command:      %s\n",
                join_plain(diskhopper::schedule_program_arguments(spec)).c_str());
    std::printf("  LaunchAgents domain: gui/%u\n", paths.uid);
}

int run_schedule_command(const ParsedArgs& args, const char* argv0) {
    namespace fs = std::filesystem;
    const Options& opts = args.opts;
    const std::string& sub = opts.schedule_sub;
    if (sub != "install" && sub != "uninstall" && sub != "status") {
        return schedule_invalid(opts, "schedule requires a subcommand: install, uninstall, or status");
    }

    const fs::path home = diskhopper::home_directory();
    diskhopper::SchedulePaths paths = diskhopper::default_schedule_paths();
    if (!opts.agents_dir.empty()) {
        fs::path dir = diskhopper::expand_home(opts.agents_dir, home);
        std::error_code ec;
        paths.agents_dir = fs::absolute(dir, ec);
        if (ec) paths.agents_dir = dir;
    }

    const std::string& label = opts.label;
    if (!diskhopper::valid_schedule_label(label)) {
        return schedule_invalid(opts, "invalid --label '" + label +
            "' (letters, digits, '.', '-'; must start with alphanumeric, no '..')");
    }

    const std::string service_target = "gui/" + std::to_string(paths.uid) + "/" + label;
    const fs::path plist_path = diskhopper::schedule_plist_path(paths, label);
    const bool want_apply = opts.yes && !opts.dry_run;

#if defined(__APPLE__) || defined(__linux__)
    if (want_apply && ::geteuid() == 0) {
        return schedule_runtime_error(opts, sub, "root_not_allowed",
            "refusing to manage a per-user LaunchAgent as root; run as your normal user without sudo");
    }
#endif

    if (sub == "status") {
        const diskhopper::LaunchdStatus st = diskhopper::query_schedule(label, paths);
        diskhopper::ParsedSchedulePlist parsed;
        if (st.plist_exists) {
            parsed = diskhopper::parse_schedule_plist(read_text_file(plist_path));
        }

        std::vector<std::string> warnings;
        if (st.plist_exists && !st.loaded) {
            warnings.push_back("plist exists but job is not loaded in launchd "
                               "(run 'diskhopper schedule install --yes' to reload)");
        }
        if (!parsed.program_arguments.empty()) {
            if (vector_has(parsed.program_arguments, "--force")) {
                warnings.push_back("--force is enabled: SAFE items may be permanently "
                                   "deleted (Time Machine gate still applies at run time)");
            }
            const std::string& binary = parsed.program_arguments.front();
            std::error_code ec;
            if (!binary.empty() && !fs::exists(binary, ec)) {
                warnings.push_back("scheduled binary is missing: " + binary);
            }
            const std::string& last = parsed.program_arguments.back();
            ec.clear();
            if (!last.empty() && last[0] != '-' && !fs::exists(last, ec)) {
                warnings.push_back("target directory no longer exists: " + last);
            }
        }

        if (opts.json) {
            std::string last_exit = "null";
            if (st.has_last_exit_code) last_exit = std::to_string(st.last_exit_code);
            std::printf("{\"schema_version\":1,\"action\":\"status\",\"label\":\"%s\",\"plist_path\":\"%s\","
                        "\"plist_exists\":%s,\"loaded\":%s,\"running\":%s,\"pid\":%lld,"
                        "\"last_exit_code\":%s,\"interval_seconds\":%llu,\"run_at_load\":%s,"
                        "\"program_arguments\":%s,\"stdout_log\":\"%s\",\"stderr_log\":\"%s\","
                        "\"warnings\":%s}\n",
                        json_escape(label).c_str(),
                        json_escape(plist_path.string()).c_str(),
                        st.plist_exists ? "true" : "false",
                        st.loaded ? "true" : "false",
                        st.running ? "true" : "false",
                        static_cast<long long>(st.pid),
                        last_exit.c_str(),
                        static_cast<unsigned long long>(parsed.interval_seconds),
                        parsed.run_at_load ? "true" : "false",
                        json_string_array(parsed.program_arguments).c_str(),
                        json_escape(parsed.stdout_path).c_str(),
                        json_escape(parsed.stderr_path).c_str(),
                        json_string_array(warnings).c_str());
            return 0;
        }

        if (!opts.quiet) {
            std::printf("Schedule status: %s\n", label.c_str());
            std::printf("  Plist:        %s (%s)\n", plist_path.string().c_str(),
                        st.plist_exists ? "present" : "missing");
            if (st.loaded) {
                std::printf("  launchd:      loaded (%s", st.running ? "running" : "not running");
                if (st.running && st.pid > 0) {
                    std::printf(", pid %lld", static_cast<long long>(st.pid));
                }
                std::printf(")\n");
            } else {
                std::printf("  launchd:      not loaded\n");
            }
            if (st.has_last_exit_code) {
                std::printf("  Last exit:    %d\n", st.last_exit_code);
            }
            if (parsed.valid) {
                if (parsed.interval_seconds > 0) {
                    std::printf("  Interval:     every %s\n",
                                human_interval(parsed.interval_seconds).c_str());
                }
                std::printf("  Run at load:  %s\n", parsed.run_at_load ? "yes" : "no");
                std::printf("  Command:      %s\n",
                            join_plain(parsed.program_arguments).c_str());
                if (!parsed.stdout_path.empty()) {
                    std::printf("  Stdout log:   %s\n", parsed.stdout_path.c_str());
                }
                if (!parsed.stderr_path.empty()) {
                    std::printf("  Stderr log:   %s\n", parsed.stderr_path.c_str());
                }
            }
            if (!st.plist_exists && !st.loaded) {
                std::printf("  Not installed. Preview with: diskhopper schedule install --dry-run\n");
            }
            for (const auto& w : warnings) {
                std::printf("  WARNING:      %s\n", w.c_str());
            }
        }
        return 0;
    }

    if (sub == "uninstall") {
        const diskhopper::ScheduleActionResult res =
            diskhopper::uninstall_schedule(label, paths, want_apply);

        if (!want_apply) {
            const bool refused = !opts.dry_run;
            const char* msg = "confirmation required; rerun with --yes to uninstall the schedule";
            if (opts.json) {
                std::printf("{\"action\":\"uninstall\",\"applied\":false,\"dry_run\":true,"
                            "\"label\":\"%s\",\"plist_path\":\"%s\",\"steps\":%s",
                            json_escape(label).c_str(),
                            json_escape(res.plist_path.string()).c_str(),
                            json_string_array(res.steps).c_str());
                if (refused) {
                    std::printf(",\"error\":true,\"code\":\"confirmation_required\","
                                "\"message\":\"%s\"", json_escape(msg).c_str());
                }
                std::printf("}\n");
            } else if (!opts.quiet) {
                for (const auto& step : res.steps) std::printf("  %s\n", step.c_str());
                if (refused) {
                    std::printf("\nNo changes made. Add --yes to unload and remove the schedule.\n");
                } else {
                    std::printf("\nNo changes made (dry run).\n");
                }
            } else if (refused) {
                std::fprintf(stderr, "error: %s\n", msg);
            }
            return refused ? 1 : 0;
        }

        if (opts.json) {
            std::printf("{\"schema_version\":1,\"action\":\"uninstall\",\"applied\":%s,\"ok\":%s,"
                        "\"label\":\"%s\",\"plist_path\":\"%s\",\"changed\":%s,"
                        "\"plist_removed\":%s,\"was_loaded\":%s,\"steps\":%s,\"commands\":%s",
                        res.applied ? "true" : "false", res.ok ? "true" : "false",
                        json_escape(label).c_str(),
                        json_escape(res.plist_path.string()).c_str(),
                        res.changed ? "true" : "false",
                        res.plist_removed ? "true" : "false",
                        res.was_loaded ? "true" : "false",
                        json_string_array(res.steps).c_str(),
                        json_command_matrix(res.commands).c_str());
            if (!res.ok) {
                std::printf(",\"error\":true,\"message\":\"%s\"",
                            json_escape(res.error).c_str());
            }
            std::printf("}\n");
        } else if (res.ok) {
            if (!opts.quiet) {
                if (!res.changed) {
                    std::printf("Schedule '%s' is not installed; nothing to remove.\n",
                                label.c_str());
                } else {
                    std::printf("Uninstalled schedule '%s' (unloaded: %s, plist removed: %s).\n",
                                label.c_str(),
                                res.was_loaded ? "yes" : "no",
                                res.plist_removed ? "yes" : "no");
                }
                std::printf("  Log and audit files were kept in place.\n");
            }
        } else {
            std::fprintf(stderr, "error: %s\n", res.error.c_str());
        }
        return res.ok ? 0 : 1;
    }

    // sub == "install"
    diskhopper::ScheduleSpec spec;
    spec.label = label;
    spec.interval_seconds = opts.interval_seconds;
    spec.top_n = opts.top_n;
    spec.clean_safe = opts.clean_safe;
    spec.clean_review = opts.clean_review || !opts.clean_safe;
    spec.force = opts.force;
    spec.run_at_load = opts.run_at_load;

    {
        std::error_code ec;
        fs::path prog = opts.binary_path.empty()
                            ? fs::path(diskhopper::current_executable_path(argv0))
                            : diskhopper::expand_home(opts.binary_path, home);
        prog = fs::absolute(prog, ec);
        fs::path canon_prog = fs::weakly_canonical(prog, ec);
        spec.program = ec ? prog : canon_prog;

        fs::path target = opts.root_given
                              ? diskhopper::expand_home(opts.root, home)
                              : home;
        fs::path abs_target = fs::absolute(target, ec);
        fs::path canon_target = fs::weakly_canonical(abs_target, ec);
        spec.target = ec ? abs_target : canon_target;
    }

    spec.audit_path = opts.audit_path.empty()
                          ? home / ".diskhopper" / "audit.log"
                          : fs::absolute(diskhopper::expand_home(opts.audit_path, home));
    const std::string log_base =
        (label == diskhopper::kDefaultScheduleLabel) ? "diskhopper-auto" : label;
    spec.stdout_path = home / "Library" / "Logs" / (log_base + ".log");
    spec.stderr_path = home / "Library" / "Logs" / (log_base + ".err");

    std::string spec_error;
    if (!diskhopper::validate_schedule_spec(spec, spec_error)) {
        return schedule_invalid(opts, spec_error);
    }

    std::error_code exists_ec;
    if (!fs::is_regular_file(spec.program, exists_ec) ||
        ::access(spec.program.c_str(), X_OK) != 0) {
        return schedule_runtime_error(opts, "install", "binary_not_found",
            "diskhopper binary is missing or not executable at " + spec.program.string() +
            " (use --binary to point at a stable installed binary)");
    }
    exists_ec.clear();
    if (!fs::is_directory(spec.target, exists_ec)) {
        return schedule_runtime_error(opts, "install", "target_not_found",
            "target directory does not exist: " + spec.target.string());
    }

    const diskhopper::ScheduleActionResult plan =
        diskhopper::install_schedule(spec, paths, false);

    const bool tm_blocked = spec.force && !opts.dry_run &&
                            !diskhopper::time_machine_available();
    const char* tm_msg =
        "Time Machine has no backup destination; refusing to schedule permanent deletion";
    const bool needs_confirm = !want_apply && !opts.dry_run;
    const char* confirm_msg =
        "confirmation required; rerun with --yes to install (or --dry-run to preview and exit 0)";

    if (!want_apply) {
        if (opts.json) {
            std::printf("{\"schema_version\":1,\"action\":\"install\",\"applied\":false,\"dry_run\":true,"
                        "\"label\":\"%s\",\"plist_path\":\"%s\","
                        "\"interval_seconds\":%u,\"top\":%d,\"review\":%s,\"safe\":%s,"
                        "\"force\":%s,\"run_at_load\":%s,\"target\":\"%s\",\"audit\":\"%s\","
                        "\"stdout_log\":\"%s\",\"stderr_log\":\"%s\","
                        "\"program_arguments\":%s,\"steps\":%s,\"plist_xml\":\"%s\"",
                        json_escape(label).c_str(),
                        json_escape(plan.plist_path.string()).c_str(),
                        spec.interval_seconds, spec.top_n,
                        spec.clean_review ? "true" : "false",
                        spec.clean_safe ? "true" : "false",
                        spec.force ? "true" : "false",
                        spec.run_at_load ? "true" : "false",
                        json_escape(spec.target.string()).c_str(),
                        json_escape(spec.audit_path.string()).c_str(),
                        json_escape(spec.stdout_path.string()).c_str(),
                        json_escape(spec.stderr_path.string()).c_str(),
                        json_string_array(diskhopper::schedule_program_arguments(spec)).c_str(),
                        json_string_array(plan.steps).c_str(),
                        json_escape(plan.plist_text).c_str());
            if (tm_blocked) {
                std::printf(",\"error\":true,\"code\":\"time_machine_required\",\"message\":\"%s\"",
                            json_escape(tm_msg).c_str());
            } else if (needs_confirm) {
                std::printf(",\"error\":true,\"code\":\"confirmation_required\",\"message\":\"%s\"",
                            json_escape(confirm_msg).c_str());
            }
            std::printf("}\n");
        } else if (!opts.quiet) {
            print_schedule_plan_human(spec, paths, plan);
            if (tm_blocked) {
                std::printf("\nRefusing permanent deletion: Time Machine has no backup destination.\n");
            } else if (needs_confirm) {
                std::printf("\nPreview only: no files were written and nothing was loaded.\n");
                std::printf("Rerun with --yes to install, or --dry-run to exit with code 0.\n");
            } else {
                std::printf("\nDry run: no files were written and nothing was loaded.\n");
            }
            if (!spec.force) {
                std::printf("Safety: scheduled run only moves items to Trash (recoverable).\n");
            }
        } else {
            if (tm_blocked) std::fprintf(stderr, "error: %s\n", tm_msg);
            else if (needs_confirm) std::fprintf(stderr, "error: %s\n", confirm_msg);
        }
        return (tm_blocked || needs_confirm) ? 1 : 0;
    }

    if (tm_blocked) {
        return schedule_runtime_error(opts, "install", "time_machine_required", tm_msg);
    }

    const diskhopper::ScheduleActionResult res =
        diskhopper::install_schedule(spec, paths, true);
    if (opts.json) {
        std::printf("{\"schema_version\":1,\"action\":\"install\",\"applied\":%s,\"ok\":%s,\"label\":\"%s\","
                    "\"plist_path\":\"%s\",\"plist_written\":%s,\"was_loaded\":%s,"
                    "\"interval_seconds\":%u,\"program_arguments\":%s,\"steps\":%s,"
                    "\"commands\":%s",
                    res.applied ? "true" : "false", res.ok ? "true" : "false",
                    json_escape(label).c_str(),
                    json_escape(res.plist_path.string()).c_str(),
                    res.plist_written ? "true" : "false",
                    res.was_loaded ? "true" : "false",
                    spec.interval_seconds,
                    json_string_array(diskhopper::schedule_program_arguments(spec)).c_str(),
                    json_string_array(res.steps).c_str(),
                    json_command_matrix(res.commands).c_str());
        if (!res.ok) {
            std::printf(",\"error\":true,\"message\":\"%s\"",
                        json_escape(res.error).c_str());
        }
        std::printf("}\n");
    } else if (res.ok) {
        if (!opts.quiet) {
            std::printf("Installed scheduled cleanup '%s' and loaded it into launchd.\n",
                        label.c_str());
            std::printf("  Plist:     %s\n", res.plist_path.string().c_str());
            std::printf("  Interval:  every %s\n", human_interval(spec.interval_seconds).c_str());
            std::printf("  Audit log: %s\n", spec.audit_path.string().c_str());
            std::printf("It was NOT run immediately.\n");
            std::printf("  Run now:   launchctl kickstart -k %s\n", service_target.c_str());
            std::printf("  Status:    diskhopper schedule status");
            if (label != diskhopper::kDefaultScheduleLabel) {
                std::printf(" --label %s", label.c_str());
            }
            std::printf("\n");
        }
    } else {
        std::fprintf(stderr, "error: %s\n", res.error.c_str());
    }
    return res.ok ? 0 : 1;
}

}

int main(int argc, char** argv) {
    ParsedArgs args = parse_args(argc, argv);
    if (!args.ok) return 2;
    if (args.opts.help) {
        usage();
        return 0;
    }
    if (args.opts.version) {
        std::printf("diskhopper %s\n", kVersion);
        return 0;
    }
    if (args.command != "scan" && args.command != "report" && args.command != "explain" &&
        args.command != "clean" && args.command != "schedule") {
        if (args.command.empty()) {
            std::fprintf(stderr, "error: no command given\n\n");
        } else {
            std::fprintf(stderr, "error: unknown command '%s'\n", args.command.c_str());
        }
        usage();
        return 1;
    }

    if (args.command == "schedule") {
        return run_schedule_command(args, argv[0]);
    }

    std::error_code ec;
    if (!std::filesystem::exists(args.opts.root, ec)) {
        std::fprintf(stderr, "error: path does not exist: %s\n", args.opts.root.c_str());
        return 1;
    }

    if (args.command == "clean") {
        return run_clean_command(args) ? 0 : 1;
    }

    diskhopper::Scanner scanner;
    const auto start = std::chrono::steady_clock::now();
    diskhopper::Scanner::Options scan_options;
    scan_options.threads = static_cast<size_t>(args.opts.threads);
    std::atomic<uint64_t> progress_files{0};
    std::atomic<uint64_t> progress_bytes{0};
    std::atomic<uint64_t> progress_dirs{0};
    auto last_progress = std::chrono::steady_clock::now();
    std::mutex progress_mu;
    auto on_file = [&](const diskhopper::FileEntry& entry) {
        progress_files.fetch_add(1, std::memory_order_relaxed);
        progress_bytes.fetch_add(entry.allocated, std::memory_order_relaxed);
        if (args.opts.json || args.opts.quiet) return;
        auto now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(progress_mu);
        if (now - last_progress < std::chrono::milliseconds(250)) return;
        last_progress = now;
        const double secs = std::chrono::duration<double>(now - start).count();
        const uint64_t f = progress_files.load(std::memory_order_relaxed);
        const uint64_t b = progress_bytes.load(std::memory_order_relaxed);
        std::fprintf(stderr, "\rScanning... %llu files, %s allocated (%.1fs)   ",
                     static_cast<unsigned long long>(f), human(b).c_str(), secs);
        std::fflush(stderr);
    };
    diskhopper::ScanResult result = scanner.scan(args.opts.root, scan_options, on_file);
    const auto end = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(end - start).count();
    if (!args.opts.json && !args.opts.quiet) {
        std::fprintf(stderr, "\r%-78s\r", "");
        std::fflush(stderr);
    }

    if (!result.tree) {
        std::fprintf(stderr, "error: unable to scan '%s'\n", args.opts.root.c_str());
        return 1;
    }

    if (args.command == "report") {
        const std::filesystem::path home = diskhopper::home_directory();
        diskhopper::Classifier classifier(home,
                                          diskhopper::default_cleanup_rules(),
                                          diskhopper::default_protection_rules());
        classifier.apply(*result.tree);
        diskhopper::Report report =
            classifier.summarize(*result.tree, static_cast<size_t>(args.opts.top_n));
        if (args.opts.json) {
            print_report_json(result, report);
            std::printf("\n");
            return 0;
        }
        if (!args.opts.quiet) {
            print_report(result, report, diskhopper::default_protection_rules());
        }
        return 0;
    }

    if (args.command == "explain") {
        const std::filesystem::path home = diskhopper::home_directory();
        diskhopper::Classifier classifier(home,
                                          diskhopper::default_cleanup_rules(),
                                          diskhopper::default_protection_rules());
        classifier.apply(*result.tree);
        if (!args.opts.quiet) {
            print_explain(result, classifier, args.opts.top_n);
        }
        return 0;
    }

    if (args.opts.json) {
        std::printf("{\"schema_version\":1,\"action\":\"scan\",\"root\":\"%s\",\"apparent\":%llu,\"allocated\":%llu,"
                    "\"files\":%llu,\"dirs\":%llu,\"symlinks\":%llu,\"errors\":%llu,\"seconds\":%.6f,\"tree\":",
                    json_escape(result.root.string()).c_str(),
                    static_cast<unsigned long long>(result.apparent),
                    static_cast<unsigned long long>(result.allocated),
                    static_cast<unsigned long long>(result.stats.file_count),
                    static_cast<unsigned long long>(result.stats.dir_count),
                    static_cast<unsigned long long>(result.stats.symlink_count),
                    static_cast<unsigned long long>(result.stats.errors),
                    seconds);
        print_json(*result.tree, args.opts.max_depth);
        std::printf("}\n");
        return 0;
    }

    if (!args.opts.quiet) {
        print_summary(result, seconds);
        std::printf("\n");
        print_tree(*result.tree, 0, args.opts.max_depth);
    }
    return 0;
}