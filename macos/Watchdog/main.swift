import AppKit
import Foundation

@main
@MainActor
struct PRemoteWatchdog {
    static func main() async {
        let executable = URL(fileURLWithPath: CommandLine.arguments[0]).resolvingSymlinksInPath()
        let app = executable.deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
        guard Bundle(url: app)?.bundleIdentifier == "app.premote.mac" else { return }
        while !Task.isCancelled {
            let desktop = (CGSessionCopyCurrentDictionary() as? [String: Any])?["kCGSessionLoginDoneKey"] as? Bool
            let running = NSRunningApplication.runningApplications(withBundleIdentifier: "app.premote.mac")
                .contains { $0.bundleURL?.standardizedFileURL == app.standardizedFileURL }
            if desktop == true && !running && FileManager.default.fileExists(atPath: app.path) {
                let config = NSWorkspace.OpenConfiguration()
                config.activates = false
                config.addsToRecentItems = false
                _ = try? await NSWorkspace.shared.openApplication(at: app, configuration: config)
            }
            try? await Task.sleep(for: .seconds(6))
        }
    }
}
