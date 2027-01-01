import SwiftUI
import AppKit
import DiskhopperCore

struct AutomationView: View {
    @EnvironmentObject private var model: DiskhopperModel
    @State private var confirmEnable = false
    @State private var confirmDisable = false

    @State private var customIntervalText: String = "2h"

    private let intervalOptions: [(label: String, seconds: UInt32)] = [
        ("1 hour", 3600),
        ("6 hours", 21600),
        ("12 hours", 43200),
        ("Daily", 86400),
        ("Weekly", 604800),
    ]

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                cliCard
                scheduleCard
                safetyStrip
            }
            .padding(20)
        }
        .onAppear {
            model.refreshScheduleStatus()
            model.refreshCliStatus()
        }
        .confirmationDialog(
            model.scheduleStatus?.loaded == true ? "Update automatic cleanup?" : "Enable automatic cleanup?",
            isPresented: $confirmEnable,
            titleVisibility: .visible
        ) {
            Button(model.scheduleStatus?.loaded == true ? "Update Schedule" : "Enable Schedule",
                   role: model.scheduleForce ? .destructive : nil) {
                model.applySchedule()
            }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text(scheduleConfirmMessage)
        }
        .confirmationDialog(
            "Disable automatic cleanup?",
            isPresented: $confirmDisable,
            titleVisibility: .visible
        ) {
            Button("Disable & Remove", role: .destructive) {
                model.uninstallSchedule()
            }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text("This unloads com.diskhopper.auto from launchd and removes its plist from ~/Library/LaunchAgents. Your files, Trash, logs, and audit history are not touched.")
        }
    }

    // MARK: - CLI card

    private var cliCard: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 8) {
                Image(systemName: "terminal.fill")
                    .foregroundStyle(.teal)
                Text("Command-line tool")
                    .font(.headline)
                Spacer()
                statusPill(model.cliInstalled ? "Installed" : "Not in ~/.local/bin",
                           color: model.cliInstalled ? .green : .gray)
            }

            Text("Use `diskhopper` in Terminal for scan, report, clean, and schedule. The CLI ships inside Diskhopper.app and is linked into ~/.local/bin — no administrator password needed.")
                .font(.callout)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            VStack(alignment: .leading, spacing: 4) {
                if model.cliInstalled {
                    labeledLine("Link:", "~/.local/bin/diskhopper")
                    if !model.cliSymlinkTarget.isEmpty && model.cliSymlinkTarget != model.cliInstallPath {
                        labeledLine("Points to:", abbreviate(model.cliSymlinkTarget))
                    }
                }
                let source = model.cliSourceBinaryPath
                if source.isEmpty {
                    Label("Bundled CLI not found. Launch Diskhopper.app built with scripts/build_macos_app.sh.",
                          systemImage: "exclamationmark.triangle.fill")
                        .font(.caption)
                        .foregroundStyle(.orange)
                } else {
                    labeledLine("CLI binary:", abbreviate(source))
                }
            }

            if model.cliInstalled && !model.cliInPathHint {
                Text("If `diskhopper` isn't found in Terminal, ~/.local/bin isn't in your shell's PATH yet. Use \"Copy PATH command\" below and paste it into Terminal (or append it to ~/.zshrc).")
                    .font(.caption)
                    .foregroundStyle(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }

            HStack(spacing: 10) {
                Button {
                    model.installCli()
                } label: {
                    Label(model.cliInstalled ? "Re-link CLI" : "Install CLI",
                          systemImage: model.cliInstalled ? "arrow.triangle.2.circlepath" : "link")
                }
                .buttonStyle(.borderedProminent)
                .disabled(model.cliSourceBinaryPath.isEmpty)

                Button("Copy PATH command") { model.copyCliPathExport() }
                    .buttonStyle(.bordered)
                    .help("Copy: export PATH=\"$HOME/.local/bin:$PATH\"")

                if model.cliInstalled {
                    Button("Remove Link") { model.uninstallCliLink() }
                        .buttonStyle(.borderless)
                        .foregroundStyle(.secondary)
                }

                Spacer()

                Button {
                    NSPasteboard.general.clearContents()
                    NSPasteboard.general.setString("diskhopper report ~ --top 10", forType: .string)
                } label: {
                    Label("Copy sample command", systemImage: "doc.on.doc")
                        .font(.caption)
                }
                .buttonStyle(.borderless)
                .foregroundStyle(.secondary)
                .help("Copies: diskhopper report ~ --top 10")
            }

            if let msg = model.cliMessage {
                inlineBanner(msg, isError: model.cliMessageIsError) {
                    model.cliMessage = nil
                }
            }
        }
        .cardStyle()
    }

    // MARK: - Schedule card

    private var scheduleCard: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 8) {
                Image(systemName: "clock.arrow.circlepath")
                    .foregroundStyle(.green)
                Text("Automatic cleanup (launchd)")
                    .font(.headline)
                Spacer()
                statusPill(statusBadgeText, color: statusBadgeColor)
                Button {
                    model.refreshScheduleStatus()
                } label: {
                    Image(systemName: "arrow.clockwise")
                        .font(.caption)
                }
                .buttonStyle(.borderless)
                .disabled(model.isScheduleBusy)
                .help("Refresh schedule status")
            }

            if let st = model.scheduleStatus, st.plistExists {
                installedSummary(st)
            }

            Divider()

            Text("Schedule settings")
                .font(.subheadline.weight(.semibold))

            Picker("Run every", selection: $model.scheduleInterval) {
                ForEach(availableIntervalOptions, id: \.seconds) { option in
                    Text(option.label).tag(option.seconds)
                }
            }
            .pickerStyle(.segmented)
            .disabled(model.isScheduleBusy)

            HStack(spacing: 8) {
                Text("Custom interval:")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                TextField("e.g. 30m, 2h, 7d", text: $customIntervalText)
                    .textFieldStyle(.roundedBorder)
                    .frame(width: 140)
                    .disabled(model.isScheduleBusy)
                Button("Apply") {
                    if let seconds = Self.parseInterval(customIntervalText) {
                        model.scheduleInterval = seconds
                        model.scheduleError = nil
                    } else {
                        model.scheduleError = "Invalid interval. Use seconds or s/m/h/d (minimum 5 minutes), e.g. 30m, 12h, 7d."
                    }
                }
                .buttonStyle(.bordered)
                .disabled(model.isScheduleBusy)
                Text("Current: \(DiskhopperModel.describeInterval(model.scheduleInterval))")
                    .font(.caption2)
                    .foregroundStyle(.secondary)
                Spacer()
            }

            HStack(spacing: 8) {
                Text("Folder:")
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .frame(width: 54, alignment: .leading)
                TextField("Folder to clean (e.g. ~ or ~/Library/Caches)", text: $model.scheduleTarget)
                    .textFieldStyle(.roundedBorder)
                    .font(.callout)
                    .disabled(model.isScheduleBusy)
                Button("Use scan path") {
                    model.scheduleTarget = model.path
                }
                .buttonStyle(.borderless)
                .font(.caption)
                .help("Use the folder currently in the scan bar")
                .disabled(model.path.trimmingCharacters(in: .whitespaces).isEmpty || model.isScheduleBusy)
                Button("Browse…") { browseScheduleFolder() }
                    .disabled(model.isScheduleBusy)
            }

            HStack(spacing: 22) {
                Toggle("Include REVIEW items", isOn: $model.scheduleCleanReview)
                    .toggleStyle(.checkbox)
                    .disabled(model.isScheduleBusy)
                Toggle("Include SAFE caches", isOn: Binding(
                    get: { model.scheduleCleanSafe },
                    set: { newValue in
                        model.scheduleCleanSafe = newValue
                        if !newValue { model.scheduleForce = false }
                    }
                ))
                .toggleStyle(.checkbox)
                .disabled(model.isScheduleBusy)
                Spacer()
            }

            HStack(spacing: 22) {
                Toggle("Run on load / login (RunAtLoad)", isOn: $model.scheduleRunAtLoad)
                    .toggleStyle(.checkbox)
                    .disabled(model.isScheduleBusy)
                    .help("When enabled, launchd starts a cleanup run immediately on load as well as on the timer.")

                Spacer()

                Text("Max items/run:")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                Picker("", selection: $model.scheduleTopN) {
                    ForEach([10, 25, 50, 100], id: \.self) { n in
                        Text("\(n)").tag(n)
                    }
                }
                .labelsHidden()
                .frame(width: 72)
                .disabled(model.isScheduleBusy)
            }

            VStack(alignment: .leading, spacing: 4) {
                Toggle("Permanently delete SAFE items (bypass Trash)", isOn: Binding(
                    get: { model.scheduleForce },
                    set: { newValue in
                        model.scheduleForce = newValue
                        if newValue { model.scheduleCleanSafe = true }
                    }
                ))
                .toggleStyle(.checkbox)
                .disabled(!model.timeMachineAvailable || model.isScheduleBusy)

                Text(model.timeMachineAvailable
                     ? "Only affects SAFE items — REVIEW always goes to Trash. Time Machine is checked on every run."
                     : "Requires a Time Machine backup destination (not detected). Without it, everything moves to Trash.")
                    .font(.caption2)
                    .foregroundStyle(model.scheduleForce ? Color.orange : Color.secondary)
            }

            if !model.scheduleCleanReview && !model.scheduleCleanSafe {
                Text("Select at least one category (REVIEW or SAFE).")
                    .font(.caption)
                    .foregroundStyle(.orange)
            }

            if let error = model.scheduleError {
                inlineBanner(error, isError: true) { model.scheduleError = nil }
            }
            if let notice = model.scheduleNotice {
                inlineBanner(notice, isError: false) { model.scheduleNotice = nil }
            }

            HStack(spacing: 10) {
                if model.isScheduleBusy {
                    ProgressView()
                        .controlSize(.small)
                }

                Button {
                    confirmEnable = true
                } label: {
                    Text(model.scheduleStatus?.loaded == true
                         ? "Update Schedule" : "Enable Automatic Cleanup")
                }
                .buttonStyle(.borderedProminent)
                .tint(model.scheduleForce ? .orange : .accentColor)
                .disabled(model.isScheduleBusy || model.cliSourceBinaryPath.isEmpty ||
                          (!model.scheduleCleanReview && !model.scheduleCleanSafe))

                if model.scheduleStatus?.loaded == true {
                    Button("Run Now") { model.runScheduledNow() }
                        .buttonStyle(.bordered)
                        .disabled(model.isScheduleBusy)
                        .help("Trigger one run right now via launchctl kickstart -k")
                }

                if model.scheduleStatus?.plistExists == true || model.scheduleStatus?.loaded == true {
                    Button("Disable & Remove") { confirmDisable = true }
                        .buttonStyle(.bordered)
                        .foregroundStyle(.red)
                        .disabled(model.isScheduleBusy)
                }

                Spacer()

                Menu("Logs & files") {
                    Button("Reveal audit log") { model.revealScheduleAuditLog() }
                    Button("Reveal plist") { model.revealSchedulePlist() }
                    Button("Reveal log files") { model.revealScheduleLogs() }
                }
                .menuStyle(.borderlessButton)
                .fixedSize()
                .font(.caption)
            }
        }
        .cardStyle()
    }

    private func installedSummary(_ st: ScheduleStatusInfo) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 8) {
                Circle()
                    .fill(st.loaded ? (st.running ? Color.blue : Color.green) : Color.orange)
                    .frame(width: 7, height: 7)
                Text(st.loaded
                     ? (st.running ? "Running right now (pid \(st.pid))" : "Loaded in launchd — active")
                     : "Plist written, but job is not loaded")
                    .font(.callout.weight(.medium))
                Spacer()
                if st.hasLastExitCode {
                    Text("Last exit: \(st.lastExitCode)")
                        .font(.caption)
                        .foregroundStyle(st.lastExitCode == 0 ? Color.secondary : Color.red)
                }
            }

            let cats = st.cleanReview ? (st.cleanSafe ? "REVIEW + SAFE" : "REVIEW") : "SAFE only"
            Text("Target: \(abbreviate(st.target))  ·  Every \(DiskhopperModel.describeInterval(UInt32(clamping: st.intervalSeconds)))  ·  \(cats)  ·  top \(st.topN > 0 ? st.topN : 10)")
                .font(.caption)
                .foregroundStyle(.secondary)
                .lineLimit(2)

            Text(st.force
                 ? "Mode: --force enabled (SAFE deleted permanently, REVIEW → Trash)"
                 : "Mode: moves items to Trash (recoverable)")
                .font(.caption)
                .foregroundStyle(st.force ? Color.orange : Color.secondary)

            if !st.program.isEmpty {
                Text("Binary: \(abbreviate(st.program))")
                    .font(.caption2)
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                    .truncationMode(.middle)
                    .textSelection(.enabled)
            }

            ForEach(st.warnings, id: \.self) { warning in
                Label(warning, systemImage: "exclamationmark.triangle.fill")
                    .font(.caption)
                    .foregroundStyle(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Color(nsColor: .textBackgroundColor))
        .cornerRadius(8)
    }

    private var statusBadgeText: String {
        guard let st = model.scheduleStatus else { return "Checking…" }
        if st.loaded { return st.running ? "Running" : "Enabled" }
        if st.plistExists { return "Not loaded" }
        return "Off"
    }

    private var statusBadgeColor: Color {
        guard let st = model.scheduleStatus else { return .gray }
        if st.loaded { return .green }
        if st.plistExists { return .orange }
        return .gray
    }

    private var scheduleConfirmMessage: String {
        var lines: [String] = []
        let target = abbreviate(model.scheduleTarget)
        lines.append("• Folder: \(target)")
        lines.append("• Runs every \(DiskhopperModel.describeInterval(model.scheduleInterval)), up to \(model.scheduleTopN) items per run.")
        let cats = model.scheduleCleanReview
            ? (model.scheduleCleanSafe ? "REVIEW + SAFE" : "REVIEW only")
            : "SAFE only"
        lines.append("• Categories: \(cats).")
        if model.scheduleForce {
            lines.append("• SAFE items will be PERMANENTLY deleted (no Trash). REVIEW items still go to Trash. Time Machine is required on every run.")
        } else {
            lines.append("• All selected items move to Trash (recoverable from Finder).")
        }
        lines.append("• Uses binary: \(abbreviate(model.cliSourceBinaryPath))")
        if model.scheduleRunAtLoad {
            lines.append("• RunAtLoad is ON: launchd starts a run immediately on load, then repeats on the timer.")
        } else {
            lines.append("• The timer is loaded now, but NO cleanup runs immediately. Use \"Run Now\" to trigger one.")
        }
        return lines.joined(separator: "\n")
    }

    // MARK: - Helpers

    private var availableIntervalOptions: [(label: String, seconds: UInt32)] {
        if intervalOptions.contains(where: { $0.seconds == model.scheduleInterval }) {
            return intervalOptions
        }
        return intervalOptions + [(DiskhopperModel.describeInterval(model.scheduleInterval), model.scheduleInterval)]
    }

    static func parseInterval(_ raw: String) -> UInt32? {
        let s = raw.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        guard !s.isEmpty else { return nil }
        let (numStr, mult): (String, UInt64)
        if s.hasSuffix("s") { numStr = String(s.dropLast()); mult = 1 }
        else if s.hasSuffix("m") { numStr = String(s.dropLast()); mult = 60 }
        else if s.hasSuffix("h") { numStr = String(s.dropLast()); mult = 3600 }
        else if s.hasSuffix("d") { numStr = String(s.dropLast()); mult = 86400 }
        else { numStr = s; mult = 1 }
        guard let n = UInt64(numStr), n > 0 else { return nil }
        let seconds = n * mult
        guard seconds >= 300 && seconds <= UInt64(UInt32.max) else { return nil }
        return UInt32(seconds)
    }

    private var safetyStrip: some View {
        HStack(spacing: 18) {
            Label("Protected folders refused", systemImage: "lock.shield")
            Label("Symlinks never followed for deletion", systemImage: "point.3.connected.trianglepath.dotted")
            Label("Every action written to audit log", systemImage: "doc.text")
            Spacer()
        }
        .font(.caption2)
        .foregroundStyle(.secondary)
    }

    private func statusPill(_ text: String, color: Color) -> some View {
        Text(text)
            .font(.caption2.weight(.semibold))
            .padding(.horizontal, 8)
            .padding(.vertical, 3)
            .background(color.opacity(0.14))
            .foregroundStyle(color == .gray ? Color.secondary : color)
            .clipShape(Capsule())
    }

    private func labeledLine(_ label: String, _ value: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 6) {
            Text(label)
                .font(.caption)
                .foregroundStyle(.secondary)
                .frame(width: 62, alignment: .leading)
            Text(value)
                .font(.caption.monospaced())
                .lineLimit(1)
                .truncationMode(.middle)
                .textSelection(.enabled)
        }
    }

    private func inlineBanner(_ message: String, isError: Bool,
                              dismiss: @escaping () -> Void) -> some View {
        HStack(alignment: .top, spacing: 8) {
            Image(systemName: isError ? "exclamationmark.triangle.fill" : "checkmark.circle.fill")
                .foregroundStyle(isError ? .orange : .green)
            Text(message)
                .font(.callout)
                .fixedSize(horizontal: false, vertical: true)
                .textSelection(.enabled)
            Spacer()
            Button("Dismiss", action: dismiss)
                .buttonStyle(.borderless)
                .font(.caption)
        }
        .padding(10)
        .background((isError ? Color.orange : Color.green).opacity(0.1))
        .cornerRadius(8)
    }

    private func abbreviate(_ p: String) -> String {
        let home = NSHomeDirectory()
        return p.hasPrefix(home) ? "~" + p.dropFirst(home.count) : p
    }

    private func browseScheduleFolder() {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.allowsMultipleSelection = false
        panel.prompt = "Choose"
        let expanded = (model.scheduleTarget as NSString).expandingTildeInPath
        if FileManager.default.fileExists(atPath: expanded) {
            panel.directoryURL = URL(fileURLWithPath: expanded)
        }
        if panel.runModal() == .OK, let url = panel.url {
            model.scheduleTarget = url.path
        }
    }
}

private extension View {
    func cardStyle() -> some View {
        self
            .padding(14)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(Color(nsColor: .controlBackgroundColor))
            .cornerRadius(10)
            .overlay(
                RoundedRectangle(cornerRadius: 10)
                    .stroke(Color(nsColor: .separatorColor).opacity(0.5), lineWidth: 1)
            )
    }
}
