import AppKit
import Foundation
import DiskhopperCore

private typealias DhHandle = UnsafeMutableRawPointer

/// ARC wrappers guarantee C handles outlive any background task using them and
/// are freed exactly once, on whichever thread releases the last reference.
private final class EngineBox: @unchecked Sendable {
    let ptr: DhHandle
    init(_ ptr: DhHandle) { self.ptr = ptr }
    deinit { dh_engine_destroy(ptr) }
}

private final class ScanBox: @unchecked Sendable {
    let ptr: DhHandle
    init(_ ptr: DhHandle) { self.ptr = ptr }
    deinit { dh_scan_destroy(ptr) }
}

private final class TokenBox: @unchecked Sendable {
    let ptr: DhHandle
    init(_ ptr: DhHandle) { self.ptr = ptr }
    func cancel() { dh_cancel_token_cancel(ptr) }
    deinit { dh_cancel_token_destroy(ptr) }
}

struct CleanableRow: Identifiable {
    let id: Int
    let path: String
    let ruleId: String
    let ruleName: String
    let level: Int32
    let size: UInt64
}

struct LargestDirRow: Identifiable {
    let id: Int
    let name: String
    let path: String
    let label: String
    let size: UInt64
    let level: Int32
}

struct CleanStats {
    var planned: Int
    var succeeded: Int
    var failed: Int
    var bytesFreed: UInt64
    var bytesFailed: UInt64
    var firstError: String
    var usedPermanent: Bool
}

@MainActor
final class DiskhopperModel: ObservableObject {
    @Published var path: String = NSHomeDirectory()
    @Published var isScanning = false
    @Published var isCancelling = false
    @Published var isCleaning = false
    @Published var errorMessage: String?
    @Published var cleanStats: CleanStats?

    @Published var scannedPath: String?
    @Published var totalApparent: UInt64 = 0
    @Published var totalAllocated: UInt64 = 0
    @Published var fileCount: UInt64 = 0
    @Published var dirCount: UInt64 = 0
    @Published var symlinkCount: UInt64 = 0
    @Published var errorCount: UInt64 = 0

    @Published var safeBytes: UInt64 = 0
    @Published var reviewBytes: UInt64 = 0
    @Published var protectedBytes: UInt64 = 0

    @Published var cleanable: [CleanableRow] = []
    @Published var largestDirs: [LargestDirRow] = []
    @Published var selectedPaths: Set<String> = []

    @Published var permanentSafe = false

    // Automation (launchd schedule + CLI install) state
    @Published var scheduleStatus: ScheduleStatusInfo?
    @Published var isScheduleBusy = false
    @Published var scheduleError: String?
    @Published var scheduleNotice: String?
    @Published var scheduleFormSynced = false
    @Published var scheduleInterval: UInt32 = 86400
    @Published var scheduleTarget: String = NSHomeDirectory()
    @Published var scheduleTopN = 10
    @Published var scheduleCleanReview = true
    @Published var scheduleCleanSafe = false
    @Published var scheduleForce = false
    @Published var scheduleRunAtLoad = false

    @Published var cliInstalled = false
    @Published var cliSymlinkTarget = ""
    @Published var cliInPathHint = false
    @Published var cliMessage: String?
    @Published var cliMessageIsError = false

    private var engineBox: EngineBox?
    private var pendingScan: ScanBox?
    private var activeToken: TokenBox?
    private var scanGeneration: UInt64 = 0
    private var preserveSelectionOnNextScan = false

    var timeMachineAvailable: Bool {
        dh_time_machine_available() != 0
    }

    init() {
        if let ptr = dh_engine_create(NSHomeDirectory()) {
            engineBox = EngineBox(ptr)
        }
    }

    func rescan(_ target: String) {
        guard !isCleaning else { return }
        path = target
        scanDirectory()
    }

    func scanDirectory(preserveSelection: Bool = false) {
        guard !isCleaning else { return }
        guard let engineBox else {
            errorMessage = "Scanner engine unavailable"
            return
        }

        let target = (path as NSString).expandingTildeInPath
        if target.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            errorMessage = "Enter a folder path to scan."
            return
        }

        // Cancel any previous in-flight scan and supersede its callbacks.
        activeToken?.cancel()
        scanGeneration &+= 1
        let generation = scanGeneration

        guard let rawToken = dh_cancel_token_create() else {
            errorMessage = "Unable to start scan"
            return
        }
        let token = TokenBox(rawToken)
        activeToken = token
        isScanning = true
        isCancelling = false
        errorMessage = nil
        preserveSelectionOnNextScan = preserveSelection

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let scan = dh_scan_with_cancel(engineBox.ptr, target, 0, token.ptr)
            let scanVal: UInt? = scan.map { UInt(bitPattern: $0) }

            DispatchQueue.main.async { [weak self] in
                guard let self else {
                    if let scanVal, let ptr = UnsafeMutableRawPointer(bitPattern: scanVal) {
                        dh_scan_destroy(ptr)
                    }
                    return
                }
                self.finishScan(generation: generation, scanVal: scanVal, token: token)
            }
        }
    }

    private func finishScan(generation: UInt64, scanVal: UInt?, token: TokenBox) {
        let isCurrent = (generation == scanGeneration)
        if isCurrent {
            if activeToken === token {
                activeToken = nil
            }
            isScanning = false
            isCancelling = false
        }

        guard let scanVal, let scanPtr = UnsafeMutableRawPointer(bitPattern: scanVal) else {
            if isCurrent {
                preserveSelectionOnNextScan = false
                errorMessage = "Scanning failed to start."
            }
            return
        }
        let box = ScanBox(scanPtr)

        guard isCurrent else { return }

        if dh_scan_was_cancelled(box.ptr) != 0 {
            preserveSelectionOnNextScan = false
            return // User cancelled; keep previous results intact.
        }

        let error = String(cString: dh_scan_error(box.ptr))
        guard error.isEmpty else {
            preserveSelectionOnNextScan = false
            errorMessage = error
            return
        }

        pendingScan = box

        scannedPath = String(cString: dh_scan_root(box.ptr))
        totalApparent = dh_scan_apparent(box.ptr)
        totalAllocated = dh_scan_allocated(box.ptr)
        fileCount = dh_scan_files(box.ptr)
        dirCount = dh_scan_dirs(box.ptr)
        symlinkCount = dh_scan_symlinks(box.ptr)
        errorCount = dh_scan_errors(box.ptr)
        safeBytes = dh_scan_bucket_bytes(box.ptr, DhBucketSafe)
        reviewBytes = dh_scan_bucket_bytes(box.ptr, DhBucketReview)
        protectedBytes = dh_scan_bucket_bytes(box.ptr, DhBucketProtected)
        cleanable = parseCleanable(box.ptr)
        largestDirs = parseLargest(box.ptr)

        let availablePaths = Set(cleanable.map { $0.path })
        if preserveSelectionOnNextScan {
            selectedPaths.formIntersection(availablePaths)
        } else {
            selectedPaths = availablePaths
        }
        preserveSelectionOnNextScan = false

        if !timeMachineAvailable && permanentSafe {
            permanentSafe = false
        }
    }

    func cancelScan() {
        guard isScanning, let token = activeToken else { return }
        isCancelling = true
        token.cancel()
    }

    func pickFolder() {
        guard !isCleaning else { return }
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.allowsMultipleSelection = false
        panel.prompt = "Scan"
        panel.directoryURL = URL(fileURLWithPath: (path as NSString).expandingTildeInPath)
        if panel.runModal() == .OK, let url = panel.url {
            path = url.path
            scanDirectory()
        }
    }

    private func parseCleanable(_ scan: DhHandle) -> [CleanableRow] {
        var rows: [CleanableRow] = []
        for bucket in [DhBucketReview, DhBucketSafe] {
            let count = dh_scan_cleanable_count(scan, bucket)
            for index in 0..<count {
                guard let path = dh_scan_cleanable_path(scan, bucket, index),
                      let ruleId = dh_scan_cleanable_rule_id(scan, bucket, index),
                      let ruleName = dh_scan_cleanable_rule_name(scan, bucket, index)
                else { continue }
                rows.append(CleanableRow(
                    id: rows.count,
                    path: String(cString: path),
                    ruleId: String(cString: ruleId),
                    ruleName: String(cString: ruleName),
                    level: bucket,
                    size: dh_scan_cleanable_size(scan, bucket, index)
                ))
            }
        }
        rows.sort { $0.size > $1.size }
        return rows
    }

    private func parseLargest(_ scan: DhHandle) -> [LargestDirRow] {
        let count = Int(dh_scan_largest_count(scan))
        var rows: [LargestDirRow] = []
        for index in 0..<count {
            guard let name = dh_scan_largest_name(scan, index),
                  let path = dh_scan_largest_path(scan, index),
                  let label = dh_scan_largest_label(scan, index)
            else { continue }
            rows.append(LargestDirRow(
                id: index,
                name: String(cString: name),
                path: String(cString: path),
                label: String(cString: label),
                size: dh_scan_largest_bytes(scan, index),
                level: Int32(dh_scan_largest_level(scan, index))
            ))
        }
        return rows
    }

    var cleanableBytes: UInt64 {
        cleanable.reduce(0) { $0 + $1.size }
    }

    var safeRowsCount: Int {
        cleanable.filter { $0.level == DhBucketSafe }.count
    }

    var reviewRowsCount: Int {
        cleanable.filter { $0.level == DhBucketReview }.count
    }

    func isSelected(_ row: CleanableRow) -> Bool {
        selectedPaths.contains(row.path)
    }

    func setSelected(_ row: CleanableRow, selected: Bool) {
        if selected {
            selectedPaths.insert(row.path)
        } else {
            selectedPaths.remove(row.path)
        }
    }

    func toggleSelected(_ row: CleanableRow) {
        setSelected(row, selected: !selectedPaths.contains(row.path))
    }

    func selectAll(in rows: [CleanableRow]) {
        selectedPaths.formUnion(rows.map { $0.path })
    }

    func deselectAll(in rows: [CleanableRow]) {
        selectedPaths.subtract(rows.map { $0.path })
    }

    private func isWithin(_ path: String, _ base: String) -> Bool {
        path == base || path.hasPrefix(base.hasSuffix("/") ? base : base + "/")
    }

    /// Mirrors dh_clean_items ordering (REVIEW claimed first, then non-overlapping
    /// SAFE items) so UI counts match what the cleaner will actually process.
    private var effectiveSelection: (trash: [CleanableRow], delete: [CleanableRow]) {
        var trash: [CleanableRow] = []
        var delete: [CleanableRow] = []
        var claimed: [String] = []
        let chosen = cleanable.filter { selectedPaths.contains($0.path) }

        for row in chosen where row.level == DhBucketReview {
            if claimed.contains(where: { isWithin(row.path, $0) }) { continue }
            trash.append(row)
            claimed.append(row.path)
        }
        for row in chosen where row.level == DhBucketSafe {
            if claimed.contains(where: { isWithin(row.path, $0) }) { continue }
            claimed.append(row.path)
            if permanentSafe {
                delete.append(row)
            } else {
                trash.append(row)
            }
        }
        return (trash, delete)
    }

    var selectedCount: Int {
        let plan = effectiveSelection
        return plan.trash.count + plan.delete.count
    }

    var selectedBytes: UInt64 {
        let plan = effectiveSelection
        return (plan.trash + plan.delete).reduce(0) { $0 + $1.size }
    }

    var selectedTrashCount: Int {
        effectiveSelection.trash.count
    }

    var selectedPermanentCount: Int {
        effectiveSelection.delete.count
    }

    var hasSelectedSafe: Bool {
        cleanable.contains { $0.level == DhBucketSafe && selectedPaths.contains($0.path) }
    }

    func runClean() {
        let paths = effectiveSelection
        let requestedPaths = paths.trash + paths.delete
        guard let scanBox = pendingScan, !isCleaning, !requestedPaths.isEmpty else { return }

        if selectedPermanentCount > 0 && !timeMachineAvailable {
            errorMessage = "Permanent deletion requires a Time Machine backup destination."
            permanentSafe = false
            return
        }

        isCleaning = true
        errorMessage = nil

        let auditDirectory = NSHomeDirectory() + "/.diskhopper"
        try? FileManager.default.createDirectory(
            atPath: auditDirectory, withIntermediateDirectories: true)
        let auditPath = auditDirectory + "/audit.log"

        let permanent = selectedPermanentCount > 0 ? 1 : 0
        let pathStrings = requestedPaths.map { $0.path }

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            var allocations: [UnsafeMutablePointer<CChar>] = []
            defer { for ptr in allocations { free(ptr) } }
            let buffer = UnsafeMutablePointer<UnsafePointer<CChar>?>.allocate(
                capacity: max(pathStrings.count, 1))
            defer { buffer.deallocate() }
            for (index, string) in pathStrings.enumerated() {
                if let dup = strdup(string) {
                    allocations.append(dup)
                    buffer[index] = UnsafePointer(dup)
                } else {
                    buffer[index] = nil
                }
            }

            var stats = CleanStats(
                planned: 0, succeeded: 0, failed: 1, bytesFreed: 0,
                bytesFailed: 0, firstError: "Cleaning failed to start.",
                usedPermanent: permanent != 0
            )
            if let result = dh_clean_items(scanBox.ptr, buffer, pathStrings.count,
                                           Int32(permanent), auditPath) {
                stats = CleanStats(
                    planned: Int(dh_clean_planned(result)),
                    succeeded: Int(dh_clean_succeeded(result)),
                    failed: Int(dh_clean_failed(result)),
                    bytesFreed: dh_clean_bytes_freed(result),
                    bytesFailed: dh_clean_bytes_failed(result),
                    firstError: String(cString: dh_clean_first_error(result)),
                    usedPermanent: permanent != 0
                )
                dh_clean_destroy(result)
            }

            DispatchQueue.main.async { [weak self] in
                self?.finishClean(stats)
            }
        }
    }

    private func finishClean(_ stats: CleanStats) {
        isCleaning = false
        cleanStats = stats
        // Refresh automatically while keeping any still-valid selection.
        scanDirectory(preserveSelection: true)
    }

    func dismissCleanStats() {
        cleanStats = nil
    }

    func openTrash() {
        NSWorkspace.shared.open(URL(fileURLWithPath: NSHomeDirectory() + "/.Trash"))
    }

    func revealAuditLog() {
        let path = NSHomeDirectory() + "/.diskhopper/audit.log"
        if FileManager.default.fileExists(atPath: path) {
            NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: path)])
        } else {
            errorMessage = "No cleanup has been run yet — audit log will appear at \(path) after the first clean."
        }
    }

    func revealInFinder(_ path: String) {
        NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: path)])
    }
}
