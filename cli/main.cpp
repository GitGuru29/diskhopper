#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <unistd.h>
#endif

#include "diskhopper/classifier/Classifier.hpp"
#include "diskhopper/cleaner/Cleaner.hpp"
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
};

struct ParsedArgs {
    std::string command;
    Options opts;
    bool ok = true;
};

void print_report_json(const diskhopper::ScanResult& scan_result,
                        const diskhopper::Report& report);
void print_clean_session_json(const diskhopper::CleanupSessionResult& result);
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
        "\n"
        "Commands:\n"
        "  scan         Scan a directory tree and report sizes\n"
        "  report       Classify storage as SAFE / REVIEW / PROTECTED\n"
        "  explain      Break down why a path uses its space\n"
        "  clean        Remove caches; REVIEW goes to Trash, SAFE only with --force\n"
        "\n"
        "Options:\n"
        "  --depth N    Max tree depth to print (default 2)\n"
        "  --top N      Top entries to list (default 10)\n"
        "  --threads N  Scanner worker threads (default: CPU count)\n"
        "  --json       Emit machine-readable JSON (scan/report/clean)\n"
        "  --quiet, -q  Suppress human-readable output (errors go to stderr)\n"
        "  --safe       Include SAFE items in a clean plan\n"
        "  --review     Include REVIEW items in a clean plan\n"
        "  --force      Permanently delete SAFE items (requires Time Machine)\n"
        "  --dry-run    Show the plan without changing anything\n"
        "  --audit FILE Append a session audit log to FILE\n"
        "  --yes        Execute the plan (required to make changes)\n"
        "  --help       Show this help\n"
        "  --version    Show version\n",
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

ParsedArgs parse_args(int argc, char** argv) {
    ParsedArgs out;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "scan" || arg == "report" || arg == "explain" || arg == "clean") {
            out.command = arg;
        } else if (arg == "--depth") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: --depth requires a value\n");
                out.ok = false;
                return out;
            }
            out.opts.max_depth = std::atoi(argv[++i]);
        } else if (arg == "--top") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: --top requires a value\n");
                out.ok = false;
                return out;
            }
            out.opts.top_n = std::atoi(argv[++i]);
        } else if (arg == "--threads") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: --threads requires a value\n");
                out.ok = false;
                return out;
            }
            out.opts.threads = std::atoi(argv[++i]);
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
            out.opts.root = arg;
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
    for (char c : input) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                out += c;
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
            std::printf("{\"planned\":0,\"succeeded\":0,\"failed\":0,"
                        "\"bytes_freed\":0,\"bytes_failed\":0,"
                        "\"items\":[],\"note\":\"nothing_cleanable\"}\n");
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
            print_clean_session_json(dr);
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
    return true;
}


void print_report_json(const diskhopper::ScanResult& scan_result,
                        const diskhopper::Report& report) {
    std::printf("{");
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

void print_clean_session_json(const diskhopper::CleanupSessionResult& result) {
    std::printf("{");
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
        args.command != "clean") {
        if (args.command.empty()) {
            std::fprintf(stderr, "error: no command given\n\n");
        } else {
            std::fprintf(stderr, "error: unknown command '%s'\n", args.command.c_str());
        }
        usage();
        return 1;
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
    diskhopper::ScanResult result = scanner.scan(args.opts.root, scan_options);
    const auto end = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(end - start).count();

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
        print_json(*result.tree, args.opts.max_depth);
        std::printf("\n");
        return 0;
    }

    if (!args.opts.quiet) {
        print_summary(result, seconds);
        std::printf("\n");
        print_tree(*result.tree, 0, args.opts.max_depth);
    }
    return 0;
}