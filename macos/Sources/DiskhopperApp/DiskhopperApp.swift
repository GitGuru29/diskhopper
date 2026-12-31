import SwiftUI

@main
struct DiskhopperApp: App {
    @StateObject private var model = DiskhopperModel()

    var body: some Scene {
        WindowGroup("Diskhopper") {
            ContentView()
                .environmentObject(model)
                .frame(minWidth: 860, minHeight: 620)
        }
        .defaultSize(width: 1040, height: 740)
        .commands {
            CommandGroup(after: .sidebar) {
                Button("Scan Folder…") {
                    model.pickFolder()
                }
                .keyboardShortcut("o", modifiers: .command)
                .disabled(model.isCleaning)

                Button("Rescan") {
                    model.scanDirectory()
                }
                .keyboardShortcut("r", modifiers: .command)
                .disabled(model.isCleaning)
            }
        }
    }
}
