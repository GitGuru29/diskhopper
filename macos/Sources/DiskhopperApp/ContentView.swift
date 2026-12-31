import SwiftUI
import AppKit
import DiskhopperCore

private enum BrandAssets {
    static let logo: NSImage? = {
        if let url = Bundle.main.url(forResource: "logo", withExtension: "png"),
           let image = NSImage(contentsOf: url) {
            return image
        }
        if let url = Bundle.module.url(forResource: "logo", withExtension: "png"),
           let image = NSImage(contentsOf: url) {
            return image
        }
        return nil
    }()
}

private enum DetailSection: String, CaseIterable, Identifiable {
    case cleanable = "Cleanable"
    case largest = "Largest folders"
    case automation = "Automation"
    var id: String { rawValue }
}

private enum BucketFilter: String, CaseIterable, Identifiable {
    case all = "All"
    case safe = "SAFE"
    case review = "REVIEW"
    var id: String { rawValue }
}

struct ContentView: View {
    @EnvironmentObject private var model: DiskhopperModel
    @State private var confirmClean = false
    @State private var detailSection: DetailSection = .cleanable
    @State private var bucketFilter: BucketFilter = .all
    @State private var searchText = ""

    private var quickLocations: [(title: String, path: String)] {
        let home = NSHomeDirectory()
        let candidates: [(String, String)] = [
            ("Home", home),
            ("Caches", home + "/Library/Caches"),
            ("Xcode", home + "/Library/Developer"),
            (".npm", home + "/.npm"),
            (".cache", home + "/.cache"),
            ("Cargo", home + "/.cargo/registry"),
            ("Gradle", home + "/.gradle/caches"),
        ]
        var seen = Set<String>()
        return candidates.compactMap { title, path in
            var isDir: ObjCBool = false
            guard FileManager.default.fileExists(atPath: path, isDirectory: &isDir),
                  isDir.boolValue else { return nil }
            let canonical = (path as NSString).standardizingPath
            guard seen.insert(canonical).inserted else { return nil }
            return (title, path)
        }
    }

    var body: some View {
        VStack(spacing: 0) {
            brandHeader
            Divider()
            pathBar
            if model.isScanning {
                ProgressView()
                    .progressViewStyle(.linear)
                    .frame(height: 2)
            } else {
                Divider()
            }
            sectionPickerBar
            contentArea
            if model.scannedPath != nil && detailSection != .automation {
                Divider()
                actionBar
            }
        }
        .background(Color(nsColor: .windowBackgroundColor))
        .frame(minWidth: 860, minHeight: 620)
        .task {
            model.refreshScheduleStatus()
            model.refreshCliStatus()
            if model.scannedPath == nil && !model.isScanning {
                model.scanDirectory()
            }
        }
        .confirmationDialog(
            confirmTitle,
            isPresented: $confirmClean,
            titleVisibility: .visible
        ) {
            Button(confirmActionLabel, role: model.selectedPermanentCount > 0 ? .destructive : nil) {
                model.runClean()
            }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text(confirmMessage)
        }
    }

    // MARK: - Header

    private var brandHeader: some View {
        HStack(spacing: 12) {
            Group {
                if let logo = BrandAssets.logo {
                    Image(nsImage: logo)
                        .resizable()
                        .interpolation(.high)
                        .aspectRatio(contentMode: .fit)
                } else {
                    Image(systemName: "externaldrive.fill")
                        .font(.title2)
                        .foregroundStyle(.white)
                        .frame(maxWidth: .infinity, maxHeight: .infinity)
                        .background(
                            LinearGradient(colors: [.green, .teal],
                                           startPoint: .topLeading,
                                           endPoint: .bottomTrailing)
                        )
                }
            }
            .frame(width: 38, height: 38)
            .clipShape(RoundedRectangle(cornerRadius: 9, style: .continuous))
            .shadow(color: .black.opacity(0.12), radius: 2, y: 1)

            VStack(alignment: .leading, spacing: 1) {
                Text("Diskhopper")
                    .font(.title3.bold())
                Text("Safety-first storage analyzer")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Spacer()

            HStack(spacing: 6) {
                Circle()
                    .fill(model.timeMachineAvailable ? Color.green : Color.orange)
                    .frame(width: 8, height: 8)
                Text(model.timeMachineAvailable
                     ? "Time Machine ready"
                     : "Trash-only mode")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            .padding(.horizontal, 10)
            .padding(.vertical, 5)
            .background(Color(nsColor: .controlBackgroundColor))
            .clipShape(Capsule())
            .help(model.timeMachineAvailable
                  ? "A Time Machine backup destination is configured."
                  : "No Time Machine backup destination detected. Permanent deletion is disabled; SAFE items go to Trash.")
        }
        .padding(.horizontal, 20)
        .padding(.vertical, 12)
    }

    private var pathBar: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 8) {
                HStack(spacing: 6) {
                    Image(systemName: "folder")
                        .foregroundStyle(.secondary)
                    TextField("Folder path to scan (e.g. ~ or ~/Library)", text: $model.path)
                        .textFieldStyle(.plain)
                        .onSubmit { model.scanDirectory() }
                        .disabled(model.isCleaning)
                    if !model.path.isEmpty {
                        Button {
                            model.path = ""
                        } label: {
                            Image(systemName: "xmark.circle.fill")
                                .foregroundStyle(.tertiary)
                        }
                        .buttonStyle(.plain)
                        .disabled(model.isScanning)
                    }
                }
                .padding(.horizontal, 10)
                .padding(.vertical, 6)
                .background(Color(nsColor: .textBackgroundColor))
                .cornerRadius(7)
                .overlay(
                    RoundedRectangle(cornerRadius: 7)
                        .stroke(Color(nsColor: .separatorColor), lineWidth: 1)
                )

                Button {
                    model.pickFolder()
                } label: {
                    Label("Browse…", systemImage: "folder.badge.plus")
                }
                .disabled(model.isCleaning || model.isScanning)

                if model.isScanning {
                    Button("Cancel") { model.cancelScan() }
                        .keyboardShortcut(.cancelAction)
                    Button {
                        model.scanDirectory()
                    } label: {
                        Label("Restart", systemImage: "arrow.clockwise")
                    }
                } else {
                    Button {
                        model.scanDirectory()
                    } label: {
                        Label("Scan", systemImage: "arrow.clockwise")
                    }
                    .buttonStyle(.borderedProminent)
                    .disabled(model.isCleaning)
                }
            }

            ScrollView(.horizontal, showsIndicators: false) {
                HStack(spacing: 6) {
                    Text("Quick scan:")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    ForEach(quickLocations, id: \.path) { loc in
                        Button {
                            model.rescan(loc.path)
                        } label: {
                            Text(loc.title)
                                .font(.caption)
                                .padding(.horizontal, 9)
                                .padding(.vertical, 3)
                                .background(isQuickSelected(loc.path)
                                            ? Color.accentColor.opacity(0.16)
                                            : Color(nsColor: .controlBackgroundColor))
                                .foregroundStyle(isQuickSelected(loc.path) ? Color.accentColor : .primary)
                                .clipShape(Capsule())
                        }
                        .buttonStyle(.plain)
                        .disabled(model.isScanning || model.isCleaning)
                    }
                }
            }
        }
        .padding(.horizontal, 20)
        .padding(.vertical, 12)
    }

    private func isQuickSelected(_ quickPath: String) -> Bool {
        let expanded = (model.path as NSString).expandingTildeInPath
        return expanded == quickPath
    }

    // MARK: - Content

    private var sectionPickerBar: some View {
        HStack {
            Picker("Section", selection: $detailSection) {
                ForEach(DetailSection.allCases) { section in
                    Text(section.rawValue).tag(section)
                }
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .frame(width: 400)
            Spacer()
        }
        .padding(.horizontal, 20)
        .padding(.top, 10)
        .padding(.bottom, 2)
    }

    @ViewBuilder
    private var contentArea: some View {
        if detailSection == .automation {
            AutomationView()
        } else if model.scannedPath == nil {
            if model.isScanning {
                initialScanningView
            } else if let error = model.errorMessage {
                errorStateView(error)
            } else {
                emptyView
            }
        } else {
            ScrollView {
                VStack(alignment: .leading, spacing: 16) {
                    if let error = model.errorMessage {
                        errorBanner(error)
                    }
                    if let stats = model.cleanStats {
                        cleanResultBanner(stats)
                    }
                    summaryCards
                    divisionBar

                    switch detailSection {
                    case .cleanable:
                        cleanableSection
                    case .largest:
                        largestFoldersSection
                    case .automation:
                        EmptyView()
                    }

                    safetyFooter
                }
                .padding(20)
            }
        }
    }

    private var initialScanningView: some View {
        VStack(spacing: 14) {
            ProgressView()
                .controlSize(.large)
            Text("Scanning \(model.path)…")
                .font(.headline)
            Text(model.isCancelling ? "Cancelling…" : "Walking directories and checking safety rules.")
                .font(.callout)
                .foregroundStyle(.secondary)
            if !model.isCancelling {
                Button("Cancel Scan") { model.cancelScan() }
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .padding(40)
    }

    private func errorStateView(_ message: String) -> some View {
        VStack(spacing: 12) {
            Image(systemName: "exclamationmark.triangle.fill")
                .font(.system(size: 38))
                .foregroundStyle(.orange)
            Text("Couldn’t scan this path")
                .font(.headline)
            Text(message)
                .font(.callout)
                .foregroundStyle(.secondary)
                .multilineTextAlignment(.center)
                .frame(maxWidth: 460)
            Button("Scan Home Folder") {
                model.rescan(NSHomeDirectory())
            }
            .buttonStyle(.borderedProminent)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .padding(40)
    }

    private var emptyView: some View {
        VStack(spacing: 12) {
            Image(systemName: "externaldrive.badge.magnifyingglass")
                .font(.system(size: 46))
                .foregroundStyle(.secondary)
            Text("Scan a folder to see where space goes")
                .font(.headline)
            Text("Nothing is deleted automatically. REVIEW and SAFE items move to Trash by default.")
                .font(.caption)
                .foregroundStyle(.secondary)
                .multilineTextAlignment(.center)
                .frame(maxWidth: 420)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }

    private func errorBanner(_ message: String) -> some View {
        HStack(spacing: 10) {
            Image(systemName: "exclamationmark.triangle.fill")
                .foregroundStyle(.orange)
            Text(message)
                .font(.callout)
                .fixedSize(horizontal: false, vertical: true)
            Spacer()
            Button("Dismiss") { model.errorMessage = nil }
                .buttonStyle(.borderless)
        }
        .padding(12)
        .background(Color.orange.opacity(0.1))
        .cornerRadius(10)
    }

    private func cleanResultBanner(_ stats: CleanStats) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 10) {
                Image(systemName: stats.failed == 0 ? "checkmark.circle.fill" : "exclamationmark.circle.fill")
                    .font(.title3)
                    .foregroundStyle(stats.failed == 0 ? Color.green : Color.orange)
                VStack(alignment: .leading, spacing: 2) {
                    Text(cleanResultHeadline(stats))
                        .font(.headline)
                    Text(cleanResultSubtext(stats))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
                Spacer()
                if stats.usedPermanent == false && stats.succeeded > 0 {
                    Button("Open Trash") { model.openTrash() }
                        .buttonStyle(.bordered)
                }
                Button {
                    model.dismissCleanStats()
                } label: {
                    Image(systemName: "xmark")
                }
                .buttonStyle(.borderless)
            }
            if stats.failed > 0 && !stats.firstError.isEmpty {
                Text("First issue: \(stats.firstError)")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .textSelection(.enabled)
            }
        }
        .padding(12)
        .background(stats.failed == 0 ? Color.green.opacity(0.10) : Color.orange.opacity(0.10))
        .cornerRadius(10)
    }

    private var summaryCards: some View {
        HStack(spacing: 12) {
            metricCard(
                title: "Total allocated",
                value: sizeText(model.totalAllocated),
                caption: "\(model.fileCount.formatted()) files · \(model.dirCount.formatted()) folders",
                color: .blue,
                icon: "internaldrive.fill"
            )
            metricCard(
                title: "Cleanable",
                value: sizeText(model.safeBytes + model.reviewBytes),
                caption: "\(model.cleanable.count) cleanable locations",
                color: .green,
                icon: "sparkles"
            )
            metricCard(
                title: "SAFE",
                value: sizeText(model.safeBytes),
                caption: "Deterministic caches",
                color: .teal,
                icon: "checkmark.shield.fill"
            )
            metricCard(
                title: "REVIEW",
                value: sizeText(model.reviewBytes),
                caption: "Review before deleting",
                color: .orange,
                icon: "eye.fill"
            )
        }
    }

    private func metricCard(title: String, value: String, caption: String,
                            color: Color, icon: String) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 6) {
                Image(systemName: icon)
                    .foregroundStyle(color)
                    .font(.caption)
                Text(title)
                    .font(.caption)
                    .fontWeight(.medium)
                    .foregroundStyle(.secondary)
            }
            Text(value)
                .font(.title2.bold())
                .monospacedDigit()
                .lineLimit(1)
                .minimumScaleFactor(0.7)
            Text(caption)
                .font(.caption2)
                .foregroundStyle(.secondary)
                .lineLimit(1)
        }
        .padding(12)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Color(nsColor: .controlBackgroundColor))
        .cornerRadius(10)
        .overlay(
            RoundedRectangle(cornerRadius: 10)
                .stroke(color.opacity(0.2), lineWidth: 1)
        )
    }

    private var divisionBar: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("Space breakdown")
                    .font(.caption)
                    .fontWeight(.medium)
                    .foregroundStyle(.secondary)
                Spacer()
                Text("Scanned: \(model.scannedPath ?? "")")
                    .font(.caption2)
                    .foregroundStyle(.tertiary)
                    .lineLimit(1)
                    .truncationMode(.middle)
            }
            let total = max(model.safeBytes + model.reviewBytes + model.protectedBytes, 1)
            GeometryReader { proxy in
                HStack(spacing: 2) {
                    barSegment(color: .teal,
                               width: CGFloat(Double(model.safeBytes) / Double(total)) * proxy.size.width,
                               count: model.safeBytes)
                    barSegment(color: .orange,
                               width: CGFloat(Double(model.reviewBytes) / Double(total)) * proxy.size.width,
                               count: model.reviewBytes)
                    barSegment(color: .gray.opacity(0.5),
                               width: CGFloat(Double(model.protectedBytes) / Double(total)) * proxy.size.width,
                               count: model.protectedBytes)
                }
                .frame(height: 10)
            }
            .frame(height: 10)
            HStack(spacing: 16) {
                legend("SAFE", sizeText(model.safeBytes), .teal)
                legend("REVIEW", sizeText(model.reviewBytes), .orange)
                legend("PROTECTED", sizeText(model.protectedBytes), .gray)
                Spacer()
                if model.errorCount > 0 {
                    Text("\(model.errorCount) unreadable items skipped")
                        .font(.caption2)
                        .foregroundStyle(.secondary)
                }
            }
            .font(.caption)
        }
    }

    private func barSegment(color: Color, width: CGFloat, count: UInt64) -> some View {
        Group {
            if count > 0 {
                RoundedRectangle(cornerRadius: 3)
                    .fill(color)
                    .frame(width: max(width, 2), height: 10)
            }
        }
    }

    private func legend(_ name: String, _ size: String, _ color: Color) -> some View {
        HStack(spacing: 5) {
            RoundedRectangle(cornerRadius: 2).fill(color).frame(width: 8, height: 8)
            Text(name).foregroundStyle(.secondary)
            Text(size).monospacedDigit().fontWeight(.medium)
        }
    }

    private var filteredCleanable: [CleanableRow] {
        model.cleanable.filter { row in
            switch bucketFilter {
            case .all: break
            case .safe: if row.level != DhBucketSafe { return false }
            case .review: if row.level != DhBucketReview { return false }
            }
            if searchText.trimmingCharacters(in: .whitespaces).isEmpty {
                return true
            }
            let query = searchText.lowercased()
            return row.ruleName.lowercased().contains(query) ||
                   row.path.lowercased().contains(query)
        }
    }

    private var cleanableSection: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("Cleanable locations")
                    .font(.headline)
                Spacer()
                Text("\(model.cleanable.count) items · \(sizeText(model.cleanableBytes))")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            if model.cleanable.isEmpty {
                VStack(alignment: .leading, spacing: 6) {
                    Label("Nothing cleanable under this path",
                          systemImage: "checkmark.circle")
                        .font(.subheadline.weight(.medium))
                        .foregroundStyle(.green)
                    Text("Protected folders, projects, and unrecognized user files are never offered for cleanup. Try scanning Home or Library/Caches.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
                .padding(14)
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(Color(nsColor: .controlBackgroundColor))
                .cornerRadius(10)
            } else {
                HStack(spacing: 8) {
                    HStack(spacing: 5) {
                        Image(systemName: "magnifyingglass")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                        TextField("Filter by name or path…", text: $searchText)
                            .textFieldStyle(.plain)
                        if !searchText.isEmpty {
                            Button {
                                searchText = ""
                            } label: {
                                Image(systemName: "xmark.circle.fill")
                                    .font(.caption)
                                    .foregroundStyle(.secondary)
                            }
                            .buttonStyle(.plain)
                        }
                    }
                    .padding(.horizontal, 8)
                    .padding(.vertical, 4)
                    .background(Color(nsColor: .textBackgroundColor))
                    .cornerRadius(6)
                    .overlay(
                        RoundedRectangle(cornerRadius: 6)
                            .stroke(Color(nsColor: .separatorColor), lineWidth: 1)
                    )
                    .frame(maxWidth: 240)

                    Picker("Bucket", selection: $bucketFilter) {
                        ForEach(BucketFilter.allCases) { filter in
                            Text(filter.rawValue).tag(filter)
                        }
                    }
                    .pickerStyle(.segmented)
                    .labelsHidden()
                    .frame(width: 190)

                    Spacer()

                    Button("Select shown") {
                        model.selectAll(in: filteredCleanable)
                    }
                    .buttonStyle(.link)
                    .font(.caption)
                    .disabled(model.isCleaning || filteredCleanable.isEmpty)

                    Button("Deselect shown") {
                        model.deselectAll(in: filteredCleanable)
                    }
                    .buttonStyle(.link)
                    .font(.caption)
                    .disabled(model.isCleaning || filteredCleanable.isEmpty)
                }

                if filteredCleanable.isEmpty {
                    Text("No cleanable items match this filter.")
                        .font(.callout)
                        .foregroundStyle(.secondary)
                        .frame(maxWidth: .infinity, alignment: .center)
                        .padding(20)
                        .background(Color(nsColor: .controlBackgroundColor))
                        .cornerRadius(10)
                } else {
                    LazyVStack(spacing: 0) {
                        ForEach(Array(filteredCleanable.prefix(200).enumerated()), id: \.element.id) { index, row in
                            cleanableRow(row)
                            if index < min(filteredCleanable.count, 200) - 1 {
                                Divider().padding(.leading, 122)
                            }
                        }
                    }
                    .background(Color(nsColor: .controlBackgroundColor))
                    .cornerRadius(10)

                    if filteredCleanable.count > 200 {
                        Text("Showing first 200 of \(filteredCleanable.count) matching locations. Only checked items are cleaned.")
                            .font(.caption2)
                            .foregroundStyle(.secondary)
                    }
                }
            }
        }
    }

    private func cleanableRow(_ row: CleanableRow) -> some View {
        HStack(spacing: 10) {
            Toggle("", isOn: Binding(
                get: { model.isSelected(row) },
                set: { model.setSelected(row, selected: $0) }
            ))
            .labelsHidden()
            .toggleStyle(.checkbox)
            .disabled(model.isCleaning)
            .help(model.isSelected(row) ? "Exclude from cleanup" : "Include in cleanup")

            Text(sizeText(row.size))
                .font(.callout.weight(.medium))
                .monospacedDigit()
                .frame(width: 84, alignment: .trailing)

            levelBadge(row.level)

            VStack(alignment: .leading, spacing: 2) {
                Text(row.ruleName)
                    .font(.callout.weight(.medium))
                    .lineLimit(1)
                Text(abbreviate(row.path))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                    .truncationMode(.middle)
                    .textSelection(.enabled)
            }

            Spacer()

            Button {
                model.revealInFinder(row.path)
            } label: {
                Image(systemName: "arrow.up.forward.square")
                    .foregroundStyle(.secondary)
            }
            .buttonStyle(.borderless)
            .help("Reveal in Finder")
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .contentShape(Rectangle())
        .onTapGesture {
            guard !model.isCleaning else { return }
            model.toggleSelected(row)
        }
        .contextMenu {
            Button(model.isSelected(row) ? "Uncheck" : "Check") {
                model.toggleSelected(row)
            }
            Button("Select Only This") {
                model.selectedPaths = [row.path]
            }
            Divider()
            Button("Reveal in Finder") { model.revealInFinder(row.path) }
            Button("Scan This Folder") { model.rescan(row.path) }
                .disabled(model.isCleaning)
            Button("Copy Path") {
                NSPasteboard.general.clearContents()
                NSPasteboard.general.setString(row.path, forType: .string)
            }
        }
    }

    private var largestFoldersSection: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("Largest folders inside scanned location")
                    .font(.headline)
                Spacer()
                Text("Click Scan to drill in")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            if model.largestDirs.isEmpty {
                Text("No subfolders found.")
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .padding(14)
            } else {
                LazyVStack(spacing: 0) {
                    ForEach(Array(model.largestDirs.enumerated()), id: \.element.id) { index, row in
                        largestRow(row, maxSize: model.largestDirs.first?.size ?? 1)
                        if index < model.largestDirs.count - 1 {
                            Divider().padding(.leading, 48)
                        }
                    }
                }
                .background(Color(nsColor: .controlBackgroundColor))
                .cornerRadius(10)
            }
        }
    }

    private func largestRow(_ row: LargestDirRow, maxSize: UInt64) -> some View {
        HStack(spacing: 10) {
            Image(systemName: "folder.fill")
                .font(.title3)
                .foregroundStyle(row.level == DhBucketSafe ? Color.teal :
                                 row.level == DhBucketReview ? Color.orange : Color.gray)
            VStack(alignment: .leading, spacing: 2) {
                HStack(spacing: 6) {
                    Text(row.name)
                        .font(.callout.weight(.medium))
                        .lineLimit(1)
                    if row.label != row.name && row.level != DhBucketProtected {
                        Text(row.label)
                            .font(.caption2)
                            .foregroundStyle(.secondary)
                            .lineLimit(1)
                    }
                }
                GeometryReader { geo in
                    ZStack(alignment: .leading) {
                        Capsule().fill(Color.secondary.opacity(0.12))
                        Capsule()
                            .fill(row.level == DhBucketSafe ? Color.teal.opacity(0.6) :
                                  row.level == DhBucketReview ? Color.orange.opacity(0.6) : Color.gray.opacity(0.4))
                            .frame(width: max(2, geo.size.width * CGFloat(Double(row.size) / Double(max(maxSize, 1)))))
                    }
                }
                .frame(height: 4)
            }

            Text(sizeText(row.size))
                .font(.callout.weight(.medium))
                .monospacedDigit()
                .frame(width: 84, alignment: .trailing)

            Button {
                model.rescan(row.path)
            } label: {
                Text("Scan")
                    .font(.caption)
            }
            .buttonStyle(.bordered)
            .controlSize(.small)
            .disabled(model.isScanning || model.isCleaning)

            Button {
                model.revealInFinder(row.path)
            } label: {
                Image(systemName: "arrow.up.forward.square")
                    .foregroundStyle(.secondary)
            }
            .buttonStyle(.borderless)
            .help("Reveal in Finder")
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 10)
        .contextMenu {
            Button("Scan This Folder") { model.rescan(row.path) }
            Button("Reveal in Finder") { model.revealInFinder(row.path) }
        }
    }

    private func levelBadge(_ level: Int32) -> some View {
        let isSafe = level == DhBucketSafe
        return Text(isSafe ? "SAFE" : "REVIEW")
            .font(.caption2.weight(.bold))
            .padding(.horizontal, 6)
            .padding(.vertical, 2)
            .background((isSafe ? Color.teal : Color.orange).opacity(0.14))
            .foregroundStyle(isSafe ? Color.teal : Color.orange)
            .clipShape(Capsule())
            .frame(width: 60)
    }

    private var safetyFooter: some View {
        HStack(spacing: 18) {
            Label("Protected paths refused at delete time", systemImage: "lock.shield")
            Label("Symlinks never deleted", systemImage: "point.3.connected.trianglepath.dotted")
            Button {
                model.revealAuditLog()
            } label: {
                Label("Audit log: ~/.diskhopper/audit.log", systemImage: "doc.text.magnifyingglass")
            }
            .buttonStyle(.link)
            Spacer()
        }
        .font(.caption2)
        .foregroundStyle(.secondary)
        .padding(.top, 4)
    }

    // MARK: - Bottom action bar

    private var actionBar: some View {
        HStack(spacing: 16) {
            VStack(alignment: .leading, spacing: 2) {
                Text(model.selectedCount == 0
                     ? "No items selected"
                     : "\(model.selectedCount) of \(model.cleanable.count) items · \(sizeText(model.selectedBytes))")
                    .font(.headline)
                Text(actionDetailText)
                    .font(.caption)
                    .foregroundStyle(model.selectedPermanentCount > 0 ? Color.red : Color.secondary)
            }

            Spacer()

            if model.permanentSafe || model.hasSelectedSafe {
                Toggle("Delete SAFE permanently", isOn: $model.permanentSafe)
                    .toggleStyle(.checkbox)
                    .disabled(!model.timeMachineAvailable || !model.hasSelectedSafe || model.isCleaning)
                    .help(model.timeMachineAvailable
                          ? "Bypasses Trash for checked SAFE items only. REVIEW items always go to Trash."
                          : "Requires a Time Machine backup destination.")
            }

            Button {
                confirmClean = true
            } label: {
                HStack(spacing: 6) {
                    if model.isCleaning {
                        ProgressView()
                            .controlSize(.small)
                    }
                    Text(model.isCleaning ? "Cleaning…" : cleanButtonLabel)
                }
            }
            .buttonStyle(.borderedProminent)
            .tint(model.selectedPermanentCount > 0 ? Color.red : Color.accentColor)
            .controlSize(.large)
            .keyboardShortcut(.defaultAction)
            .disabled(model.isCleaning || model.isScanning || model.selectedCount == 0)
        }
        .padding(.horizontal, 20)
        .padding(.vertical, 12)
        .background(Color(nsColor: .controlBackgroundColor))
    }

    private var cleanButtonLabel: String {
        if model.selectedPermanentCount > 0 {
            return "Clean \(model.selectedCount) Item\(model.selectedCount == 1 ? "" : "s")…"
        }
        return model.selectedCount == 0
            ? "Move to Trash…"
            : "Move \(model.selectedCount) to Trash…"
    }

    private var actionDetailText: String {
        if model.isCleaning { return "Moving selected items — results will refresh automatically." }
        if model.selectedCount == 0 { return "Check items above to include them in cleanup." }
        if model.selectedPermanentCount > 0 {
            return "\(model.selectedPermanentCount) SAFE deleted permanently; \(model.selectedTrashCount) moved to Trash."
        }
        return "Selected items go to Trash (recoverable from Finder)."
    }

    private var confirmTitle: String {
        model.selectedPermanentCount > 0 ? "Clean with permanent deletion?" : "Move selected items to Trash?"
    }

    private var confirmActionLabel: String {
        if model.selectedPermanentCount > 0 { return "Clean \(model.selectedCount) Items" }
        return "Move \(model.selectedCount) to Trash"
    }

    private var confirmMessage: String {
        var lines: [String] = []
        if model.selectedTrashCount > 0 {
            lines.append("• \(model.selectedTrashCount) items will be moved to Trash (recoverable in Finder).")
        }
        if model.selectedPermanentCount > 0 {
            lines.append("• \(model.selectedPermanentCount) SAFE items will be permanently deleted, bypassing Trash.")
            lines.append("Time Machine backup destination is present. Permanent deletion cannot be undone.")
        }
        return lines.joined(separator: "\n")
    }

    private func cleanResultHeadline(_ stats: CleanStats) -> String {
        if stats.failed == 0 && stats.planned == 0 {
            return "Nothing needed cleaning"
        }
        if stats.failed == 0 {
            return stats.usedPermanent
                ? "Cleaned \(stats.succeeded) items (\(sizeText(stats.bytesFreed)))"
                : "Moved \(stats.succeeded) items (\(sizeText(stats.bytesFreed))) to Trash"
        }
        return "\(stats.succeeded) of \(stats.planned) items cleaned"
    }

    private func cleanResultSubtext(_ stats: CleanStats) -> String {
        var parts: [String] = []
        parts.append("Reclaimed \(sizeText(stats.bytesFreed))")
        if stats.failed > 0 {
            parts.append("\(stats.failed) skipped or failed (left untouched)")
        }
        if !stats.usedPermanent && stats.succeeded > 0 {
            parts.append("items are in Trash until you empty it")
        }
        if !model.isScanning {
            parts.append("results refreshed")
        } else {
            parts.append("refreshing…")
        }
        return parts.joined(separator: " · ")
    }

    private func sizeText(_ bytes: UInt64) -> String {
        bytes.formatted(.byteCount(style: .file))
    }

    private func abbreviate(_ path: String) -> String {
        let home = NSHomeDirectory()
        if path.hasPrefix(home) {
            return "~" + path.dropFirst(home.count)
        }
        return path
    }
}
