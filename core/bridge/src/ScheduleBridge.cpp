#include "diskhopper/bridge/diskhopper.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>

#include "diskhopper/platform/Schedule.hpp"
#include "diskhopper/platform/Trash.hpp"
#include "diskhopper/platform/UserPaths.hpp"

namespace fs = std::filesystem;

namespace {

std::string non_null(const char* s) {
    return s != nullptr ? std::string(s) : std::string();
}

std::string cached_bundled_cli() {
    const std::string exe = diskhopper::current_executable_path(nullptr);
    if (exe.empty()) return {};
    // <App>.app/Contents/MacOS/<Binary> -> <App>.app/Contents/Helpers/diskhopper
    const fs::path macos_dir = fs::path(exe).parent_path();
    if (macos_dir.filename() != "MacOS") return {};
    const fs::path contents_dir = macos_dir.parent_path();
    if (contents_dir.filename() != "Contents") return {};
    const fs::path candidate = contents_dir / "Helpers" / "diskhopper";
    std::error_code ec;
    if (fs::is_regular_file(candidate, ec) &&
        ::access(candidate.c_str(), X_OK) == 0) {
        fs::path canon = fs::weakly_canonical(candidate, ec);
        return (ec ? candidate : canon).string();
    }
    return {};
}

const std::string& bundled_cli_storage() {
    static const std::string value = cached_bundled_cli();
    return value;
}

}  // namespace

struct DhScheduleManagerImpl {
    diskhopper::SchedulePaths paths;
    std::string launchctl_bin;  // empty or "launchctl" -> default runner

    diskhopper::CommandRunner runner() const {
        if (launchctl_bin.empty() || launchctl_bin == "launchctl") {
            return diskhopper::run_process;
        }
        const std::string bin = launchctl_bin;
        return [bin](const std::vector<std::string>& args) {
            std::vector<std::string> rewritten = args;
            if (!rewritten.empty()) rewritten[0] = bin;
            return diskhopper::run_process(rewritten);
        };
    }
};

struct DhScheduleStatusImpl {
    std::string label;
    std::string plist_path;
    bool plist_exists = false;
    bool loaded = false;
    bool running = false;
    long long pid = 0;
    bool has_last_exit_code = false;
    int last_exit_code = 0;
    bool plist_valid = false;
    uint64_t interval_seconds = 0;
    bool run_at_load = false;
    std::string program;
    int top_n = 0;
    bool clean_review = false;
    bool clean_safe = false;
    bool force = false;
    std::string target;
    std::string audit_path;
    std::vector<std::string> warnings;
};

struct DhScheduleResultImpl {
    bool ok = false;
    bool changed = false;
    bool plist_written = false;
    bool plist_removed = false;
    std::string error;
    std::string plist_path;
    std::string plist_xml;
    std::vector<std::string> steps;
};

namespace {

void fill_result(DhScheduleResultImpl& out,
                 const diskhopper::ScheduleActionResult& res) {
    out.ok = res.ok;
    out.changed = res.changed;
    out.plist_written = res.plist_written;
    out.plist_removed = res.plist_removed;
    out.error = res.error;
    out.plist_path = res.plist_path.string();
    out.plist_xml = res.plist_text;
    out.steps = res.steps;
}

}  // namespace

extern "C" {

DhScheduleManager* dh_schedule_manager_create(const char* home_dir,
                                              const char* agents_dir,
                                              const char* launchctl_bin) {
    try {
        auto impl = std::make_unique<DhScheduleManagerImpl>();
        impl->paths = diskhopper::default_schedule_paths();

        const std::string home_arg = non_null(home_dir);
        if (!home_arg.empty()) {
            fs::path expanded = diskhopper::expand_home(home_arg, impl->paths.home);
            std::error_code ec;
            fs::path abs = fs::absolute(expanded, ec);
            impl->paths.home = ec ? expanded : abs;
        }
        impl->paths.agents_dir = impl->paths.home / "Library" / "LaunchAgents";

        const std::string agents_arg = non_null(agents_dir);
        if (!agents_arg.empty()) {
            fs::path expanded =
                diskhopper::expand_home(agents_arg, impl->paths.home);
            std::error_code ec;
            fs::path abs = fs::absolute(expanded, ec);
            impl->paths.agents_dir = ec ? expanded : abs;
        }
        impl->launchctl_bin = non_null(launchctl_bin);
        return reinterpret_cast<DhScheduleManager*>(impl.release());
    } catch (...) {
        return nullptr;
    }
}

void dh_schedule_manager_destroy(DhScheduleManager* manager) {
    delete reinterpret_cast<DhScheduleManagerImpl*>(manager);
}

DhScheduleStatus* dh_schedule_status(DhScheduleManager* manager,
                                     const char* label) {
    auto out = std::make_unique<DhScheduleStatusImpl>();
    out->label = (label != nullptr && label[0] != '\0')
                     ? non_null(label)
                     : diskhopper::kDefaultScheduleLabel;
    try {
        if (manager == nullptr) {
            out->warnings.push_back("schedule manager unavailable");
            return reinterpret_cast<DhScheduleStatus*>(out.release());
        }
        auto* impl = reinterpret_cast<DhScheduleManagerImpl*>(manager);
        const fs::path plist =
            diskhopper::schedule_plist_path(impl->paths, out->label);
        out->plist_path = plist.string();
        if (!diskhopper::valid_schedule_label(out->label)) {
            out->warnings.push_back("invalid launchd label");
            return reinterpret_cast<DhScheduleStatus*>(out.release());
        }

        const diskhopper::LaunchdStatus st =
            diskhopper::query_schedule(out->label, impl->paths, impl->runner());
        out->plist_exists = st.plist_exists;
        out->loaded = st.loaded;
        out->running = st.running;
        out->pid = st.pid;
        out->has_last_exit_code = st.has_last_exit_code;
        out->last_exit_code = st.last_exit_code;

        diskhopper::ParsedSchedulePlist parsed;
        if (st.plist_exists) {
            std::ifstream in(plist, std::ios::binary);
            std::string xml((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
            parsed = diskhopper::parse_schedule_plist(xml);
        }
        out->plist_valid = parsed.valid;
        if (parsed.valid) {
            out->interval_seconds = parsed.interval_seconds;
            out->run_at_load = parsed.run_at_load;
            const auto& args = parsed.program_arguments;
            if (!args.empty()) out->program = args[0];
            for (size_t i = 1; i < args.size(); ++i) {
                const std::string& a = args[i];
                if (a == "--review") {
                    out->clean_review = true;
                } else if (a == "--safe") {
                    out->clean_safe = true;
                } else if (a == "--force") {
                    out->force = true;
                } else if (a == "--top" && i + 1 < args.size()) {
                    try {
                        out->top_n = std::stoi(args[++i]);
                    } catch (...) {
                        out->top_n = 0;
                    }
                } else if (a == "--audit" && i + 1 < args.size()) {
                    out->audit_path = args[++i];
                } else if (a.rfind("--", 0) != 0) {
                    out->target = a;
                }
            }
        }

        if (st.plist_exists && !st.loaded) {
            out->warnings.push_back(
                "Plist exists but job is not loaded in launchd (use Enable/Update to reload).");
        }
        if (st.plist_exists && !parsed.valid) {
            out->warnings.push_back("Installed plist could not be parsed.");
        }
        if (!parsed.program_arguments.empty()) {
            if (out->force) {
                out->warnings.push_back(
                    "--force is enabled: SAFE items may be permanently deleted (Time Machine gate still applies at run time).");
            }
            std::error_code ec;
            if (!out->program.empty() && !fs::exists(out->program, ec)) {
                out->warnings.push_back("Scheduled binary is missing: " + out->program);
            }
            ec.clear();
            if (!out->target.empty() && !fs::exists(out->target, ec)) {
                out->warnings.push_back("Target folder no longer exists: " + out->target);
            }
        }
    } catch (...) {
        out->warnings.push_back("Failed to query schedule status.");
    }
    return reinterpret_cast<DhScheduleStatus*>(out.release());
}

void dh_schedule_status_destroy(DhScheduleStatus* status) {
    delete reinterpret_cast<DhScheduleStatusImpl*>(status);
}

const char* dh_schedule_status_label(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return impl ? impl->label.c_str() : "";
}
const char* dh_schedule_status_plist_path(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return impl ? impl->plist_path.c_str() : "";
}
int dh_schedule_status_plist_exists(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return (impl && impl->plist_exists) ? 1 : 0;
}
int dh_schedule_status_loaded(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return (impl && impl->loaded) ? 1 : 0;
}
int dh_schedule_status_running(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return (impl && impl->running) ? 1 : 0;
}
long long dh_schedule_status_pid(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return impl ? impl->pid : 0;
}
int dh_schedule_status_has_last_exit_code(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return (impl && impl->has_last_exit_code) ? 1 : 0;
}
int dh_schedule_status_last_exit_code(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return impl ? impl->last_exit_code : 0;
}
int dh_schedule_status_plist_valid(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return (impl && impl->plist_valid) ? 1 : 0;
}
uint64_t dh_schedule_status_interval_seconds(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return impl ? impl->interval_seconds : 0;
}
int dh_schedule_status_run_at_load(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return (impl && impl->run_at_load) ? 1 : 0;
}
const char* dh_schedule_status_program(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return impl ? impl->program.c_str() : "";
}
int dh_schedule_status_top_n(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return impl ? impl->top_n : 0;
}
int dh_schedule_status_clean_review(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return (impl && impl->clean_review) ? 1 : 0;
}
int dh_schedule_status_clean_safe(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return (impl && impl->clean_safe) ? 1 : 0;
}
int dh_schedule_status_force(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return (impl && impl->force) ? 1 : 0;
}
const char* dh_schedule_status_target(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return impl ? impl->target.c_str() : "";
}
const char* dh_schedule_status_audit_path(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return impl ? impl->audit_path.c_str() : "";
}
size_t dh_schedule_status_warnings_count(const DhScheduleStatus* s) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    return impl ? impl->warnings.size() : 0;
}
const char* dh_schedule_status_warning(const DhScheduleStatus* s, size_t index) {
    auto* impl = reinterpret_cast<const DhScheduleStatusImpl*>(s);
    if (!impl || index >= impl->warnings.size()) return "";
    return impl->warnings[index].c_str();
}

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
                                      int apply) {
    auto out = std::make_unique<DhScheduleResultImpl>();
    try {
        if (manager == nullptr) {
            out->error = "schedule manager unavailable";
            return reinterpret_cast<DhScheduleResult*>(out.release());
        }
        auto* impl = reinterpret_cast<DhScheduleManagerImpl*>(manager);
        const bool do_apply = (apply != 0);

        if (do_apply && ::geteuid() == 0) {
            out->error =
                "refusing to manage a per-user LaunchAgent as root; run as your normal user";
            return reinterpret_cast<DhScheduleResult*>(out.release());
        }

        diskhopper::ScheduleSpec spec;
        spec.label = non_null(label);
        if (spec.label.empty()) spec.label = diskhopper::kDefaultScheduleLabel;
        spec.interval_seconds = interval_seconds;
        spec.top_n = top_n;
        spec.clean_review = (clean_review != 0);
        spec.clean_safe = (clean_safe != 0);
        spec.force = (force != 0);
        spec.run_at_load = (run_at_load != 0);

        const std::string bin_arg = non_null(binary_path);
        if (bin_arg.empty()) {
            out->error = "diskhopper binary path is empty (bundled CLI unavailable)";
            return reinterpret_cast<DhScheduleResult*>(out.release());
        }
        fs::path bin_path = diskhopper::expand_home(bin_arg, impl->paths.home);
        std::error_code ec;
        fs::path bin_abs = fs::absolute(bin_path, ec);
        if (ec) bin_abs = bin_path;
        ec.clear();
        fs::path bin_canon = fs::weakly_canonical(bin_abs, ec);
        spec.program = ec ? bin_abs : bin_canon;

        std::error_code check_ec;
        if (!fs::is_regular_file(spec.program, check_ec) ||
            ::access(spec.program.c_str(), X_OK) != 0) {
            out->error = "diskhopper binary is missing or not executable at " +
                         spec.program.string();
            return reinterpret_cast<DhScheduleResult*>(out.release());
        }

        fs::path target_path =
            diskhopper::expand_home(non_null(target), impl->paths.home);
        if (target_path.empty()) target_path = impl->paths.home;
        ec.clear();
        fs::path target_abs = fs::absolute(target_path, ec);
        if (ec) target_abs = target_path;
        ec.clear();
        fs::path target_canon = fs::weakly_canonical(target_abs, ec);
        spec.target = ec ? target_abs : target_canon;

        check_ec.clear();
        if (!fs::is_directory(spec.target, check_ec)) {
            out->error = "target folder does not exist: " + spec.target.string();
            return reinterpret_cast<DhScheduleResult*>(out.release());
        }

        const std::string audit_arg = non_null(audit_path);
        fs::path audit_p = audit_arg.empty()
                               ? impl->paths.home / ".diskhopper" / "audit.log"
                               : diskhopper::expand_home(audit_arg, impl->paths.home);
        ec.clear();
        fs::path audit_abs = fs::absolute(audit_p, ec);
        spec.audit_path = ec ? audit_p : audit_abs;

        std::string spec_error;
        if (!diskhopper::validate_schedule_spec(spec, spec_error)) {
            out->error = spec_error;
            return reinterpret_cast<DhScheduleResult*>(out.release());
        }

        const std::string log_base =
            (spec.label == diskhopper::kDefaultScheduleLabel)
                ? "diskhopper-auto"
                : spec.label;
        spec.stdout_path =
            impl->paths.home / "Library" / "Logs" / (log_base + ".log");
        spec.stderr_path =
            impl->paths.home / "Library" / "Logs" / (log_base + ".err");

        if (do_apply && spec.force && !diskhopper::time_machine_available()) {
            out->error =
                "Time Machine has no backup destination; refusing to schedule permanent deletion (time_machine_required)";
            return reinterpret_cast<DhScheduleResult*>(out.release());
        }

        const diskhopper::ScheduleActionResult res = diskhopper::install_schedule(
            spec, impl->paths, do_apply, impl->runner());
        fill_result(*out, res);
    } catch (...) {
        out->ok = false;
        out->error = "unexpected error while installing schedule";
    }
    return reinterpret_cast<DhScheduleResult*>(out.release());
}

DhScheduleResult* dh_schedule_uninstall(DhScheduleManager* manager,
                                        const char* label,
                                        int apply) {
    auto out = std::make_unique<DhScheduleResultImpl>();
    try {
        if (manager == nullptr) {
            out->error = "schedule manager unavailable";
            return reinterpret_cast<DhScheduleResult*>(out.release());
        }
        auto* impl = reinterpret_cast<DhScheduleManagerImpl*>(manager);
        const bool do_apply = (apply != 0);
        if (do_apply && ::geteuid() == 0) {
            out->error =
                "refusing to manage a per-user LaunchAgent as root; run as your normal user";
            return reinterpret_cast<DhScheduleResult*>(out.release());
        }
        std::string lbl = non_null(label);
        if (lbl.empty()) lbl = diskhopper::kDefaultScheduleLabel;
        const diskhopper::ScheduleActionResult res = diskhopper::uninstall_schedule(
            lbl, impl->paths, do_apply, impl->runner());
        fill_result(*out, res);
    } catch (...) {
        out->ok = false;
        out->error = "unexpected error while uninstalling schedule";
    }
    return reinterpret_cast<DhScheduleResult*>(out.release());
}

int dh_schedule_kickstart(DhScheduleManager* manager, const char* label) {
    try {
        if (manager == nullptr) return 0;
        auto* impl = reinterpret_cast<DhScheduleManagerImpl*>(manager);
        std::string lbl = non_null(label);
        if (lbl.empty()) lbl = diskhopper::kDefaultScheduleLabel;
        if (!diskhopper::valid_schedule_label(lbl)) return 0;
        const std::string service = "gui/" + std::to_string(impl->paths.uid) +
                                    "/" + lbl;
        const diskhopper::CommandResult res = impl->runner()(
            {"launchctl", "kickstart", "-k", service});
        return res.exit_code == 0 ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

void dh_schedule_result_destroy(DhScheduleResult* result) {
    delete reinterpret_cast<DhScheduleResultImpl*>(result);
}

int dh_schedule_result_ok(const DhScheduleResult* r) {
    auto* impl = reinterpret_cast<const DhScheduleResultImpl*>(r);
    return (impl && impl->ok) ? 1 : 0;
}
int dh_schedule_result_changed(const DhScheduleResult* r) {
    auto* impl = reinterpret_cast<const DhScheduleResultImpl*>(r);
    return (impl && impl->changed) ? 1 : 0;
}
int dh_schedule_result_plist_written(const DhScheduleResult* r) {
    auto* impl = reinterpret_cast<const DhScheduleResultImpl*>(r);
    return (impl && impl->plist_written) ? 1 : 0;
}
int dh_schedule_result_plist_removed(const DhScheduleResult* r) {
    auto* impl = reinterpret_cast<const DhScheduleResultImpl*>(r);
    return (impl && impl->plist_removed) ? 1 : 0;
}
const char* dh_schedule_result_error(const DhScheduleResult* r) {
    auto* impl = reinterpret_cast<const DhScheduleResultImpl*>(r);
    return impl ? impl->error.c_str() : "";
}
const char* dh_schedule_result_plist_path(const DhScheduleResult* r) {
    auto* impl = reinterpret_cast<const DhScheduleResultImpl*>(r);
    return impl ? impl->plist_path.c_str() : "";
}
const char* dh_schedule_result_plist_xml(const DhScheduleResult* r) {
    auto* impl = reinterpret_cast<const DhScheduleResultImpl*>(r);
    return impl ? impl->plist_xml.c_str() : "";
}
size_t dh_schedule_result_steps_count(const DhScheduleResult* r) {
    auto* impl = reinterpret_cast<const DhScheduleResultImpl*>(r);
    return impl ? impl->steps.size() : 0;
}
const char* dh_schedule_result_step(const DhScheduleResult* r, size_t index) {
    auto* impl = reinterpret_cast<const DhScheduleResultImpl*>(r);
    if (!impl || index >= impl->steps.size()) return "";
    return impl->steps[index].c_str();
}

const char* dh_bundled_cli_path(void) {
    return bundled_cli_storage().c_str();
}

}  // extern "C"
