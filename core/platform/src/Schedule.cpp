#include "diskhopper/platform/Schedule.hpp"

#include <cerrno>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>
#include <system_error>

#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include "diskhopper/platform/UserPaths.hpp"

extern char** environ;

namespace diskhopper {
namespace {

std::string trim_copy(const std::string& s) {
    size_t begin = 0;
    while (begin < s.size() && std::isspace(static_cast<unsigned char>(s[begin]))) ++begin;
    size_t end = s.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(begin, end - begin);
}

std::string join_command(const std::vector<std::string>& args) {
    std::string out;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0) out += " ";
        const std::string& a = args[i];
        bool needs_quote = a.empty() || a.find_first_of(" \t\n\"'&<>$") != std::string::npos;
        if (!needs_quote) {
            out += a;
        } else {
            out += "'";
            for (char c : a) {
                if (c == '\'') out += "'\\''";
                else out += c;
            }
            out += "'";
        }
    }
    return out;
}

bool parse_int_strict(const std::string& text, long long& out) {
    std::string t = trim_copy(text);
    if (t.empty()) return false;
    size_t i = (t[0] == '-' || t[0] == '+') ? 1 : 0;
    if (i >= t.size()) return false;
    for (size_t j = i; j < t.size(); ++j) {
        if (!std::isdigit(static_cast<unsigned char>(t[j]))) return false;
    }
    try {
        size_t consumed = 0;
        long long value = std::stoll(t, &consumed, 10);
        if (consumed != t.size()) return false;
        out = value;
        return true;
    } catch (...) {
        return false;
    }
}

struct XmlNode {
    std::string tag;
    std::string text;
    std::vector<XmlNode> children;
};

class XmlParser {
public:
    explicit XmlParser(const std::string& source) : s_(source) {}

    bool parse_document(XmlNode& root) {
        skip_misc();
        if (!parse_node(root)) return false;
        skip_misc();
        return true;
    }

private:
    const std::string& s_;
    size_t pos_ = 0;

    bool starts_with(const char* lit) const {
        size_t n = std::strlen(lit);
        return pos_ + n <= s_.size() && s_.compare(pos_, n, lit) == 0;
    }

    void skip_misc() {
        for (;;) {
            while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) {
                ++pos_;
            }
            if (starts_with("<!--")) {
                size_t end = s_.find("-->", pos_ + 4);
                if (end == std::string::npos) {
                    pos_ = s_.size();
                    return;
                }
                pos_ = end + 3;
            } else if (starts_with("<?")) {
                size_t end = s_.find("?>", pos_ + 2);
                if (end == std::string::npos) {
                    pos_ = s_.size();
                    return;
                }
                pos_ = end + 2;
            } else if (starts_with("<!")) {
                size_t end = s_.find('>', pos_ + 2);
                if (end == std::string::npos) {
                    pos_ = s_.size();
                    return;
                }
                pos_ = end + 1;
            } else {
                return;
            }
        }
    }

    bool parse_node(XmlNode& node) {
        skip_misc();
        if (pos_ >= s_.size() || s_[pos_] != '<' || starts_with("</")) return false;
        ++pos_;
        size_t name_begin = pos_;
        while (pos_ < s_.size() && s_[pos_] != '>' && s_[pos_] != '/' &&
               !std::isspace(static_cast<unsigned char>(s_[pos_]))) {
            ++pos_;
        }
        if (pos_ == name_begin) return false;
        node.tag = s_.substr(name_begin, pos_ - name_begin);

        // Skip attributes up to '>' and detect self-closing tag.
        size_t close = s_.find('>', pos_);
        if (close == std::string::npos) return false;
        size_t p = close;
        while (p > pos_ && std::isspace(static_cast<unsigned char>(s_[p - 1]))) --p;
        const bool self_closing = (p > pos_ && s_[p - 1] == '/');
        pos_ = close + 1;
        if (self_closing) return true;

        // <string> content is verbatim text (leading/trailing spaces included).
        if (node.tag == "string") {
            const std::string end_tag = "</string>";
            if (!starts_with(end_tag.c_str())) {
                const size_t end = s_.find(end_tag, pos_);
                if (end == std::string::npos) return false;
                node.text = xml_unescape(s_.substr(pos_, end - pos_));
                pos_ = end;
            }
            if (!starts_with(end_tag.c_str())) return false;
            pos_ += end_tag.size();
            return true;
        }

        while (pos_ < s_.size()) {
            skip_misc();
            if (pos_ >= s_.size()) return false;
            if (starts_with("</")) {
                pos_ += 2;
                size_t end_name = s_.find('>', pos_);
                if (end_name == std::string::npos) return false;
                std::string closing = trim_copy(s_.substr(pos_, end_name - pos_));
                pos_ = end_name + 1;
                return closing == node.tag;
            }
            if (s_[pos_] == '<') {
                XmlNode child;
                if (!parse_node(child)) return false;
                node.children.push_back(std::move(child));
            } else {
                size_t next = s_.find('<', pos_);
                if (next == std::string::npos) return false;
                node.text += xml_unescape(s_.substr(pos_, next - pos_));
                pos_ = next;
            }
        }
        return false;
    }
};

const XmlNode* find_dict_child(const XmlNode& root) {
    if (root.tag == "dict") return &root;
    for (const auto& child : root.children) {
        if (child.tag == "dict") return &child;
    }
    return nullptr;
}

std::string plist_key(const std::string& key, const std::string& value_xml) {
    return "  <key>" + xml_escape(key) + "</key>\n  " + value_xml + "\n";
}

bool write_file_atomic(const std::filesystem::path& target, const std::string& data,
                       std::string& error) {
    namespace fs = std::filesystem;
    const fs::path tmp = target.string() + ".tmp." + std::to_string(static_cast<long long>(::getpid()));
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot open temporary plist file: " + tmp.string();
            return false;
        }
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        out.close();
        if (!out.good()) {
            error = "failed to write plist data to " + tmp.string();
            std::error_code rm_ec;
            fs::remove(tmp, rm_ec);
            return false;
        }
    }
    std::error_code perm_ec;
    fs::permissions(tmp,
                    fs::perms::owner_read | fs::perms::owner_write |
                        fs::perms::group_read | fs::perms::others_read,
                    perm_ec);
    std::error_code rename_ec;
    fs::rename(tmp, target, rename_ec);
    if (rename_ec) {
        error = "failed to replace plist " + target.string() + ": " + rename_ec.message();
        std::error_code rm_ec;
        fs::remove(tmp, rm_ec);
        return false;
    }
    return true;
}

std::string service_target(const SchedulePaths& paths, const std::string& label) {
    return "gui/" + std::to_string(paths.uid) + "/" + label;
}

std::string domain_target(const SchedulePaths& paths) {
    return "gui/" + std::to_string(paths.uid);
}

}  // namespace

SchedulePaths default_schedule_paths() {
    SchedulePaths paths;
    paths.home = home_directory();
    paths.agents_dir = paths.home / "Library" / "LaunchAgents";
    paths.uid = static_cast<uint32_t>(::getuid());
    return paths;
}

std::filesystem::path schedule_plist_path(const SchedulePaths& paths,
                                          const std::string& label) {
    if (!valid_schedule_label(label)) return std::filesystem::path();
    return paths.agents_dir / (label + ".plist");
}

std::string current_executable_path(const char* argv0) {
    namespace fs = std::filesystem;
#if defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size > 0) {
        std::vector<char> buffer(size + 1, '\0');
        if (_NSGetExecutablePath(buffer.data(), &size) == 0) {
            std::error_code ec;
            fs::path p = fs::weakly_canonical(fs::path(buffer.data()), ec);
            return (ec ? fs::path(buffer.data()) : p).string();
        }
    }
#elif defined(__linux__)
    std::error_code ec;
    fs::path p = fs::read_symlink("/proc/self/exe", ec);
    if (!ec && !p.empty()) return p.string();
#endif
    if (argv0 != nullptr && argv0[0] != '\0') {
        std::error_code ec;
        fs::path abs = fs::absolute(fs::path(argv0), ec);
        if (!ec) {
            fs::path canon = fs::weakly_canonical(abs, ec);
            return (ec ? abs : canon).string();
        }
    }
    return {};
}

CommandResult run_process(const std::vector<std::string>& args) {
    CommandResult res;
    if (args.empty() || args[0].empty()) {
        res.exit_code = -1;
        res.output = "empty command";
        return res;
    }

    int pipefd[2];
    if (::pipe(pipefd) != 0) {
        res.exit_code = -1;
        res.output = std::string("pipe failed: ") + std::strerror(errno);
        return res;
    }

    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) {
        argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addclose(&actions, pipefd[0]);
    posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&actions, pipefd[1]);

    pid_t pid = 0;
    const int spawn_rc =
        posix_spawnp(&pid, args[0].c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(pipefd[1]);

    if (spawn_rc != 0) {
        ::close(pipefd[0]);
        res.exit_code = -1;
        res.output = "failed to run " + args[0] + ": " + std::strerror(spawn_rc);
        return res;
    }

    std::string output;
    constexpr size_t kMaxCapture = 1024 * 1024;
    char buffer[4096];
    for (;;) {
        const ssize_t n = ::read(pipefd[0], buffer, sizeof(buffer));
        if (n > 0) {
            if (output.size() < kMaxCapture) {
                const size_t room = kMaxCapture - output.size();
                const size_t take = static_cast<size_t>(n) > room
                                        ? room
                                        : static_cast<size_t>(n);
                output.append(buffer, take);
            }
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            break;
        }
    }
    ::close(pipefd[0]);

    int status = 0;
    pid_t waited = 0;
    do {
        waited = ::waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);

    res.output = std::move(output);
    if (waited < 0) {
        res.exit_code = -1;
    } else if (WIFEXITED(status)) {
        res.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        res.exit_code = 128 + WTERMSIG(status);
    } else {
        res.exit_code = -1;
    }
    return res;
}

bool valid_schedule_label(const std::string& label) {
    if (label.empty() || label.size() > 128) return false;
    if (!std::isalnum(static_cast<unsigned char>(label[0]))) return false;
    if (label.find("..") != std::string::npos) return false;
    for (char c : label) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (!std::isalnum(uc) && c != '.' && c != '-') return false;
    }
    return true;
}

bool parse_interval_seconds(const std::string& text, uint32_t& out_seconds) {
    if (text.empty() || text.size() > 16) return false;
    uint64_t multiplier = 1;
    std::string digits = text;
    const char last = text.back();
    if (!std::isdigit(static_cast<unsigned char>(last))) {
        switch (std::tolower(static_cast<unsigned char>(last))) {
            case 's': multiplier = 1; break;
            case 'm': multiplier = 60; break;
            case 'h': multiplier = 3600; break;
            case 'd': multiplier = 86400; break;
            default: return false;
        }
        digits.pop_back();
    }
    if (digits.empty()) return false;

    uint64_t value = 0;
    constexpr uint64_t kMax = std::numeric_limits<uint32_t>::max();
    for (char c : digits) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<uint64_t>(c - '0');
        if (value > kMax) return false;
    }
    if (value == 0 || value > kMax / multiplier) return false;
    out_seconds = static_cast<uint32_t>(value * multiplier);
    return true;
}

std::string xml_escape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 16);
    for (char c : text) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 0x20 && c != '\t' && c != '\n' && c != '\r') {
            continue;  // Strip characters XML 1.0 forbids outright.
        }
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out += c; break;
        }
    }
    return out;
}

std::string xml_unescape(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        if (text[i] == '&') {
            if (text.compare(i, 5, "&amp;") == 0) {
                out += '&';
                i += 5;
            } else if (text.compare(i, 4, "&lt;") == 0) {
                out += '<';
                i += 4;
            } else if (text.compare(i, 4, "&gt;") == 0) {
                out += '>';
                i += 4;
            } else if (text.compare(i, 6, "&quot;") == 0) {
                out += '"';
                i += 6;
            } else if (text.compare(i, 6, "&apos;") == 0) {
                out += '\'';
                i += 6;
            } else {
                out += text[i++];
            }
        } else {
            out += text[i++];
        }
    }
    return out;
}

std::vector<std::string> schedule_program_arguments(const ScheduleSpec& spec) {
    std::vector<std::string> args;
    args.push_back(spec.program.string());
    args.push_back("clean");
    if (spec.clean_review) args.push_back("--review");
    if (spec.clean_safe) args.push_back("--safe");
    if (spec.force) args.push_back("--force");
    args.push_back("--top");
    args.push_back(std::to_string(spec.top_n));
    args.push_back("--yes");
    if (!spec.audit_path.empty()) {
        args.push_back("--audit");
        args.push_back(spec.audit_path.string());
    }
    args.push_back(spec.target.string());
    return args;
}

std::string render_schedule_plist(const ScheduleSpec& spec) {
    const auto program_args = schedule_program_arguments(spec);
    std::string array_xml = "<array>\n";
    for (const auto& arg : program_args) {
        array_xml += "    <string>" + xml_escape(arg) + "</string>\n";
    }
    array_xml += "  </array>";

    std::string body;
    body += plist_key("Label", "<string>" + xml_escape(spec.label) + "</string>");
    body += plist_key("ProcessType", "<string>Background</string>");
    body += plist_key("ProgramArguments", array_xml);
    body += plist_key("RunAtLoad", spec.run_at_load ? "<true/>" : "<false/>");
    if (!spec.stderr_path.empty()) {
        body += plist_key("StandardErrorPath",
                         "<string>" + xml_escape(spec.stderr_path.string()) + "</string>");
    }
    if (!spec.stdout_path.empty()) {
        body += plist_key("StandardOutPath",
                         "<string>" + xml_escape(spec.stdout_path.string()) + "</string>");
    }
    body += plist_key("StartInterval",
                     "<integer>" + std::to_string(spec.interval_seconds) + "</integer>");

    std::string out =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n"
        "<dict>\n";
    out += body;
    out += "</dict>\n</plist>\n";
    return out;
}

ParsedSchedulePlist parse_schedule_plist(const std::string& xml_text) {
    ParsedSchedulePlist out;
    XmlNode root;
    XmlParser parser(xml_text);
    if (!parser.parse_document(root)) return out;
    const XmlNode* dict = find_dict_child(root);
    if (dict == nullptr || dict->tag != "dict") return out;

    out.valid = true;
    for (size_t i = 0; i < dict->children.size(); ++i) {
        const XmlNode& key_node = dict->children[i];
        if (key_node.tag != "key" || i + 1 >= dict->children.size()) continue;
        const std::string key = key_node.text;
        const XmlNode& value = dict->children[i + 1];
        ++i;

        if (key == "Label" && value.tag == "string") {
            out.label = value.text;
        } else if (key == "ProgramArguments" && value.tag == "array") {
            for (const auto& item : value.children) {
                if (item.tag == "string") out.program_arguments.push_back(item.text);
            }
        } else if (key == "StartInterval" && value.tag == "integer") {
            long long v = 0;
            if (parse_int_strict(value.text, v) && v >= 0) {
                out.interval_seconds = static_cast<uint64_t>(v);
            }
        } else if (key == "RunAtLoad") {
            out.run_at_load = (value.tag == "true");
        } else if (key == "StandardOutPath" && value.tag == "string") {
            out.stdout_path = value.text;
        } else if (key == "StandardErrorPath" && value.tag == "string") {
            out.stderr_path = value.text;
        }
    }
    return out;
}

bool validate_schedule_spec(const ScheduleSpec& spec, std::string& error) {
    if (!valid_schedule_label(spec.label)) {
        error = "invalid launchd label '" + spec.label +
                "' (use letters, digits, dots, and dashes; no leading dot or '..')";
        return false;
    }
    if (spec.program.empty() || !spec.program.is_absolute()) {
        error = "program must be an absolute path to the diskhopper binary";
        return false;
    }
    if (spec.target.empty() || !spec.target.is_absolute()) {
        error = "target must be an absolute directory path";
        return false;
    }
    if (spec.interval_seconds < kMinScheduleInterval) {
        error = "interval must be at least " + std::to_string(kMinScheduleInterval) +
                " seconds (5 minutes)";
        return false;
    }
    if (spec.top_n <= 0) {
        error = "--top must be a positive integer";
        return false;
    }
    if (!spec.clean_review && !spec.clean_safe) {
        error = "select at least one category (--review or --safe)";
        return false;
    }
    if (spec.force && !spec.clean_safe) {
        error = "--force (permanent deletion) only applies together with --safe";
        return false;
    }
    return true;
}

LaunchdStatus query_schedule(const std::string& label,
                             const SchedulePaths& paths,
                             const CommandRunner& runner) {
    LaunchdStatus status;
    const auto plist = schedule_plist_path(paths, label);
    if (!plist.empty()) {
        std::error_code ec;
        status.plist_exists = std::filesystem::exists(plist, ec);
    }

    const CommandResult print_res =
        runner({"launchctl", "print", service_target(paths, label)});
    status.loaded = (print_res.exit_code == 0);
    if (!status.loaded) return status;

    std::istringstream stream(print_res.output);
    std::string line;
    while (std::getline(stream, line)) {
        const std::string trimmed = trim_copy(line);
        if (trimmed.rfind("state = ", 0) == 0) {
            status.state = trim_copy(trimmed.substr(8));
            status.running = (status.state == "running");
        } else if (trimmed.rfind("pid = ", 0) == 0) {
            long long pid = 0;
            if (parse_int_strict(trimmed.substr(6), pid) && pid > 0) status.pid = pid;
        } else if (trimmed.rfind("last exit code = ", 0) == 0) {
            long long code = 0;
            if (parse_int_strict(trimmed.substr(17), code)) {
                status.has_last_exit_code = true;
                status.last_exit_code = static_cast<int>(code);
            }
        }
    }
    return status;
}

ScheduleActionResult install_schedule(const ScheduleSpec& spec,
                                      const SchedulePaths& paths,
                                      bool apply,
                                      const CommandRunner& runner) {
    namespace fs = std::filesystem;
    ScheduleActionResult result;
    result.applied = apply;

    std::string validation_error;
    if (!validate_schedule_spec(spec, validation_error)) {
        result.ok = false;
        result.error = validation_error;
        return result;
    }

    result.plist_text = render_schedule_plist(spec);
    result.plist_path = schedule_plist_path(paths, spec.label);
    const std::string service = service_target(paths, spec.label);
    const std::string domain = domain_target(paths);
    const std::vector<std::string> bootstrap_cmd = {
        "launchctl", "bootstrap", domain, result.plist_path.string()};

    if (!apply) {
        result.ok = true;
        result.steps.push_back("Create directory " + paths.agents_dir.string());
        result.steps.push_back("Write plist " + result.plist_path.string());
        result.steps.push_back("Unload previous job if loaded: launchctl bootout " + service);
        result.steps.push_back("Enable job: launchctl enable " + service);
        result.steps.push_back("Load job: " + join_command(bootstrap_cmd));
        result.steps.push_back("Run command: " + join_command(schedule_program_arguments(spec)));
        return result;
    }

    auto run_lc = [&](const std::vector<std::string>& cmd) {
        result.commands.push_back(cmd);
        return runner(cmd);
    };

    result.steps.push_back("Inspect current service state");
    const CommandResult print_before = run_lc({"launchctl", "print", service});
    result.was_loaded = (print_before.exit_code == 0);

    bool had_old_file = false;
    std::string old_plist;
    {
        std::error_code exists_ec;
        if (fs::exists(result.plist_path, exists_ec)) {
            std::ifstream in(result.plist_path, std::ios::binary);
            if (in) {
                std::ostringstream ss;
                ss << in.rdbuf();
                old_plist = ss.str();
                had_old_file = true;
            }
        }
    }

    if (result.was_loaded) {
        result.steps.push_back("Unload existing job: launchctl bootout " + service);
        CommandResult bootout = run_lc({"launchctl", "bootout", service});
        if (bootout.exit_code != 0) {
            run_lc({"launchctl", "unload", result.plist_path.string()});
        }
    }

    std::error_code dir_ec;
    fs::create_directories(paths.agents_dir, dir_ec);
    if (dir_ec) {
        result.ok = false;
        result.error = "cannot create " + paths.agents_dir.string() + ": " + dir_ec.message();
        return result;
    }
    for (const auto& log_file : {spec.stdout_path, spec.stderr_path, spec.audit_path}) {
        if (log_file.empty() || !log_file.is_absolute()) continue;
        const fs::path parent = log_file.parent_path();
        if (parent.empty()) continue;
        std::error_code log_ec;
        fs::create_directories(parent, log_ec);
        if (log_ec) {
            result.ok = false;
            result.error = "cannot create directory " + parent.string() + ": " +
                           log_ec.message();
            return result;
        }
    }

    result.steps.push_back("Write plist " + result.plist_path.string());
    std::string write_error;
    if (!write_file_atomic(result.plist_path, result.plist_text, write_error)) {
        result.ok = false;
        result.error = write_error;
        return result;
    }
    result.plist_written = true;

    result.steps.push_back("Enable job: launchctl enable " + service);
    run_lc({"launchctl", "enable", service});

    result.steps.push_back("Load job: " + join_command(bootstrap_cmd));
    const CommandResult boot = run_lc(bootstrap_cmd);
    if (boot.exit_code != 0) {
        // Older launchctl fallback if bootstrap is rejected.
        const CommandResult load_fallback =
            run_lc({"launchctl", "load", result.plist_path.string()});
        if (load_fallback.exit_code == 0) {
            result.ok = true;
            result.changed = true;
            return result;
        }

        // Roll back so a failed install never leaves an unbootstrapped new plist behind.
        std::string rollback_note;
        if (had_old_file) {
            std::string restore_err;
            if (write_file_atomic(result.plist_path, old_plist, restore_err)) {
                rollback_note = " (restored previous plist)";
            }
            if (result.was_loaded) {
                run_lc({"launchctl", "bootstrap", domain, result.plist_path.string()});
            }
        } else {
            std::error_code rm_ec;
            fs::remove(result.plist_path, rm_ec);
            rollback_note = " (removed unbootstrapped plist)";
            result.plist_written = false;
        }

        result.ok = false;
        result.changed = false;
        std::string detail = trim_copy(boot.output);
        if (detail.empty()) detail = "exit code " + std::to_string(boot.exit_code);
        result.error = "launchctl bootstrap failed: " + detail + rollback_note;
        return result;
    }

    result.ok = true;
    result.changed = true;
    return result;
}

ScheduleActionResult uninstall_schedule(const std::string& label,
                                        const SchedulePaths& paths,
                                        bool apply,
                                        const CommandRunner& runner) {
    namespace fs = std::filesystem;
    ScheduleActionResult result;
    result.applied = apply;

    if (!valid_schedule_label(label)) {
        result.ok = false;
        result.error = "invalid launchd label '" + label + "'";
        return result;
    }

    result.plist_path = schedule_plist_path(paths, label);
    std::error_code exists_ec;
    const bool plist_exists = fs::exists(result.plist_path, exists_ec);
    const std::string service = service_target(paths, label);

    if (!apply) {
        result.ok = true;
        result.changed = false;
        if (plist_exists) {
            result.steps.push_back("Unload job if loaded: launchctl bootout " + service);
            result.steps.push_back("Remove plist " + result.plist_path.string());
        } else {
            result.steps.push_back("Plist not present at " + result.plist_path.string() +
                                   "; nothing to remove");
        }
        return result;
    }

    auto run_lc = [&](const std::vector<std::string>& cmd) {
        result.commands.push_back(cmd);
        return runner(cmd);
    };

    const CommandResult print_res = run_lc({"launchctl", "print", service});
    result.was_loaded = (print_res.exit_code == 0);
    if (result.was_loaded) {
        result.steps.push_back("Unload job: launchctl bootout " + service);
        const CommandResult bootout = run_lc({"launchctl", "bootout", service});
        if (bootout.exit_code != 0) {
            run_lc({"launchctl", "unload", result.plist_path.string()});
        }
        result.changed = true;
    }

    if (plist_exists) {
        std::error_code rm_ec;
        fs::remove(result.plist_path, rm_ec);
        if (rm_ec) {
            result.ok = false;
            result.error = "failed to remove " + result.plist_path.string() + ": " +
                           rm_ec.message();
            return result;
        }
        result.plist_removed = true;
        result.changed = true;
        result.steps.push_back("Removed plist " + result.plist_path.string());
    } else {
        result.steps.push_back("Plist already absent: " + result.plist_path.string());
    }

    if (!result.changed) {
        result.steps.push_back("Schedule was not installed (nothing changed)");
    }
    result.ok = true;
    return result;
}

}  // namespace diskhopper
