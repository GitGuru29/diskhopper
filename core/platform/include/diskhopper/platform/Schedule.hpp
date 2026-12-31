#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace diskhopper {

inline constexpr const char* kDefaultScheduleLabel = "com.diskhopper.auto";
inline constexpr uint32_t kDefaultScheduleInterval = 86400;  // 24 hours
inline constexpr uint32_t kMinScheduleInterval = 300;        // 5 minute floor

struct CommandResult {
    int exit_code = -1;  // -1 when the process could not be spawned
    std::string output;  // combined stdout and stderr
};

using CommandRunner =
    std::function<CommandResult(const std::vector<std::string>& args)>;

struct ScheduleSpec {
    std::string label = kDefaultScheduleLabel;
    std::filesystem::path program;               // absolute path to diskhopper binary
    std::filesystem::path target;                // absolute path to clean
    uint32_t interval_seconds = kDefaultScheduleInterval;
    int top_n = 10;
    bool clean_review = true;
    bool clean_safe = false;
    bool force = false;                          // permanent SAFE (Time Machine gated)
    bool run_at_load = false;
    std::filesystem::path audit_path;
    std::filesystem::path stdout_path;
    std::filesystem::path stderr_path;
};

struct SchedulePaths {
    std::filesystem::path home;
    std::filesystem::path agents_dir;            // default home/Library/LaunchAgents
    uint32_t uid = 0;
};

SchedulePaths default_schedule_paths();
std::filesystem::path schedule_plist_path(const SchedulePaths& paths,
                                          const std::string& label);

std::string current_executable_path(const char* argv0 = nullptr);

// Runs a program directly via fork/execvp (never through a shell).
CommandResult run_process(const std::vector<std::string>& args);

// Reverse-DNS style label restricted to [A-Za-z0-9.-], starting with alnum,
// with no ".." sequences so it can never escape ~/Library/LaunchAgents.
bool valid_schedule_label(const std::string& label);

// Parses plain seconds or suffixed values like "45s", "30m", "12h", "7d".
// Returns false on empty input, signs, decimals, unknown suffixes, or overflow.
bool parse_interval_seconds(const std::string& text, uint32_t& out_seconds);

std::string xml_escape(const std::string& text);
std::string xml_unescape(const std::string& text);

std::vector<std::string> schedule_program_arguments(const ScheduleSpec& spec);
std::string render_schedule_plist(const ScheduleSpec& spec);

struct ParsedSchedulePlist {
    bool valid = false;
    std::string label;
    std::vector<std::string> program_arguments;
    uint64_t interval_seconds = 0;
    bool run_at_load = false;
    std::string stdout_path;
    std::string stderr_path;
};

ParsedSchedulePlist parse_schedule_plist(const std::string& xml_text);

// Pure validation of a ScheduleSpec (paths must be absolute, interval >= floor,
// top_n > 0, at least one category, --force only with clean_safe).
bool validate_schedule_spec(const ScheduleSpec& spec, std::string& error);

struct LaunchdStatus {
    bool plist_exists = false;
    bool loaded = false;
    bool running = false;
    long long pid = 0;
    bool has_last_exit_code = false;
    int last_exit_code = 0;
    std::string state;
};

LaunchdStatus query_schedule(const std::string& label,
                             const SchedulePaths& paths,
                             const CommandRunner& runner = run_process);

struct ScheduleActionResult {
    bool ok = false;
    bool applied = false;       // false for dry-run plans
    bool changed = false;
    bool plist_written = false;
    bool plist_removed = false;
    bool was_loaded = false;
    std::string error;
    std::string plist_text;     // rendered plist (install only, also on dry-run)
    std::filesystem::path plist_path;
    std::vector<std::string> steps;
    std::vector<std::vector<std::string>> commands;  // launchctl invocations run
};

// When apply=false, performs no filesystem writes and runs no external commands.
ScheduleActionResult install_schedule(const ScheduleSpec& spec,
                                      const SchedulePaths& paths,
                                      bool apply,
                                      const CommandRunner& runner = run_process);

ScheduleActionResult uninstall_schedule(const std::string& label,
                                        const SchedulePaths& paths,
                                        bool apply,
                                        const CommandRunner& runner = run_process);

}  // namespace diskhopper
