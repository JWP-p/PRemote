import CoreGraphics
import Foundation

@main @MainActor
struct WindowRecoveryCheck {
    static func main() async throws {
        let preview = CGRect(x: 20, y: 200, width: 55, height: 140)
        let phone = CGRect(x: 350, y: 33, width: 480, height: 980)
        precondition(!Desktop.canCapture(preview))
        precondition(Desktop.canCapture(phone))

        let display = CGSize(width: 1440, height: 900)
        let portrait = Desktop.viewportSize(width: 1080, height: 2340, keyboard: false, landscape: false, available: display)
        let landscape = Desktop.viewportSize(width: 2340, height: 1080, keyboard: false, landscape: true, available: display)
        let editing = Desktop.viewportSize(width: 2340, height: 540, keyboard: true, landscape: true, available: display)
        precondition(portrait.height > portrait.width && abs(portrait.width / portrait.height - 1080.0 / 2340) < 0.01)
        precondition(landscape.width > landscape.height && abs(landscape.width / landscape.height - 2340.0 / 1080) < 0.01)
        precondition(abs(editing.width - landscape.width) < 5 && editing.height < landscape.height)

        // A temporarily tiny or hidden dedicated window can disappear from
        // ScreenCaptureKit while remaining registered with WindowServer or AX.
        precondition(!Desktop.newWindowAllowed(screenKitHasWindow: true, windowServerHasWindow: false,
                                              accessibilityHasWindow: false))
        precondition(!Desktop.newWindowAllowed(screenKitHasWindow: false, windowServerHasWindow: true,
                                              accessibilityHasWindow: false))
        precondition(!Desktop.newWindowAllowed(screenKitHasWindow: false, windowServerHasWindow: false,
                                              accessibilityHasWindow: true))
        precondition(!Desktop.newWindowAllowed(screenKitHasWindow: false, windowServerHasWindow: nil,
                                              accessibilityHasWindow: false))
        precondition(Desktop.newWindowAllowed(screenKitHasWindow: false, windowServerHasWindow: false,
                                             accessibilityHasWindow: false))
        let hidden: [String: Any] = [
            kCGWindowNumber as String: CGWindowID(92), kCGWindowOwnerPID as String: pid_t(26),
            kCGWindowIsOnscreen as String: false
        ]
        let completeInventory = [hidden]
        let existing = Desktop.windowRecord(id: 92, pid: 26, in: completeInventory) != nil
        precondition(existing && !Desktop.newWindowAllowed(screenKitHasWindow: false, windowServerHasWindow: existing,
                                                            accessibilityHasWindow: false))
        precondition(Desktop.windowRecord(id: 92, pid: 27, in: completeInventory) == nil)

        // The Mac reported two late windows after launch and a New Window command.
        // The focused new window resolves that persisted request, even with both IDs still present.
        let lateWindows: Set<CGWindowID> = [7974, 7985]
        precondition(NewWindowDiscovery.candidate(lateWindows, identified: lateWindows, focused: 7985, isStartup: false) == 7985)
        precondition(NewWindowDiscovery.candidate(lateWindows, identified: lateWindows, focused: 7968, isStartup: false) == nil)
        precondition(NewWindowDiscovery.candidate(lateWindows, identified: [7974], focused: nil, isStartup: true) == 7974)
        precondition(NewWindowDiscovery.candidate([7974], identified: [], focused: nil, isStartup: true) == nil)
        precondition(NewWindowDiscovery.candidate([7974], identified: [], focused: 7974, isStartup: true) == 7974)
        precondition(NewWindowDiscovery.candidate([7974], identified: [], focused: nil, isStartup: false) == 7974)
        var startup = NewWindowDiscovery()
        for _ in 0..<6 {
            precondition(startup.observe(nil, allInventoriesEmpty: true, observationSettled: false) == .waiting)
        }
        precondition(startup.observe(7974, allInventoriesEmpty: false, observationSettled: true) == .waiting)
        precondition(startup.observe(7985, allInventoriesEmpty: false, observationSettled: true) == .waiting)
        precondition(startup.observe(7985, allInventoriesEmpty: false, observationSettled: true) == .select(7985))
        var finishedWithoutWindow = NewWindowDiscovery()
        for _ in 0..<3 {
            precondition(finishedWithoutWindow.observe(nil, allInventoriesEmpty: true, observationSettled: true) == .waiting)
        }
        precondition(finishedWithoutWindow.observe(nil, allInventoriesEmpty: false, observationSettled: true) == .waiting)
        for _ in 0..<3 {
            precondition(finishedWithoutWindow.observe(nil, allInventoriesEmpty: true, observationSettled: true) == .waiting)
        }
        precondition(finishedWithoutWindow.observe(nil, allInventoriesEmpty: true, observationSettled: true) == .confirmedAbsent)

        let internalDisplay = DesktopSpace.DisplayLayout(display: 1, active: 77, ordered: [10, 77, 14])
        let externalDisplay = DesktopSpace.DisplayLayout(display: 2, active: 40, ordered: [40, 51])
        let displays = [externalDisplay, internalDisplay]
        let hiddenDesktop = DesktopSpace.location(for: [10], in: displays)
        precondition(hiddenDesktop?.layout.display == 1 && hiddenDesktop?.index == 0 && hiddenDesktop?.isActive == false)
        let externalDesktop = DesktopSpace.location(for: [51], in: displays)
        precondition(externalDesktop?.layout.display == 2 && externalDesktop?.index == 1)
        let reordered = DesktopSpace.DisplayLayout(display: 1, active: 10, ordered: [77, 10, 14])
        let revealedDesktop = DesktopSpace.location(for: [10], in: [reordered, externalDisplay])!
        precondition(hiddenDesktop?.isSameDesktop(as: revealedDesktop) == true && revealedDesktop.isActive)
        precondition(externalDesktop?.isSameDesktop(as: revealedDesktop) == false)
        precondition(DesktopSpace.location(for: [77], in: displays)?.isActive == true)
        precondition(DesktopSpace.location(for: [10, 77], in: displays) == nil)
        precondition(DesktopSpace.location(for: [36], in: displays) == nil)
        let duplicateDesktop = DesktopSpace.DisplayLayout(display: 3, active: 10, ordered: [10, 12])
        precondition(DesktopSpace.location(for: [10], in: displays + [duplicateDesktop]) == nil)
        let invalidLayout = DesktopSpace.DisplayLayout(display: 1, active: 77, ordered: [10, 77, 10])
        precondition(DesktopSpace.location(for: [10], in: [invalidLayout]) == nil)

        precondition(WindowGeometryRecovery.shouldExitBlockingFullScreen(originalVisible: false,
                                                                          focusedIsOriginal: false, focusedIsFullScreen: true))
        precondition(!WindowGeometryRecovery.shouldExitBlockingFullScreen(originalVisible: true,
                                                                           focusedIsOriginal: false, focusedIsFullScreen: true))
        precondition(!WindowGeometryRecovery.shouldExitBlockingFullScreen(originalVisible: false,
                                                                           focusedIsOriginal: true, focusedIsFullScreen: true))
        precondition(!WindowGeometryRecovery.shouldExitBlockingFullScreen(originalVisible: false,
                                                                           focusedIsOriginal: false, focusedIsFullScreen: false))

        let marker = Desktop.Marker(id: 731, process: 26, launched: Date(timeIntervalSince1970: 0),
                                    phoneSize: nil, desktop: nil, title: nil)
        let recorded = try JSONDecoder().decode(Desktop.Marker.self, from: JSONEncoder().encode(marker))
        precondition(recorded.id == 731 && recorded.process == 26)
        precondition(recorded.phoneSize == nil && recorded.desktop == nil)

        let legacy = #"{"id":41,"process":26,"launched":0,"phoneSize":[480,980],"desktop":[[350,33],[1294,970]]}"#
        let old = try JSONDecoder().decode(Desktop.Marker.self, from: Data(legacy.utf8))
        precondition(old.id == 41 && old.phoneSize == phone.size && old.desktop?.width == 1294)

        var attempts = 0
        var fellBack = false
        let fallback: CGWindowID = try await WindowGeometryRecovery.prepare(standard: {
            attempts += 1
            throw WindowGeometryFailure.resizeFailed
        }, original: {
            precondition(attempts == 1 && fellBack)
            return marker.id
        }, onFallback: { fellBack = true })
        precondition(fallback == marker.id)

        let recovered: CGWindowID = try await WindowGeometryRecovery.prepare(standard: {
            return marker.id
        }, original: {
            preconditionFailure("A usable sized connection should skip fallback")
        }, onFallback: { preconditionFailure("A usable connection should skip fallback") })
        precondition(recovered == marker.id)

        do {
            let _: CGWindowID = try await WindowGeometryRecovery.prepare(standard: {
                throw RemoteError.authentication
            }, original: {
                preconditionFailure("Failed window authentication cannot trigger fallback")
            }, onFallback: { preconditionFailure("Authentication cannot trigger fallback") })
            preconditionFailure("Authentication error should reach the caller")
        } catch RemoteError.authentication {}

        do {
            let _: CGWindowID = try await WindowGeometryRecovery.prepare(standard: {
                throw WindowGeometryFailure.fullScreenExitFailed
            }, original: {
                preconditionFailure("A full-screen failure must not start an original-size stream")
            }, onFallback: { preconditionFailure("Full-screen must be settled before sizing") })
            preconditionFailure("Full-screen failure should reach the caller")
        } catch WindowGeometryFailure.fullScreenExitFailed {}

        var pauseCount = 0
        var exitRequests = 0
        try await WindowGeometryRecovery.leaveFullScreen(
            state: { pauseCount < 2 },
            request: {
                exitRequests += 1
                return true
            },
            visible: { pauseCount >= 4 },
            allowed: { true },
            pause: { pauseCount += 1 })
        precondition(exitRequests == 1 && pauseCount == 4)

        var focusSamples = 0
        try await WindowGeometryRecovery.leaveFullScreen(
            state: { focusSamples == 0 }, request: { true },
            visible: { [1, 3, 4].contains(focusSamples) }, allowed: { true }, confirmations: 2,
            pause: { focusSamples += 1 })
        precondition(focusSamples == 4)

        try await WindowGeometryRecovery.leaveFullScreen(
            state: { false },
            request: { preconditionFailure("The already windowed app must not be toggled") },
            visible: { false },
            allowed: { true },
            pause: { preconditionFailure("Windowed apps must not wait for full-screen") })

        do {
            try await WindowGeometryRecovery.leaveFullScreen(
                state: { true }, request: { false }, visible: { false }, allowed: { true },
                pause: { preconditionFailure("A rejected request must not wait for animation") })
            preconditionFailure("A rejected full-screen exit must reach the caller")
        } catch WindowGeometryFailure.fullScreenExitFailed {}

        print("Startup-window selection, hidden-window identity, desktop matching, fullscreen transition, and geometry checks passed.")
    }
}
