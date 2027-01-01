import AppKit
import Foundation
import DiskhopperCore

/// Pure Swift snapshot of bridge schedule state. C strings are copied out of the
/// bridge handle before it is freed, so no C pointer outlives its owner.
struct ScheduleStatusInfo {
    let label: String
    let plistPath: String
    let plistExists: Bool
    let loaded: Bool
    let running: Bool
    let pid: Int
    let hasLastExitCode: Bool
    let lastExitCode: Int
    let intervalSeconds: UInt64
    let runAtLoad: Bool
    let program: String
    let topN: Int
    let cleanReview: Bool
    let cleanSafe: Bool
    let force: Bool
    let target: String
    let auditPath: String
    let warnings: [String]
}

private func readString(_ ptr: UnsafePointer<CChar>?) -> String {
    guard let ptr else { return "" }
    return String(cString: ptr)
}

private func queryStatusSnapshot(label: String? = nil) -> ScheduleStatusInfo {
    let home = NSHomeDirectory()
    guard let mgr = dh_schedule_manager_create(home, nil, nil) else {
        return ScheduleStatusInfo(
            label: label ?? "com.diskhopper.auto", plistPath: "", plistExists: false,
            loaded: false, running: false, pid: 0, hasLastExitCode: false,
            lastExitCode: 0, intervalSeconds: 0, runAtLoad: false, program: "",
            topN: 0, cleanReview: false, cleanSafe: false, force: false, target: "",
            auditPath: "", warnings: ["Could not create schedule manager."])
    }
    defer { dh_schedule_manager_destroy(mgr) }

    guard let st = dh_schedule_status(mgr, label) else {
        return ScheduleStatusInfo(
            label: label ?? "com.diskhopper.auto", plistPath: "", plistExists: false,
            loaded: false, running: false, pid: 0, hasLastExitCode: false,
            lastExitCode: 0, intervalSeconds: 0, runAtLoad: false, program: "",
            topN: 0, cleanReview: false, cleanSafe: false, force: false, target: "",
            auditPath: "", warnings: ["Could not query schedule status."])
    }
    defer { dh_schedule_status_destroy(st) }

    var warnings: [String] = []
    let wCount = dh_schedule_status_warnings_count(st)
    for i in 0..<wCount {
        warnings.append(readString(dh_schedule_status_warning(st, i)))
    }

    return ScheduleStatusInfo(
        label: readString(dh_schedule_status_label(st)),
        plistPath: readString(dh_schedule_status_plist_path(st)),
        plistExists: dh_schedule_status_plist_exists(st) != 0,
        loaded: dh_schedule_status_loaded(st) != 0,
        running: dh_schedule_status_running(st) != 0,
        pid: Int(dh_schedule_status_pid(st)),
        hasLastExitCode: dh_schedule_status_has_last_exit_code(st) != 0,
        lastExitCode: Int(dh_schedule_status_last_exit_code(st)),
        intervalSeconds: dh_schedule_status_interval_seconds(st),
        runAtLoad: dh_schedule_status_run_at_load(st) != 0,
        program: readString(dh_schedule_status_program(st)),
        topN: Int(dh_schedule_status_top_n(st)),
        cleanReview: dh_schedule_status_clean_review(st) != 0,
        cleanSafe: dh_schedule_status_clean_safe(st) != 0,
        force: dh_schedule_status_force(st) != 0,
        target: readString(dh_schedule_status_target(st)),
        auditPath: readString(dh_schedule_status_audit_path(st)),
        warnings: warnings
    )
}

private let kScheduleLabel = "com.diskhopper.auto"

extension DiskhopperModel {

    var cliInstallDir: String {
        NSHomeDirectory() + "/.local/bin"
    }

    var cliInstallPath: String {
        cliInstallDir + "/diskhopper"
    }

    /// Locates a real C++ `diskhopper` executable:
    /// 1. Inside the running .app bundle (Contents/Helpers/diskhopper)
    /// 2. Repo build output (build/cli/diskhopper) for `swift run` development
    /// 3. Previously installed ~/.local/bin/diskhopper symlink destination
    var cliSourceBinaryPath: String {
        let fm = FileManager.default
        func isExecutable(_ p: String) -> Bool {
            var isDir: ObjCBool = false
            return fm.fileExists(atPath: p, isDirectory: &isDir) && !isDir.boolValue &&
                   fm.isExecutableFile(atPath: p)
        }

        let bundled = readString(dh_bundled_cli_path())
        if !bundled.isEmpty, isExecutable(bundled) {
            return bundled
        }

        let cwdBuild = fm.currentDirectoryPath + "/build/cli/diskhopper"
        if isExecutable(cwdBuild) {
            return URL(fileURLWithPath: cwdBuild).resolvingSymlinksInPath().path
        }

        // Development fallback: derive repo root from this source file's path.
        let sourceFile = URL(fileURLWithPath: #filePath)
        let repoBuild = sourceFile
            .deletingLastPathComponent() // DiskhopperApp
            .deletingLastPathComponent() // Sources
            .deletingLastPathComponent() // macos
            .deletingLastPathComponent() // repo root
            .appendingPathComponent("build/cli/diskhopper").path
        if isExecutable(repoBuild) {
            return URL(fileURLWithPath: repoBuild).resolvingSymlinksInPath().path
        }

        return ""
    }

    func refreshCliStatus() {
        let fm = FileManager.default
        let dest = cliInstallPath
        var isDir: ObjCBool = false
        let linkDest = try? fm.destinationOfSymbolicLink(atPath: dest)
        if let linkDest {
            cliInstalled = true
            cliSymlinkTarget = linkDest
        } else if fm.fileExists(atPath: dest, isDirectory: &isDir) {
            cliInstalled = true
            cliSymlinkTarget = dest
        } else {
            cliInstalled = false
            cliSymlinkTarget = ""
        }

        // GUI apps launched from Finder don't inherit shell rc PATH; check common
        // rc files as well so the hint reflects the user's Terminal setup.
        let envPath = ProcessInfo.processInfo.environment["PATH"] ?? ""
        var inPath = envPath.split(separator: ":").contains(Substring(cliInstallDir))
        if !inPath {
            let home = NSHomeDirectory()
            for rc in [".zshrc", ".zprofile", ".bash_profile", ".bashrc", ".profile"] {
                if let text = try? String(contentsOfFile: home + "/" + rc, encoding: .utf8),
                   text.contains(".local/bin") {
                    inPath = true
                    break
                }
            }
        }
        cliInPathHint = inPath
    }

    func installCli() {
        refreshCliStatus()
        let fm = FileManager.default
        let source = cliSourceBinaryPath
        guard !source.isEmpty else {
            cliMessage = "No diskhopper CLI binary found. Use the built Diskhopper.app or run cmake --build build --target diskhopper first."
            cliMessageIsError = true
            return
        }

        let dest = cliInstallPath
        do {
            try fm.createDirectory(atPath: cliInstallDir, withIntermediateDirectories: true)

            if let existingLink = try? fm.destinationOfSymbolicLink(atPath: dest) {
                // Only replace an existing symlink; never delete a user's regular binary.
                if existingLink != source {
                    try fm.removeItem(atPath: dest)
                }
            } else {
                var isDir: ObjCBool = false
                if fm.fileExists(atPath: dest, isDirectory: &isDir) {
                    cliMessage = "A file already exists at ~/.local/bin/diskhopper (not a symlink). Leaving it untouched."
                    cliMessageIsError = true
                    return
                }
            }

            if (try? fm.destinationOfSymbolicLink(atPath: dest)) == nil {
                try fm.createSymbolicLink(atPath: dest, withDestinationPath: source)
            }
            refreshCliStatus()
            cliMessage = "Installed ~/.local/bin/diskhopper → \(abbreviateHome(source))"
            cliMessageIsError = false
        } catch {
            refreshCliStatus()
            cliMessage = "Could not install CLI link: \(error.localizedDescription)"
            cliMessageIsError = true
        }
    }

    func uninstallCliLink() {
        let fm = FileManager.default
        let dest = cliInstallPath
        guard (try? fm.destinationOfSymbolicLink(atPath: dest)) != nil else {
            refreshCliStatus()
            cliMessage = "No symlink to remove at ~/.local/bin/diskhopper."
            cliMessageIsError = false
            return
        }
        do {
            try fm.removeItem(atPath: dest)
            refreshCliStatus()
            cliMessage = "Removed ~/.local/bin/diskhopper symlink."
            cliMessageIsError = false
        } catch {
            cliMessage = "Could not remove CLI link: \(error.localizedDescription)"
            cliMessageIsError = true
        }
    }

    func revealScheduleAuditLog() {
        let path = NSHomeDirectory() + "/.diskhopper/audit.log"
        if FileManager.default.fileExists(atPath: path) {
            NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: path)])
        } else {
            scheduleNotice = "No cleanup has been audited yet — audit log will appear at ~/.diskhopper/audit.log after the first run."
            scheduleError = nil
        }
    }

    func revealSchedulePlist() {
        let path = scheduleStatus?.plistPath ?? (NSHomeDirectory() + "/Library/LaunchAgents/\(kScheduleLabel).plist")
        if FileManager.default.fileExists(atPath: path) {
            NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: path)])
        } else {
            scheduleNotice = "No schedule plist found yet. Enable the schedule to create it."
            scheduleError = nil
        }
    }

    func revealScheduleLogs() {
        let out = NSHomeDirectory() + "/Library/Logs/diskhopper-auto.log"
        let err = NSHomeDirectory() + "/Library/Logs/diskhopper-auto.err"
        let fm = FileManager.default
        var urls: [URL] = []
        if fm.fileExists(atPath: out) { urls.append(URL(fileURLWithPath: out)) }
        if fm.fileExists(atPath: err) { urls.append(URL(fileURLWithPath: err)) }
        if urls.isEmpty {
            scheduleNotice = "No schedule log files yet — they appear after the first scheduled run."
            scheduleError = nil
        } else {
            NSWorkspace.shared.activateFileViewerSelecting(urls)
        }
    }

    func copyCliPathExport() {
        let snippet = "export PATH=\"$HOME/.local/bin:$PATH\""
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(snippet, forType: .string)
        cliMessage = "Copied PATH command — paste it into Terminal (or append to ~/.zshrc)."
        cliMessageIsError = false
    }

    func refreshScheduleStatus(syncForm: Bool = false, completion: (() -> Void)? = nil) {
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let snapshot = queryStatusSnapshot(label: kScheduleLabel)
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.applyScheduleSnapshot(snapshot, syncForm: syncForm)
                completion?()
            }
        }
    }

    private func applyScheduleSnapshot(_ snapshot: ScheduleStatusInfo, syncForm: Bool) {
        scheduleStatus = snapshot
        if syncForm || !scheduleFormSynced {
            if snapshot.plistExists && snapshot.intervalSeconds >= 300 {
                scheduleInterval = UInt32(min(snapshot.intervalSeconds, UInt64(UInt32.max)))
                if snapshot.topN > 0 { scheduleTopN = snapshot.topN }
                scheduleCleanReview = snapshot.cleanReview
                scheduleCleanSafe = snapshot.cleanSafe
                scheduleForce = snapshot.force && snapshot.cleanSafe && timeMachineAvailable
                scheduleRunAtLoad = snapshot.runAtLoad
                if !snapshot.target.isEmpty { scheduleTarget = snapshot.target }
            } else if !timeMachineAvailable {
                scheduleForce = false
            }
            scheduleFormSynced = true
        }
    }

    func applySchedule() {
        guard !isScheduleBusy else { return }
        scheduleError = nil
        scheduleNotice = nil

        if !scheduleCleanReview && !scheduleCleanSafe {
            scheduleError = "Select at least one category (REVIEW or SAFE) to clean."
            return
        }
        if scheduleForce && !scheduleCleanSafe {
            scheduleError = "Permanent deletion requires including SAFE items."
            return
        }
        if scheduleForce && !timeMachineAvailable {
            scheduleForce = false
            scheduleError = "Time Machine has no backup destination — permanent deletion is disabled."
            return
        }

        let expandedTarget = (scheduleTarget.trimmingCharacters(in: .whitespacesAndNewlines) as NSString)
            .expandingTildeInPath
        guard !expandedTarget.isEmpty else {
            scheduleError = "Enter a folder to clean (for example ~ or ~/Library/Caches)."
            return
        }
        let target = URL(fileURLWithPath: expandedTarget).standardized.path
        let binary = cliSourceBinaryPath
        guard !binary.isEmpty else {
            scheduleError = "Could not find the diskhopper CLI binary to schedule. Open Automation and install/locate the CLI first."
            return
        }

        let interval = max(scheduleInterval, 300)
        let topN = max(scheduleTopN, 1)
        let review = scheduleCleanReview
        let safe = scheduleCleanSafe
        let force = scheduleForce
        let runAtLoad = scheduleRunAtLoad
        let label = kScheduleLabel
        let intervalText = Self.describeInterval(interval)

        isScheduleBusy = true
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let home = NSHomeDirectory()
            var ok = false
            var errorText = "Failed to create schedule manager."
            let mgr = dh_schedule_manager_create(home, nil, nil)
            if let mgr {
                let result = dh_schedule_install(
                    mgr, label, binary, target, interval, Int32(topN),
                    review ? 1 : 0, safe ? 1 : 0, force ? 1 : 0, runAtLoad ? 1 : 0,
                    nil, 1)
                if let result {
                    ok = dh_schedule_result_ok(result) != 0
                    errorText = readString(dh_schedule_result_error(result))
                    dh_schedule_result_destroy(result)
                }
                dh_schedule_manager_destroy(mgr)
            }
            let snapshot = queryStatusSnapshot(label: label)

            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.isScheduleBusy = false
                self.applyScheduleSnapshot(snapshot, syncForm: false)
                if ok {
                    self.scheduleError = nil
                    let detail = force
                        ? "REVIEW items go to Trash; SAFE items are permanently deleted (Time Machine gated)."
                        : "Items move to Trash (recoverable)."
                    let runNote = runAtLoad
                        ? "RunAtLoad is on, so launchd also starts a run as soon as it loads."
                        : "First run was not started automatically."
                    self.scheduleNotice = "Schedule enabled — runs every \(intervalText). \(detail) \(runNote)"
                } else {
                    self.scheduleNotice = nil
                    self.scheduleError = errorText.isEmpty ? "Could not install schedule." : errorText
                }
            }
        }
    }

    func uninstallSchedule() {
        guard !isScheduleBusy else { return }
        scheduleError = nil
        scheduleNotice = nil
        isScheduleBusy = true
        let label = kScheduleLabel

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let home = NSHomeDirectory()
            var ok = false
            var errorText = "Failed to create schedule manager."
            let mgr = dh_schedule_manager_create(home, nil, nil)
            if let mgr {
                let result = dh_schedule_uninstall(mgr, label, 1)
                if let result {
                    ok = dh_schedule_result_ok(result) != 0
                    errorText = readString(dh_schedule_result_error(result))
                    dh_schedule_result_destroy(result)
                }
                dh_schedule_manager_destroy(mgr)
            }
            let snapshot = queryStatusSnapshot(label: label)

            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.isScheduleBusy = false
                self.scheduleFormSynced = false
                self.applyScheduleSnapshot(snapshot, syncForm: true)
                if ok {
                    self.scheduleError = nil
                    self.scheduleNotice = "Automatic cleanup disabled and removed from launchd. Logs and audit history were kept."
                } else {
                    self.scheduleNotice = nil
                    self.scheduleError = errorText.isEmpty ? "Could not remove schedule." : errorText
                }
            }
        }
    }

    func runScheduledNow() {
        guard !isScheduleBusy else { return }
        isScheduleBusy = true
        scheduleError = nil
        scheduleNotice = nil
        let label = kScheduleLabel
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let home = NSHomeDirectory()
            var kicked = false
            let mgr = dh_schedule_manager_create(home, nil, nil)
            if let mgr {
                kicked = dh_schedule_kickstart(mgr, label) != 0
                dh_schedule_manager_destroy(mgr)
            }
            // Give launchd a moment to spawn the job so status reflects it.
            Thread.sleep(forTimeInterval: 0.4)
            let snapshot = queryStatusSnapshot(label: label)
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.isScheduleBusy = false
                self.applyScheduleSnapshot(snapshot, syncForm: false)
                if kicked {
                    self.scheduleNotice = "Triggered a run via launchctl kickstart. Results append to the audit and log files."
                } else {
                    self.scheduleError = "Could not kickstart the job — is the schedule enabled?"
                }
            }
        }
    }

    static func describeInterval(_ seconds: UInt32) -> String {
        switch seconds {
        case 3600: return "1 hour"
        case 21600: return "6 hours"
        case 43200: return "12 hours"
        case 86400: return "24 hours (daily)"
        case 604800: return "7 days (weekly)"
        default:
            if seconds % 3600 == 0 { return "\(seconds / 3600) hours" }
            if seconds % 60 == 0 { return "\(seconds / 60) minutes" }
            return "\(seconds) seconds"
        }
    }

    private func abbreviateHome(_ p: String) -> String {
        let home = NSHomeDirectory()
        return p.hasPrefix(home) ? "~" + p.dropFirst(home.count) : p
    }
}
