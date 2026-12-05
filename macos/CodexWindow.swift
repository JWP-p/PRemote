import AppKit
import ApplicationServices
import Carbon
import CryptoKit
import OSLog
import ScreenCaptureKit
import Security

enum WindowGeometryFailure: LocalizedError {
    case recordedWindowNotRestored, spaceSwitchFailed, resizeFailed, unstableSize, fullScreenExitFailed, fullScreenTransitionTimedOut
    case blockingFullScreenExitFailed, blockingFullScreenTransitionTimedOut

    var errorDescription: String? {
        switch self {
        case .recordedWindowNotRestored: return "原专用窗还没有恢复到可采集状态"
        case .spaceSwitchFailed: return "Mac 未能切到原专用窗所在的桌面"
        case .resizeFailed: return "暂时无法调整专用窗口尺寸"
        case .unstableSize: return "原专用窗的尺寸尚未稳定"
        case .fullScreenExitFailed: return "无法退出原专用窗的全屏。请在 Mac 上退出全屏后重连"
        case .fullScreenTransitionTimedOut: return "原专用窗未完成退出全屏。请在 Mac 上确认窗口可见后重连"
        case .blockingFullScreenExitFailed: return "Mac 当前聚焦的窗口无法退出全屏"
        case .blockingFullScreenTransitionTimedOut: return "等待当前窗口回到普通桌面并获得焦点超时"
        }
    }
}

@MainActor
enum WindowGeometryRecovery {
    static func shouldExitBlockingFullScreen(originalVisible: Bool, focusedIsOriginal: Bool,
                                            focusedIsFullScreen: Bool) -> Bool {
        !originalVisible && !focusedIsOriginal && focusedIsFullScreen
    }

    static func prepare<T>(standard: () async throws -> T, original: () async throws -> T,
                           onFallback: () -> Void) async throws -> T {
        try Task.checkCancellation()
        do { return try await standard() }
        catch WindowGeometryFailure.resizeFailed, WindowGeometryFailure.unstableSize {
            try Task.checkCancellation()
            onFallback()
            return try await original()
        }
    }

    static func leaveFullScreen(state: () -> Bool?, request: () -> Bool, visible: () -> Bool,
                                allowed: () -> Bool, confirmations: Int = 1, pause: () async throws -> Void = {
                                    try await Task.sleep(for: .milliseconds(125))
                                }) async throws {
        try Task.checkCancellation()
        guard allowed() else { throw RemoteError.authentication }
        guard state() == true else { return }
        guard request() else { throw WindowGeometryFailure.fullScreenExitFailed }
        var confirmed = 0
        for _ in 0..<28 {
            try Task.checkCancellation()
            guard allowed() else { throw RemoteError.authentication }
            confirmed = state() == false && visible() ? confirmed + 1 : 0
            if confirmed >= confirmations { return }
            try await pause()
        }
        throw WindowGeometryFailure.fullScreenTransitionTimedOut
    }
}

struct NewWindowDiscovery {
    enum Result: Equatable { case waiting, select(CGWindowID), confirmedAbsent }

    private var lastCandidate: CGWindowID?
    private var emptySamples = 0

    static func candidate(_ newIDs: Set<CGWindowID>, identified: Set<CGWindowID>,
                          focused: CGWindowID?, isStartup: Bool) -> CGWindowID? {
        if let focused, newIDs.contains(focused) { return focused }
        let standardWindows = identified.intersection(newIDs)
        if standardWindows.count == 1 { return standardWindows.first }
        if !isStartup, newIDs.count == 1 { return newIDs.first }
        return nil
    }

    mutating func observe(_ candidate: CGWindowID?, allInventoriesEmpty: Bool, observationSettled: Bool) -> Result {
        let repeated = candidate != nil && candidate == lastCandidate
        lastCandidate = candidate
        if repeated, let candidate { return .select(candidate) }
        emptySamples = allInventoriesEmpty ? emptySamples + 1 : 0
        return observationSettled && emptySamples >= 4 ? .confirmedAbsent : .waiting
    }
}

@MainActor
enum Desktop {
    static let bundle = "com.openai.codex"
    private static let log = Logger(subsystem: "app.premote.mac", category: "window")
    private static let fullScreenAttribute = "AXFullScreen"
    private static let markerKey = "codex-window"
    private static let creationKey = "codex-creating"
    private static let minimum = CGSize(width: 240, height: 180)
    private struct Registration {
        let captureID: CGWindowID
        let pid: pid_t
        let start: Date
        let window: AXUIElement
    }
    private static var registration: Registration?
    private static var awaitingAX: (CGWindowID, [AXUIElement])?
    private static var previousAX: (Date, [AXUIElement])?
    private static var launchTask: Task<NSRunningApplication, Error>?

    private struct Creation: Codable {
        let process: pid_t
        let launched: Date
        let previous: Set<CGWindowID>
        let accessibleCount: Int
        let requestedAt: Date
        var isStartup: Bool? = nil
    }

    struct Marker: Codable {
        let id: CGWindowID
        let process: pid_t
        let launched: Date
        var phoneSize: CGSize?
        var desktop: CGRect?
        var title: Data?
        var awaitingFirstFrame: Bool? = nil
    }

    struct Recovery {
        let valid: () -> Bool
        let allowNewWindow: Bool
        let switchingSpace: () -> Void
        let leavingFullScreen: () -> Void
        let leavingBlockingFullScreen: () -> Void
        let startingCodex: () -> Void
        let openingNewWindow: () -> Void
    }

    private struct FocusedWindow {
        let process: NSRunningApplication
        let launched: Date
        let element: AXUIElement
        let id: CGWindowID

        var pid: pid_t { process.processIdentifier }

        func matches(_ marker: Marker) -> Bool {
            id == marker.id && pid == marker.process && launched == marker.launched
        }
    }

    static var unlocked: Bool {
        guard let state = CGSessionCopyCurrentDictionary() as? [String: Any] else { return false }
        let console = (state["kCGSSessionOnConsoleKey"] ?? state["kCGSessionOnConsoleKey"]) as? Bool
        return console == true && (state["kCGSessionLoginDoneKey"] as? Bool) == true &&
            (state["CGSSessionScreenIsLocked"] as? Bool) != true
    }

    static var lockedForCurrentUser: Bool {
        guard let state = CGSessionCopyCurrentDictionary() as? [String: Any] else { return false }
        let console = (state["kCGSSessionOnConsoleKey"] ?? state["kCGSessionOnConsoleKey"]) as? Bool
        let uid = (state["kCGSSessionUserIDKey"] ?? state["kCGSessionUserIDKey"]) as? NSNumber
        return console == true && uid?.uint32Value == getuid() &&
            (state["kCGSessionLoginDoneKey"] as? Bool) == true &&
            (state["CGSSessionScreenIsLocked"] as? Bool) == true
    }

    static func get(_ element: AXUIElement, _ attribute: String) -> CFTypeRef? {
        var result: CFTypeRef?
        guard AXUIElementCopyAttributeValue(element, attribute as CFString, &result) == .success else { return nil }
        return result
    }

    static func item(_ element: AXUIElement, _ attribute: String) -> AXUIElement? {
        guard let result = get(element, attribute), CFGetTypeID(result) == AXUIElementGetTypeID() else { return nil }
        return unsafeBitCast(result, to: AXUIElement.self)
    }

    static func list(_ element: AXUIElement, _ attribute: String) -> [AXUIElement] {
        get(element, attribute) as? [AXUIElement] ?? []
    }

    static func title(_ element: AXUIElement) -> String { get(element, kAXTitleAttribute) as? String ?? "" }

    static func isFullScreen(_ element: AXUIElement) -> Bool {
        (get(element, fullScreenAttribute) as? Bool) == true
    }

    static func bounds(_ element: AXUIElement) -> CGRect? {
        guard let point = get(element, kAXPositionAttribute), let size = get(element, kAXSizeAttribute),
              CFGetTypeID(point) == AXValueGetTypeID(), CFGetTypeID(size) == AXValueGetTypeID() else { return nil }
        var origin = CGPoint.zero
        var dimensions = CGSize.zero
        guard AXValueGetValue(unsafeBitCast(point, to: AXValue.self), .cgPoint, &origin),
              AXValueGetValue(unsafeBitCast(size, to: AXValue.self), .cgSize, &dimensions) else { return nil }
        return CGRect(origin: origin, size: dimensions)
    }

    static func records() -> [[String: Any]] {
        windowRecords(.optionOnScreenOnly) ?? []
    }

    static func windowRecords(_ scope: CGWindowListOption) -> [[String: Any]]? {
        CGWindowListCopyWindowInfo([scope, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]]
    }

    static func windowID(_ row: [String: Any]) -> CGWindowID? { row[kCGWindowNumber as String] as? CGWindowID }

    static func bounds(_ row: [String: Any]) -> CGRect? {
        guard let dictionary = row[kCGWindowBounds as String] as? NSDictionary else { return nil }
        return CGRect(dictionaryRepresentation: dictionary as CFDictionary)
    }

    static func screenBounds(id: CGWindowID, pid: pid_t) -> CGRect? {
        guard let row = windowRecord(id: id, pid: pid, in: records()),
              row[kCGWindowLayer as String] as? Int == 0 else { return nil }
        return bounds(row)
    }

    private static func focusedWindow() -> FocusedWindow? {
        guard let process = NSWorkspace.shared.frontmostApplication, process.isActive,
              process.activationPolicy == .regular, process.processIdentifier != getpid(),
              let launched = process.launchDate else { return nil }
        let pid = process.processIdentifier
        let app = AXUIElementCreateApplication(pid)
        guard let element = item(app, kAXFocusedWindowAttribute),
              (get(element, kAXRoleAttribute) as? String) == kAXWindowRole else { return nil }
        var owner: pid_t = 0
        guard AXUIElementGetPid(element, &owner) == .success, owner == pid else { return nil }
        if let subrole = get(element, kAXSubroleAttribute) as? String, subrole != kAXStandardWindowSubrole { return nil }
        let id: CGWindowID
        if let exactID = DesktopSpace.windowID(for: element) {
            guard screenBounds(id: exactID, pid: pid) != nil else { return nil }
            id = exactID
        } else {
            guard let frame = bounds(element) else { return nil }
            let matches = records().filter { row in
                row[kCGWindowOwnerPID as String] as? pid_t == pid &&
                    row[kCGWindowLayer as String] as? Int == 0 &&
                    bounds(row).map { approximately($0, frame, tolerance: 3) } == true
            }.compactMap(windowID)
            guard matches.count == 1, let matched = matches.first else { return nil }
            id = matched
        }
        guard DesktopSpace.location(for: id)?.isActive != false else { return nil }
        return FocusedWindow(process: process, launched: launched, element: element, id: id)
    }

    static func windowRecord(id: CGWindowID, pid: pid_t, in rows: [[String: Any]]) -> [String: Any]? {
        rows.first { windowID($0) == id && $0[kCGWindowOwnerPID as String] as? pid_t == pid }
    }

    static func codeRequirement() throws -> SecRequirement {
        let policy = "anchor apple generic and identifier \"\(bundle)\" and certificate leaf[subject.OU] = \"2DC432GLL2\""
        var required: SecRequirement?
        guard SecRequirementCreateWithString(policy as CFString, [], &required) == errSecSuccess, let required
        else { throw RemoteError.authentication }
        return required
    }

    private static func start(recovery: Recovery?) async throws -> NSRunningApplication {
        if let launchTask { return try await launchTask.value }
        let required = try codeRequirement()
        let running = {
            NSRunningApplication.runningApplications(withBundleIdentifier: bundle).first {
                !$0.isTerminated && validate($0, requirement: required)
            }
        }
        if let running = running() { return running }
        guard recovery?.allowNewWindow != false else { throw RemoteError.unavailable("Codex 已退出，请重新连接窗口") }
        guard let url = NSWorkspace.shared.urlForApplication(withBundleIdentifier: bundle) else {
            throw RemoteError.unavailable("未在此 Mac 上检测到官方 Codex")
        }
        var disk: SecStaticCode?
        guard SecStaticCodeCreateWithPath(url as CFURL, [], &disk) == errSecSuccess, let disk,
              SecStaticCodeCheckValidity(disk, [], required) == errSecSuccess else { throw RemoteError.authentication }
        if let recovery, recovery.allowNewWindow {
            try await leaveBlockingFullScreen(keeping: nil, recovery: recovery)
            guard recovery.valid() else { throw RemoteError.authentication }
        }
        if let launchTask { return try await launchTask.value }
        if let running = running() { return running }
        let configuration = NSWorkspace.OpenConfiguration()
        configuration.activates = true
        let requestedAt = Date()
        // A reconnect can arrive while Launch Services is still opening Codex.
        let task = Task {
            defer { launchTask = nil }
            log.notice("正在启动已验证的 Codex")
            let process = try await NSWorkspace.shared.openApplication(at: url, configuration: configuration)
            guard validate(process, requirement: required), let launched = process.launchDate else {
                throw RemoteError.authentication
            }
            if launched >= requestedAt {
                let creation = Creation(process: process.processIdentifier, launched: launched, previous: [],
                                        accessibleCount: 0, requestedAt: requestedAt, isStartup: true)
                UserDefaults.standard.set(try JSONEncoder().encode(creation), forKey: creationKey)
                previousAX = nil
            }
            return process
        }
        launchTask = task
        return try await task.value
    }

    private static func validate(_ app: NSRunningApplication, requirement: SecRequirement) -> Bool {
        var guest: SecCode?
        return app.bundleIdentifier == bundle && SecCodeCopyGuestWithAttributes(nil,
            [kSecGuestAttributePid as String: app.processIdentifier] as CFDictionary, [], &guest) == errSecSuccess &&
            guest.map { SecCodeCheckValidity($0, [], requirement) == errSecSuccess } == true
    }

    private static func inventory(for pid: pid_t) async throws -> [SCWindow] {
        let content = try await SCShareableContent.excludingDesktopWindows(true, onScreenWindowsOnly: false)
        return content.windows.filter { $0.owningApplication?.processID == pid && $0.windowLayer == 0 }
    }

    private static func windows(for pid: pid_t) async throws -> [SCWindow] {
        try await inventory(for: pid).filter { canCapture($0.frame) }
    }

    static func canCapture(_ frame: CGRect) -> Bool {
        frame.width.isFinite && frame.height.isFinite && frame.width >= minimum.width && frame.height >= minimum.height
    }

    private static func canStream(_ frame: CGRect, originalSize: Bool) -> Bool {
        if !originalSize { return canCapture(frame) }
        return frame.width.isFinite && frame.height.isFinite && frame.width >= 4 && frame.height >= 4
    }

    static func viewportSize(width: Int, height: Int, keyboard: Bool, landscape: Bool, available: CGSize) -> CGSize {
        let maxAspect: CGFloat = landscape ? (keyboard ? 4 : 3) : (keyboard ? 3 : 1.25)
        let aspect = min(maxAspect, max(0.25, CGFloat(width) / CGFloat(height)))
        let widthLimit: CGFloat = landscape ? 960 : (keyboard ? 490 : 500)
        let availableWidth = min(available.width - 10, widthLimit)
        let targetHeight = min(available.height - 8, availableWidth / aspect)
        let height = max(minimum.height, targetHeight.rounded(.down))
        let width = max(minimum.width, min(availableWidth, (height * aspect).rounded(.down)))
        return CGSize(width: width, height: height)
    }

    static func newWindowAllowed(screenKitHasWindow: Bool, windowServerHasWindow: Bool?, accessibilityHasWindow: Bool) -> Bool {
        !screenKitHasWindow && windowServerHasWindow == false && !accessibilityHasWindow
    }

    fileprivate static func approximately(_ a: CGRect, _ b: CGRect, tolerance: CGFloat = 7) -> Bool {
        abs(a.minX - b.minX) <= tolerance && abs(a.minY - b.minY) <= tolerance &&
        abs(a.width - b.width) <= tolerance && abs(a.height - b.height) <= tolerance
    }

    private static func digestTitle(_ title: String?) -> Data? {
        guard let name = title?.trimmingCharacters(in: .whitespacesAndNewlines).lowercased(),
              !["", "codex", "chatgpt", "new window", "new chat", "untitled", "新建窗口", "新对话"].contains(name)
        else { return nil }
        return Data(SHA256.hash(data: Data(name.utf8)))
    }

    fileprivate static func mark(_ marker: Marker) {
        UserDefaults.standard.set(try? JSONEncoder().encode(marker), forKey: markerKey)
    }

    private static func storedMarker() -> Marker? {
        UserDefaults.standard.data(forKey: markerKey).flatMap { try? JSONDecoder().decode(Marker.self, from: $0) }
    }

    private static func restoreCandidate(_ saved: Marker, windows: [SCWindow]) -> SCWindow? {
        if let size = saved.phoneSize {
            let portrait = windows.filter {
                canCapture($0.frame) && $0.frame.width / $0.frame.height < 0.8 &&
                    abs($0.frame.width - size.width) <= 8 && abs($0.frame.height - size.height) <= 8
            }
            if portrait.count == 1 { return portrait.first }
        }
        guard let title = saved.title, let desktop = saved.desktop else { return nil }
        let remembered = windows.filter { digestTitle($0.title) == title && approximately($0.frame, desktop) }
        return remembered.count == 1 ? remembered.first : nil
    }

    private static func entries(_ element: AXUIElement, depth: Int) -> [AXUIElement] {
        guard depth > 0 else { return [] }
        let children = Array(list(element, kAXChildrenAttribute).prefix(100))
        return children + children.flatMap { entries($0, depth: depth - 1) }
    }

    static func activate(_ process: NSRunningApplication, app: AXUIElement) {
        if process.isActive { return }
        if process.isHidden { process.unhide() }
        if NSApp.isActive {
            NSApp.mainMenu?.cancelTrackingWithoutAnimation()
            NSApp.yieldActivation(to: process)
        }
        _ = AXUIElementSetAttributeValue(app, kAXFrontmostAttribute as CFString, kCFBooleanTrue)
        process.activate()
    }

    private static func cancelMenu(_ item: AXUIElement) {
        for menu in list(item, kAXChildrenAttribute) where
            (get(menu, kAXRoleAttribute) as? String) == kAXMenuRole {
            _ = AXUIElementPerformAction(menu, kAXCancelAction as CFString)
        }
    }

    private static func pressMenuEntry(in menu: AXUIElement, process: NSRunningApplication,
                                       valid: () -> Bool = { true },
                                       matching: (AXUIElement) -> Bool) async throws -> AXError? {
        guard unlocked, process.isActive, valid() else { return nil }
        defer { cancelMenu(menu) }
        _ = AXUIElementPerformAction(menu, kAXPressAction as CFString)
        for _ in 0..<4 {
            try await Task.sleep(for: .milliseconds(90))
            guard unlocked, process.isActive, valid() else { return nil }
            let matches = entries(menu, depth: 3).filter {
                (get($0, kAXRoleAttribute) as? String) == kAXMenuItemRole &&
                    matching($0) && (get($0, kAXEnabledAttribute) as? Bool) == true
            }
            if matches.count > 1 { return nil }
            if let entry = matches.first, valid() { return AXUIElementPerformAction(entry, kAXPressAction as CFString) }
        }
        return nil
    }

    static func dismissBlockingMenu(app: AXUIElement, process: NSRunningApplication) {
        guard unlocked, process.isActive,
              records().contains(where: {
                  $0[kCGWindowOwnerPID as String] as? pid_t == process.processIdentifier &&
                      $0[kCGWindowLayer as String] as? Int == Int(CGWindowLevelForKey(.popUpMenuWindow))
              }), let bar = item(app, kAXMenuBarAttribute) else { return }
        for menu in list(bar, kAXChildrenAttribute) { cancelMenu(menu) }
    }

    private static func newWindow(_ process: NSRunningApplication, app: AXUIElement, replacing original: Marker?,
                                  recovery: Recovery?)
        async throws -> SCWindow {
        let pid = process.processIdentifier
        guard let launched = process.launchDate, recovery?.valid() != false else { throw RemoteError.authentication }
        activate(process, app: app)
        let readyForMenu = {
            guard unlocked, recovery?.valid() != false, !process.isTerminated, process.launchDate == launched,
                  process.isActive, NSWorkspace.shared.frontmostApplication?.processIdentifier == pid,
                  DesktopSpace.focusedSpaceIsFullScreen != true else { return false }
            return item(app, kAXFocusedWindowAttribute).map { !isFullScreen($0) } ?? true
        }
        var handledFullScreen = false
        for _ in 0..<20 {
            try Task.checkCancellation()
            guard unlocked, recovery?.valid() != false else { throw RemoteError.authentication }
            if process.isActive {
                if let original, original.process == pid, original.launched == launched,
                   screenBounds(id: original.id, pid: pid) != nil,
                   let restored = try await waitForRecordedWindow(original.id, process: process, launched: launched,
                     app: app, originalSize: false, titleFingerprint: original.title, recovery: recovery) { return restored }
                if readyForMenu() { break }
                if !handledFullScreen, let recovery, item(app, kAXFocusedWindowAttribute).map(isFullScreen) == true {
                    handledFullScreen = true
                    try await leaveBlockingFullScreen(keeping: original, processID: pid, recovery: recovery)
                }
            }
            try await Task.sleep(for: .milliseconds(120))
        }
        guard readyForMenu() else { throw RemoteError.unavailable("Codex 尚未在普通桌面获得焦点，暂时无法新建专用窗") }
        var previous = Set(try await inventory(for: pid).map(\.windowID))
        let existing = windowRecords(.optionAll)?.filter { $0[kCGWindowOwnerPID as String] as? pid_t == pid } ?? []
        previous.formUnion(existing.compactMap(windowID))
        let accessibleBefore = list(app, kAXWindowsAttribute)
        let fileNames = ["file", "文件", "檔案", "ファイル"]
        let newNames = ["new window", "新建窗口", "新建视窗", "新增視窗", "新增窗口", "新規ウインドウ", "新規ウィンドウ"]
        var pressed = false
        for _ in 0..<16 {
            try Task.checkCancellation()
            guard unlocked, recovery?.valid() != false else { throw RemoteError.authentication }
            if readyForMenu(), let bar = item(app, kAXMenuBarAttribute),
               let file = list(bar, kAXChildrenAttribute).first(where: { fileNames.contains(title($0).lowercased()) }) {
                let result = try await pressMenuEntry(in: file, process: process, valid: readyForMenu) {
                    newNames.contains(title($0).lowercased())
                }
                pressed = result == .success || result == .cannotComplete
                if pressed { break }
            }
            try await Task.sleep(for: .milliseconds(140))
        }
        guard pressed else { throw RemoteError.unavailable("Codex「新建窗口」菜单暂不可用") }
        recovery?.openingNewWindow()
        log.notice("正在新建 Codex 专用窗")
        let creation = Creation(process: pid, launched: launched, previous: previous,
                                accessibleCount: accessibleBefore.count, requestedAt: Date())
        UserDefaults.standard.set(try JSONEncoder().encode(creation), forKey: creationKey)
        previousAX = (creation.requestedAt, accessibleBefore)
        guard let window = try await completeCreation(creation, recovery: recovery) else {
            throw RemoteError.unavailable("Codex 没有打开新窗口，请重新连接")
        }
        return window
    }

    private static func completeCreation(_ creation: Creation, recovery: Recovery?) async throws -> SCWindow? {
        let automation = AXUIElementCreateApplication(creation.process)
        let isStartup = creation.isStartup == true
        let settleAge: TimeInterval = isStartup ? 12 : 8
        let deadline = ContinuousClock.now + .seconds(isStartup ? 14 : 5)
        var discovery = NewWindowDiscovery()
        var unresolvedCount = 0
        var requestedFocus = false
        if isStartup { recovery?.startingCodex() }
        repeat {
            try Task.checkCancellation()
            guard unlocked, recovery?.valid() != false else { throw RemoteError.authentication }
            guard let process = NSRunningApplication(processIdentifier: creation.process),
                  process.launchDate == creation.launched, !process.isTerminated else {
                throw RemoteError.unavailable("Codex 已退出，请重新连接窗口")
            }
            let added = try await inventory(for: creation.process).filter { !creation.previous.contains($0.windowID) }
            try Task.checkCancellation()
            guard unlocked, recovery?.valid() != false else { throw RemoteError.authentication }
            let substantial = added.filter { canCapture($0.frame) }
            let allRecords = windowRecords(.optionAll)
            let addedRecords = (allRecords ?? []).filter { row in
                row[kCGWindowOwnerPID as String] as? pid_t == creation.process &&
                    row[kCGWindowLayer as String] as? Int == 0 &&
                    (row[kCGWindowAlpha as String] as? Double ?? 1) > 0 &&
                    windowID(row).map { !creation.previous.contains($0) } == true &&
                    bounds(row).map(canCapture) == true
            }
            let addedIDs = Set(substantial.map(\.windowID) + addedRecords.compactMap(windowID))
            unresolvedCount = addedIDs.count
            let accessible = (get(automation, kAXWindowsAttribute) as? [AXUIElement])?.filter { window in
                guard (get(window, kAXRoleAttribute) as? String) == kAXWindowRole else { return false }
                return (get(window, kAXSubroleAttribute) as? String).map { $0 == kAXStandardWindowSubrole } ?? true
            }
            let identified = Set((accessible ?? []).compactMap { DesktopSpace.windowID(for: $0) })
            var focused: CGWindowID?
            if process.isActive, let window = focusedWindow(), window.pid == creation.process,
               window.launched == creation.launched {
                focused = window.id
            } else if process.isActive, let focusedElement = item(automation, kAXFocusedWindowAttribute) {
                // When AX cannot supply a window number, the top window and focused AX
                // element must still agree through the normal capture identity checks.
                let front = records().first {
                    $0[kCGWindowOwnerPID as String] as? pid_t == creation.process &&
                        $0[kCGWindowLayer as String] as? Int == 0 && bounds($0).map(canCapture) == true
                }.flatMap(windowID)
                if let source = substantial.first(where: { $0.windowID == front }),
                   let identified = identify(source, process: process, app: automation, launched: creation.launched,
                                             existing: nil, originalSize: false), CFEqual(identified, focusedElement) {
                    focused = source.windowID
                }
            }
            let candidate = NewWindowDiscovery.candidate(addedIDs, identified: identified, focused: focused, isStartup: isStartup)
            if candidate == nil, unresolvedCount > 1, !requestedFocus, !process.isActive,
               substantial.contains(where: \.isOnScreen) || addedRecords.contains(where: {
                   $0[kCGWindowIsOnscreen as String] as? Bool == true
               }) {
                requestedFocus = true
                activate(process, app: automation)
            }
            let accessibilitySawNewWindow = accessible.map { current in
                if let (time, baseline) = previousAX, time == creation.requestedAt {
                    return current.contains { window in !baseline.contains { CFEqual($0, window) } }
                }
                return current.count > creation.accessibleCount
            } == true
            let empty = allRecords != nil && accessible != nil && addedIDs.isEmpty && !accessibilitySawNewWindow &&
                !added.contains { $0.frame.width >= 80 && $0.frame.height >= 80 }
            let settled = process.isFinishedLaunching && Date().timeIntervalSince(creation.requestedAt) >= settleAge
            switch discovery.observe(candidate, allInventoriesEmpty: empty, observationSettled: settled) {
            case .select(let id):
                let source = substantial.first { $0.windowID == id }
                let row = windowRecord(id: id, pid: creation.process, in: addedRecords)
                let fingerprint = digestTitle(source?.title ?? (row?[kCGWindowName as String] as? String))
                // Persist the identifier before calibration, AX discovery or any offer of a video frame.
                mark(Marker(id: id, process: creation.process, launched: creation.launched,
                            phoneSize: nil, desktop: nil, title: fingerprint, awaitingFirstFrame: true))
                if let (time, baseline) = previousAX, time == creation.requestedAt { awaitingAX = (id, baseline) }
                UserDefaults.standard.removeObject(forKey: creationKey)
                previousAX = nil
                if isStartup {
                    log.notice("已接入 Codex 自动打开的启动窗口 \(id, privacy: .public)")
                } else {
                    log.notice("已确认新打开的 Codex 专用窗口 \(id, privacy: .public)")
                }
                if let source, screenBounds(id: id, pid: creation.process) != nil { return source }
                guard let visible = try await waitForRecordedWindow(
                    id, process: process, launched: creation.launched, app: automation,
                    originalSize: false, titleFingerprint: fingerprint, recovery: recovery
                ) else { throw WindowGeometryFailure.recordedWindowNotRestored }
                return visible
            case .confirmedAbsent:
                UserDefaults.standard.removeObject(forKey: creationKey)
                previousAX = nil
                if isStartup { log.notice("Codex 启动完毕，未自动打开窗口") }
                return nil
            case .waiting:
                try await Task.sleep(for: .milliseconds(140))
            }
        } while ContinuousClock.now < deadline
        if unresolvedCount > 1 {
            log.notice("发现多个新窗，等待确认前台 Codex 窗口")
            throw RemoteError.unavailable("Codex 打开了多个窗口，请在 Mac 选中要连接的窗口后重连")
        }
        throw RemoteError.unavailable(isStartup ? "Codex 启动窗尚未就绪，请重新连接" : "Codex 新窗尚未就绪，请重新连接")
    }

    private static func waitForRecordedWindow(_ id: CGWindowID, process: NSRunningApplication, launched: Date,
                                              app: AXUIElement, originalSize: Bool,
                                              titleFingerprint: Data? = nil,
                                              recovery: Recovery?) async throws -> SCWindow? {
        let pid = process.processIdentifier
        let known = registration.flatMap {
            $0.captureID == id && $0.pid == pid && $0.start == launched ? $0.window : nil
        }
        var absent = 0
        var selectedWindowMenu = false
        var attemptedSpaceSwitch = false
        var spaceSwitchFailed = false
        var firstWindowAttempt = 0
        for attempt in 0..<24 {
            try Task.checkCancellation()
            guard unlocked else { throw RemoteError.unavailable("Mac 已锁屏") }
            guard !process.isTerminated, process.launchDate == launched, recovery?.valid() != false else {
                throw RemoteError.authentication
            }
            let candidates = try await inventory(for: pid)
            let found = candidates.first { $0.windowID == id }
            // The single-window lookup can omit a window on another Space.
            // Only the complete list can distinguish hidden from closed.
            let owned = windowRecords(.optionAll)?.filter { $0[kCGWindowOwnerPID as String] as? pid_t == pid }
            let record = owned.flatMap { windowRecord(id: id, pid: pid, in: $0) }
            let validAX = known.map { (get($0, kAXRoleAttribute) as? String) == kAXWindowRole } == true
            let element = validAX ? known : recordedAXWindow(id, app: app, source: found, record: record, owned: owned ?? [])
            let onScreen = screenBounds(id: id, pid: pid)
            let desktop = recovery != nil && record != nil ? DesktopSpace.location(for: id) : nil
            if onScreen != nil, let recovery, let element, isFullScreen(element) {
                try await leaveFullScreen(element, id: id, process: process, launched: launched,
                                          notify: recovery.leavingFullScreen)
                absent = 0
                continue
            }
            if let found, desktop?.isActive != false {
                if let frame = onScreen, canStream(frame, originalSize: true) {
                    return found
                }
                if !originalSize, found.isOnScreen, canCapture(found.frame) { return found }
            }
            if newWindowAllowed(screenKitHasWindow: found != nil, windowServerHasWindow: owned.map { _ in record != nil },
                                accessibilityHasWindow: element != nil) {
                absent += 1
                if absent >= 4 { return nil }
            } else { absent = 0 }
            if record != nil || found != nil || element != nil {
                if !attemptedSpaceSwitch, onScreen == nil, desktop?.isActive == false, let recovery,
                   record?[kCGWindowLayer as String] as? Int == 0 {
                    attemptedSpaceSwitch = true
                    let result = try await DesktopSpace.restore(window: id, pid: pid, valid: {
                        unlocked && !process.isTerminated && process.launchDate == launched && recovery.valid()
                    }, onSwitch: recovery.switchingSpace)
                    spaceSwitchFailed = result == .failed
                    if result == .restored {
                        log.notice("已切到原专用窗所在的桌面，正在恢复窗口")
                        firstWindowAttempt = attempt + 1
                        continue
                    }
                }
                let windowAttempt = attempt - firstWindowAttempt
                let needsSpecificWindow = onScreen == nil && desktop != nil
                if windowAttempt == 0 || windowAttempt == 7 {
                    if windowAttempt == 0 { log.notice("正在将已登记的 Codex 专用窗带到前台") }
                    if desktop?.isActive != false, let element { reveal(element) }
                    // Activating the application while its recorded window is hidden can
                    // switch back to a different full-screen window of the same process.
                    if !needsSpecificWindow { activate(process, app: app) }
                }
                if windowAttempt == 4, needsSpecificWindow, let recovery,
                   DesktopSpace.showStage(containing: id, pid: pid, valid: recovery.valid) {
                    log.notice("已请求显示含原专用窗的台前调度窗口组")
                }
                if (windowAttempt == 2 || windowAttempt == 9), !selectedWindowMenu, process.isActive,
                   desktop?.isActive != false, DesktopSpace.focusedSpaceIsFullScreen != true {
                    let names = [element.map(title), found?.title, record?[kCGWindowName as String] as? String]
                    let name = names.compactMap { $0 }.first { !$0.isEmpty }
                    selectedWindowMenu = try await selectWindowMenu(app, process: process, title: name,
                                                                    fingerprint: titleFingerprint)
                }
            }
            try await Task.sleep(for: .milliseconds(120))
        }
        if spaceSwitchFailed, DesktopSpace.location(for: id)?.isActive != true {
            throw WindowGeometryFailure.spaceSwitchFailed
        }
        throw WindowGeometryFailure.recordedWindowNotRestored
    }

    private static func recordedAXWindow(_ id: CGWindowID, app: AXUIElement, source: SCWindow?, record: [String: Any]?,
                                         owned: [[String: Any]]) -> AXUIElement? {
        guard record != nil || source != nil else { return nil }
        let windows = list(app, kAXWindowsAttribute).filter {
            (get($0, kAXRoleAttribute) as? String) == kAXWindowRole
        }.map { (element: $0, id: DesktopSpace.windowID(for: $0)) }
        if let exact = windows.first(where: { $0.id == id }) { return exact.element }
        guard let frame = record.flatMap(bounds) ?? source?.frame,
              canStream(frame, originalSize: true) else { return nil }
        let sameFrame = owned.filter {
            $0[kCGWindowLayer as String] as? Int == 0 && bounds($0).map { approximately($0, frame) } == true
        }
        guard sameFrame.count <= 1 else { return nil }
        let name = source?.title ?? (record?[kCGWindowName as String] as? String)
        let matches = windows.filter { window in
            guard window.id == nil, bounds(window.element).map({ approximately($0, frame) }) == true else { return false }
            let actual = title(window.element)
            return name.map { $0.isEmpty || actual.isEmpty || actual == $0 } ?? true
        }
        return matches.count == 1 ? matches.first?.element : nil
    }

    private static func leaveFullScreen(_ element: AXUIElement, id: CGWindowID, process: NSRunningApplication,
                                        launched: Date, notify: () -> Void) async throws {
        let pid = process.processIdentifier
        var revealed = false
        try await WindowGeometryRecovery.leaveFullScreen(
            state: { get(element, fullScreenAttribute) as? Bool },
            request: {
                notify()
                return requestWindowed(element)
            },
            visible: {
                if !revealed {
                    activate(process, app: AXUIElementCreateApplication(pid))
                    reveal(element)
                    revealed = true
                }
                return screenBounds(id: id, pid: pid).map { canStream($0, originalSize: true) } == true
            },
            allowed: { unlocked && !process.isTerminated && process.launchDate == launched }
        )
    }

    private static func requestWindowed(_ element: AXUIElement) -> Bool {
        let attribute = fullScreenAttribute as CFString
        var writable = DarwinBoolean(false)
        if AXUIElementIsAttributeSettable(element, attribute, &writable) == .success, writable.boolValue {
            return AXUIElementSetAttributeValue(element, attribute, kCFBooleanFalse) == .success
        }
        guard let button = item(element, kAXFullScreenButtonAttribute), isFullScreen(element) else { return false }
        return AXUIElementPerformAction(button, kAXPressAction as CFString) == .success
    }

    private static func leaveBlockingFullScreen(keeping original: Marker?, processID: pid_t? = nil,
                                                recovery: Recovery) async throws {
        try Task.checkCancellation()
        guard unlocked, recovery.valid() else { throw RemoteError.authentication }
        guard let blocker = focusedWindow(), processID.map({ $0 == blocker.pid }) != false else { return }
        let originalVisible = original.map {
            NSRunningApplication(processIdentifier: $0.process)?.launchDate == $0.launched &&
                screenBounds(id: $0.id, pid: $0.process).map { canStream($0, originalSize: true) } == true
        } ?? false
        guard WindowGeometryRecovery.shouldExitBlockingFullScreen(originalVisible: originalVisible,
            focusedIsOriginal: original.map(blocker.matches) == true, focusedIsFullScreen: isFullScreen(blocker.element)) else { return }
        let valid = {
            unlocked && recovery.valid() && !blocker.process.isTerminated && blocker.process.launchDate == blocker.launched
        }
        var reclaimedFocus = false
        var requestedExit = false
        do {
            try await WindowGeometryRecovery.leaveFullScreen(
                state: { get(blocker.element, fullScreenAttribute) as? Bool },
                request: {
                    guard let focused = focusedWindow(), focused.pid == blocker.pid,
                          focused.id == blocker.id, valid(), CFEqual(focused.element, blocker.element) else { return false }
                    recovery.leavingBlockingFullScreen()
                    log.notice("正在退出挡住恢复的全屏窗口 · 进程 \(blocker.pid, privacy: .public)")
                    requestedExit = requestWindowed(blocker.element)
                    return requestedExit
                },
                visible: {
                    guard DesktopSpace.focusedSpaceIsFullScreen != true else { return false }
                    if let focused = focusedWindow(), focused.pid == blocker.pid, focused.launched == blocker.launched,
                       (focused.id == blocker.id || CFEqual(focused.element, blocker.element)), !isFullScreen(focused.element) {
                        return true
                    }
                    let id = DesktopSpace.windowID(for: blocker.element) ?? blocker.id
                    if !reclaimedFocus, screenBounds(id: id, pid: blocker.pid) != nil,
                       DesktopSpace.location(for: id)?.isActive != false {
                        _ = AXUIElementPerformAction(blocker.element, kAXRaiseAction as CFString)
                        reclaimedFocus = true
                    }
                    return false
                },
                allowed: valid, confirmations: 2
            )
        } catch WindowGeometryFailure.fullScreenExitFailed {
            throw WindowGeometryFailure.blockingFullScreenExitFailed
        } catch WindowGeometryFailure.fullScreenTransitionTimedOut {
            throw WindowGeometryFailure.blockingFullScreenTransitionTimedOut
        }
        if requestedExit { log.notice("已确认退出全屏，原前台窗口在普通桌面获得焦点") }
    }

    private static func reveal(_ element: AXUIElement) {
        if (get(element, kAXMinimizedAttribute) as? Bool) == true {
            _ = AXUIElementSetAttributeValue(element, kAXMinimizedAttribute as CFString, kCFBooleanFalse)
        }
        if !DesktopSpace.stageManagerEnabled {
            _ = AXUIElementSetAttributeValue(element, kAXMainAttribute as CFString, kCFBooleanTrue)
        }
        _ = AXUIElementPerformAction(element, kAXRaiseAction as CFString)
    }

    @discardableResult
    static func selectWindowMenu(_ app: AXUIElement, process: NSRunningApplication, title windowTitle: String?,
                                 fingerprint: Data? = nil) async throws -> Bool {
        let name = windowTitle.flatMap { $0.isEmpty ? nil : $0 }
        guard process.isActive, name != nil || fingerprint != nil,
              let menuBar = item(app, kAXMenuBarAttribute) else { return false }
        let names = ["window", "窗口", "視窗", "ウインドウ", "ウィンドウ"]
        guard let menu = list(menuBar, kAXChildrenAttribute).first(where: { names.contains(title($0).lowercased()) })
        else { return false }
        let action = try await pressMenuEntry(in: menu, process: process) { entry in
            guard (get(entry, kAXMenuItemCmdCharAttribute) as? String ?? "").isEmpty else { return false }
            let candidate = title(entry)
            if let name { return candidate == name }
            return digestTitle(candidate) == fingerprint
        }
        let selected = action == .success || action == .cannotComplete
        if selected { log.notice("已发送选择原专用窗的菜单命令") }
        return selected
    }

    static func select(keeping current: CodexWindow? = nil, originalSize: Bool = false,
                       recovery: Recovery? = nil) async throws -> CodexWindow {
        guard unlocked, CGPreflightScreenCaptureAccess(), AXIsProcessTrusted() else {
            throw RemoteError.unavailable("请先解锁 Mac 并开启所需系统权限")
        }
        var saved = storedMarker()
        let process: NSRunningApplication
        if originalSize {
            guard let saved, let recorded = NSRunningApplication(processIdentifier: saved.process),
                  recorded.launchDate == saved.launched, validate(recorded, requirement: try codeRequirement()) else {
                throw RemoteError.unavailable("原专用窗未能确认")
            }
            process = recorded
        } else {
            process = try await start(recovery: recovery)
        }
        guard let date = process.launchDate else { throw RemoteError.authentication }
        let automation = AXUIElementCreateApplication(process.processIdentifier)
        let original = saved.flatMap { $0.process == process.processIdentifier && $0.launched == date ? $0 : nil }
        let pending = UserDefaults.standard.data(forKey: creationKey)
            .flatMap { try? JSONDecoder().decode(Creation.self, from: $0) }
            .flatMap { $0.process == process.processIdentifier && $0.launched == date ? $0 : nil }
        if !originalSize, let recovery, recovery.allowNewWindow {
            try await leaveBlockingFullScreen(keeping: original, recovery: recovery)
        }
        var candidate: SCWindow?
        if let original {
            do {
                candidate = try await waitForRecordedWindow(original.id, process: process, launched: date,
                                                             app: automation, originalSize: originalSize,
                                                             titleFingerprint: original.title, recovery: recovery)
            } catch let error as WindowGeometryFailure {
                guard !originalSize, recovery?.allowNewWindow == true,
                      original.awaitingFirstFrame != true,
                      error == .recordedWindowNotRestored || error == .spaceSwitchFailed else { throw error }
                log.notice("原专用窗仍不可采集，转入创建 Codex 专用窗流程")
            }
            if let current, candidate != nil, current.id == original.id, current.pid == original.process,
               current.process.launchDate == date, current.available { return current }
        } else if let saved, pending == nil {
            candidate = restoreCandidate(saved, windows: try await windows(for: process.processIdentifier))
        }
        try Task.checkCancellation()
        if candidate == nil {
            guard !originalSize, recovery?.allowNewWindow != false else { throw RemoteError.unavailable("暂时无法采集原专用窗") }
            if let pending {
                candidate = try await completeCreation(pending, recovery: recovery)
            }
            if candidate == nil {
                candidate = try await newWindow(process, app: automation, replacing: original, recovery: recovery)
            }
            if original?.id != candidate?.windowID { saved = nil }
        }
        try Task.checkCancellation()
        guard let window = candidate else { throw RemoteError.invalid }
        let captured: SCWindow
        if screenBounds(id: window.windowID, pid: process.processIdentifier) != nil {
            captured = window
        } else {
            guard let visible = try await waitForRecordedWindow(
                window.windowID, process: process, launched: date, app: automation,
                originalSize: originalSize, titleFingerprint: digestTitle(window.title) ?? saved?.title,
                recovery: recovery
            ) else { throw WindowGeometryFailure.recordedWindowNotRestored }
            captured = visible
        }
        let existing = awaitingAX.flatMap { $0.0 == captured.windowID ? $0.1 : nil }
        let usesRecordedBounds = originalSize || saved?.id == captured.windowID
        let pendingFirstFrame = storedMarker().map {
            $0.id == captured.windowID && $0.process == process.processIdentifier && $0.launched == date && $0.awaitingFirstFrame == true
        } == true
        var marker = Marker(id: captured.windowID, process: process.processIdentifier, launched: date,
                            phoneSize: saved?.phoneSize, desktop: saved?.desktop, title: digestTitle(captured.title) ?? saved?.title,
                            awaitingFirstFrame: pendingFirstFrame ? true : nil)
        mark(marker)
        for attempt in 0..<25 {
            try Task.checkCancellation()
            guard unlocked else { throw RemoteError.unavailable("Mac 已锁屏") }
            if let element = identify(captured, process: process, app: automation, launched: date,
                                      existing: existing, originalSize: usesRecordedBounds) {
                if let recovery, isFullScreen(element) {
                    try await leaveFullScreen(element, id: captured.windowID, process: process, launched: date,
                                              notify: recovery.leavingFullScreen)
                }
                guard let geometry = bounds(element) else {
                    try await Task.sleep(for: .milliseconds(120))
                    continue
                }
                if marker.desktop == nil { marker.desktop = geometry }
                mark(marker)
                registration = Registration(captureID: captured.windowID, pid: process.processIdentifier, start: date, window: element)
                awaitingAX = nil
                reveal(element)
                activate(process, app: automation)
                return CodexWindow(captured: captured, app: automation, element: element, process: process, marker: marker)
            }
            if attempt == 3, let name = captured.title, !name.isEmpty {
                activate(process, app: automation)
                let matching = try await inventory(for: process.processIdentifier).filter {
                    $0.title == name && canStream($0.frame, originalSize: usesRecordedBounds)
                }
                if matching.count == 1, matching.first?.windowID == captured.windowID {
                    try await selectWindowMenu(automation, process: process, title: name)
                }
            }
            try await Task.sleep(for: .milliseconds(120))
        }
        throw RemoteError.unavailable("暂未找到可用的 Codex 专用窗")
    }

    static func captureSource(for target: CodexWindow, originalSize: Bool = false) async throws -> (SCWindow, CGRect) {
        var previous: CGRect?
        for attempt in 0..<18 {
            try Task.checkCancellation()
            guard unlocked else { throw RemoteError.unavailable("Mac 已锁屏") }
            guard !target.isFullScreen else { throw WindowGeometryFailure.fullScreenExitFailed }
            let source = try await inventory(for: target.pid).first { $0.windowID == target.id }
            if let source, target.available, let actual = bounds(target.element),
               canStream(actual, originalSize: originalSize),
               sourceMatchesWindow(source, actual: actual, target: target, originalSize: originalSize) {
                if let previous, approximately(previous, actual, tolerance: 2) { return (source, actual) }
                previous = actual
            } else {
                previous = nil
                if attempt == 2, target.available {
                    activate(target.process, app: target.app)
                    reveal(target.element)
                }
            }
            try await Task.sleep(for: .milliseconds(100))
        }
        throw WindowGeometryFailure.unstableSize
    }

    private static func sourceMatchesWindow(_ source: SCWindow, actual: CGRect, target: CodexWindow,
                                            originalSize: Bool) -> Bool {
        if originalSize {
            return target.screenBounds().map { approximately($0, actual, tolerance: 6) } == true
        }
        return source.isOnScreen && canCapture(source.frame) &&
            abs(source.frame.width - actual.width) <= 6 && abs(source.frame.height - actual.height) <= 6
    }

    private static func identify(_ captured: SCWindow, process: NSRunningApplication, app: AXUIElement,
                                 launched: Date, existing: [AXUIElement]?, originalSize: Bool) -> AXUIElement? {
        let pid = process.processIdentifier
        let windows = list(app, kAXWindowsAttribute).filter {
            (get($0, kAXRoleAttribute) as? String) == kAXWindowRole
        }.map { (element: $0, id: DesktopSpace.windowID(for: $0)) }
        let ownRows = records().filter {
            $0[kCGWindowOwnerPID as String] as? pid_t == pid && $0[kCGWindowLayer as String] as? Int == 0 &&
                bounds($0).map { canStream($0, originalSize: originalSize) } == true
        }
        if ownRows.contains(where: { windowID($0) == captured.windowID }),
           let exact = windows.first(where: { $0.id == captured.windowID }) { return exact.element }
        let current = ownRows.first { windowID($0) == captured.windowID }.flatMap(bounds) ?? captured.frame
        let actualWindows = windows.filter {
            $0.id == nil && bounds($0.element).map { approximately($0, current) } == true
        }.map(\.element)
        if let remembered = registration, remembered.captureID == captured.windowID,
           remembered.pid == pid, remembered.start == launched,
           let same = actualWindows.first(where: { CFEqual($0, remembered.window) }) {
            return same
        }
        // Codex cascades several new windows into identical rectangles. Bind the AX
        // window added by the native command to the separately discovered capture ID.
        if let existing {
            let added = actualWindows.filter { candidate in !existing.contains { CFEqual($0, candidate) } }
            if added.count == 1 { return added.first }
        }
        if actualWindows.count == 1 {
            let sameFrame = ownRows.filter { bounds($0).map { approximately($0, current) } == true }
            if sameFrame.count <= 1 { return actualWindows.first }
        }
        // When more than one rectangle matches, a focused AX window is usable only
        // when WindowServer independently places this exact capture window at the front.
        if process.isActive, ownRows.first.flatMap(windowID) == captured.windowID,
           let focused = item(app, kAXFocusedWindowAttribute),
           actualWindows.contains(where: { CFEqual($0, focused) }) {
            return focused
        }
        return nil
    }

    static func update(_ element: AXUIElement, frame: CGRect) {
        var size = frame.size
        var position = frame.origin
        if let value = AXValueCreate(.cgPoint, &position) {
            _ = AXUIElementSetAttributeValue(element, kAXPositionAttribute as CFString, value)
        }
        if let value = AXValueCreate(.cgSize, &size) {
            _ = AXUIElementSetAttributeValue(element, kAXSizeAttribute as CFString, value)
        }
    }
}

@MainActor
final class CodexWindow {
    let captured: SCWindow
    let app: AXUIElement
    let element: AXUIElement
    let process: NSRunningApplication
    private var marker: Desktop.Marker
    private var applied: CGRect?

    init(captured: SCWindow, app: AXUIElement, element: AXUIElement, process: NSRunningApplication, marker: Desktop.Marker) {
        self.captured = captured
        self.app = app
        self.element = element
        self.process = process
        self.marker = marker
    }

    var available: Bool {
        !process.isTerminated && process.launchDate == marker.launched &&
            (Desktop.get(element, kAXRoleAttribute) as? String) == kAXWindowRole &&
            (Desktop.get(element, kAXMinimizedAttribute) as? Bool) != true
    }

    var pid: pid_t { process.processIdentifier }
    var id: CGWindowID { captured.windowID }
    var isFullScreen: Bool { Desktop.isFullScreen(element) }

    func confirmFirstFrame() {
        guard marker.awaitingFirstFrame == true else { return }
        marker.awaitingFirstFrame = nil
        Desktop.mark(marker)
    }

    func resize(width: Int, height: Int, keyboard: Bool = false, landscape: Bool? = nil,
                requiresFit: Bool = false) async throws {
        guard (150...10_000).contains(width), (150...10_000).contains(height), available,
              let current = Desktop.bounds(element) else { throw RemoteError.invalid }
        guard !isFullScreen else { throw WindowGeometryFailure.fullScreenExitFailed }
        let anchor = NSScreen.screens.first?.frame.maxY ?? 0
        let areas = NSScreen.screens.map { screen -> CGRect in
            let rect = screen.visibleFrame
            return CGRect(x: rect.minX, y: anchor - rect.maxY, width: rect.width, height: rect.height)
        }
        guard let area = areas.first(where: {
            $0.contains(CGPoint(x: current.midX, y: current.midY))
        }) ?? areas.max(by: { $0.height < $1.height }) else { throw RemoteError.unavailable("没有可用的显示器") }
        let targetSize = Desktop.viewportSize(width: width, height: height, keyboard: keyboard,
                                              landscape: landscape ?? (width > height), available: area.size)
        let x = current.minX.clamped(to: area.minX...max(area.minX, area.maxX - targetSize.width))
        let y = current.minY.clamped(to: area.minY...max(area.minY, area.maxY - targetSize.height))
        let target = CGRect(origin: CGPoint(x: x, y: y), size: targetSize)
        if !Desktop.approximately(current, target, tolerance: 2) {
            Desktop.update(element, frame: target)
            try await Task.sleep(for: .milliseconds(100))
        }
        guard let actual = Desktop.bounds(element), Desktop.canCapture(actual), available else {
            throw WindowGeometryFailure.resizeFailed
        }
        applied = actual
        if requiresFit && !Desktop.approximately(actual, target, tolerance: 5) {
            throw WindowGeometryFailure.resizeFailed
        }
        if !keyboard {
            marker.phoneSize = actual.size
            Desktop.mark(marker)
        }
    }

    func restore() {
        guard Desktop.unlocked, available, !isFullScreen, let current = Desktop.bounds(element), let applied, let desktop = marker.desktop,
              Desktop.approximately(current, applied, tolerance: 5) else { return }
        Desktop.update(element, frame: desktop)
    }

    func screenBounds() -> CGRect? {
        guard !process.isTerminated, process.launchDate == marker.launched else { return nil }
        return Desktop.screenBounds(id: id, pid: pid)
    }

    func bringForward(valid: () -> Bool) async throws {
        guard valid(), available else { throw RemoteError.authentication }
        _ = AXUIElementPerformAction(element, kAXRaiseAction as CFString)
        Desktop.activate(process, app: app)
        Desktop.dismissBlockingMenu(app: app, process: process)
        for attempt in 0..<18 {
            try Task.checkCancellation()
            guard valid(), Desktop.unlocked else { throw RemoteError.authentication }
            if process.isActive, screenBounds() != nil,
               Desktop.item(app, kAXFocusedWindowAttribute).map({ CFEqual($0, element) }) == true { return }
            if attempt == 6 {
                let name = Desktop.title(element)
                let matches = Desktop.list(app, kAXWindowsAttribute).filter { Desktop.title($0) == name }
                if matches.count == 1, let window = matches.first, CFEqual(window, element) {
                    try await Desktop.selectWindowMenu(app, process: process, title: name)
                }
            }
            try await Task.sleep(for: .milliseconds(60))
        }
        throw RemoteError.unavailable("Mac 暂未切回 Codex 专用窗")
    }

    var acceptsKeyboard: Bool {
        process.isActive && Desktop.unlocked && !IsSecureEventInputEnabled() &&
            Desktop.item(app, kAXFocusedWindowAttribute).map { CFEqual($0, element) } == true
    }

    func hideComputerUsePreview(valid: () -> Bool) async throws {
        let buttons: Set<String> = [kAXButtonRole, "AXMenuButton", kAXPopUpButtonRole]
        let names: Set<String> = ["Hide Picture in Picture", "Hide Picture-in-Picture",
                                  "隐藏画中画", "隐藏画中画窗口", "隱藏子母畫面", "隱藏畫中畫"]
        guard valid(), acceptsKeyboard, let button = previewControl(roles: buttons, labels: names),
              valid(), acceptsKeyboard, AXUIElementPerformAction(button, kAXPressAction as CFString) == .success
        else { throw RemoteError.unavailable("请打开正在使用电脑的 Codex 聊天，再点关闭浮窗") }

        let hideChoices: Set<String> = ["Hide for this chat", "在此聊天中隐藏", "在此聊天中隱藏",
                                       "隐藏此聊天的画中画", "对此聊天隐藏", "對此聊天隱藏"]
        for _ in 0..<8 {
            try await Task.sleep(for: .milliseconds(65))
            guard valid(), acceptsKeyboard else { throw RemoteError.authentication }
            if let choice = previewControl(roles: [kAXMenuItemRole], labels: hideChoices),
               valid(), acceptsKeyboard, AXUIElementPerformAction(choice, kAXPressAction as CFString) == .success {
                return
            }
        }
        throw RemoteError.unavailable("请在 Codex 的画中画菜单中选择隐藏")
    }

    private func previewControl(roles: Set<String>, labels: Set<String>) -> AXUIElement? {
        var elements = [element]
        var cursor = 0
        var found: AXUIElement?
        var visitedWebArea = false
        let stop = ContinuousClock.now + .milliseconds(700)
        while cursor < elements.count, cursor < 900, .now < stop {
            let item = elements[cursor]
            cursor += 1
            guard let role = Desktop.get(item, kAXRoleAttribute) as? String else { continue }
            // Work in the main conversation document. Browser tabs and embedded
            // previews may have their own accessible web areas.
            if role == "AXWebArea" {
                if visitedWebArea { continue }
                visitedWebArea = true
            }
            if roles.contains(role),
               [kAXDescriptionAttribute, kAXTitleAttribute].contains(where: {
                   (Desktop.get(item, $0) as? String).map { labels.contains($0) } == true
               }),
               belongsToWindow(item), (Desktop.get(item, kAXEnabledAttribute) as? Bool) != false {
                guard found == nil else { return nil }
                found = item
            }
            if role != kAXStaticTextRole && role != kAXTextAreaRole {
                elements.append(contentsOf: Desktop.list(item, kAXChildrenAttribute).prefix(100))
            }
        }
        return found
    }

    func editor(at point: CGPoint? = nil) -> AXUIElement? {
        guard acceptsKeyboard else { return nil }
        let system = AXUIElementCreateSystemWide()
        let focused = [Desktop.item(app, kAXFocusedUIElementAttribute),
                       Desktop.item(system, kAXFocusedUIElementAttribute)].compactMap { $0 }
        for field in focused where isComposer(field) {
            if point.map({ Desktop.bounds(field)?.contains($0) == true }) != false { return field }
        }

        guard let point else { return nil }
        var hit: AXUIElement?
        guard AXUIElementCopyElementAtPosition(system, Float(point.x), Float(point.y), &hit) == .success else { return nil }
        // Web content can report a text leaf or a wrapper at the clicked point.
        // Stay inside the verified Codex window while looking for its editable parent.
        for _ in 0..<6 {
            guard let field = hit, belongsToWindow(field) else { break }
            if isComposer(field) { return field }
            hit = Desktop.item(field, kAXParentAttribute)
        }
        return nil
    }

    private func belongsToWindow(_ field: AXUIElement) -> Bool {
        var owner: pid_t = 0
        return AXUIElementGetPid(field, &owner) == .success && owner == pid &&
            Desktop.item(field, kAXWindowAttribute).map { CFEqual($0, element) } != false
    }

    private func isComposer(_ field: AXUIElement) -> Bool {
        guard belongsToWindow(field),
              let role = Desktop.get(field, kAXRoleAttribute) as? String,
              ![kAXSecureTextFieldSubrole, kAXSearchFieldSubrole].contains(Desktop.get(field, kAXSubroleAttribute) as? String ?? "")
        else { return false }
        if role == kAXTextAreaRole { return true }
        if role == kAXGroupRole, Desktop.get(field, kAXFocusedAttribute) as? Bool == true {
            var writable = DarwinBoolean(false)
            return AXUIElementIsAttributeSettable(field, kAXSelectedTextRangeAttribute as CFString, &writable) == .success &&
                writable.boolValue && Desktop.get(field, kAXSelectedTextRangeAttribute) != nil
        }
        guard [kAXTextFieldRole, kAXComboBoxRole].contains(role) else { return false }
        let label = [kAXTitleAttribute, kAXDescriptionAttribute, kAXPlaceholderValueAttribute, kAXHelpAttribute]
            .compactMap { Desktop.get(field, $0) as? String }.joined(separator: " ").lowercased()
        let inputHints = ["chatgpt", "codex", "ask", "message", "prompt", "随心输入", "詢問", "询问", "提问",
                          "输入消息", "輸入訊息", "发消息", "发送消息", "输入你的问题"]
        return inputHints.contains(where: { label.contains($0) })
    }
}

private extension CGFloat {
    func clamped(to range: ClosedRange<CGFloat>) -> CGFloat { Swift.min(Swift.max(self, range.lowerBound), range.upperBound) }
}
