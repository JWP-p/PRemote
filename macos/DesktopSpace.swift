import AppKit
import ApplicationServices
import OSLog

@MainActor
enum DesktopSpace {
    struct DisplayLayout: Equatable {
        let display: CGDirectDisplayID
        let active: UInt64
        let ordered: [UInt64]
    }

    struct Location: Equatable {
        let layout: DisplayLayout
        let index: Int

        var id: UInt64 { layout.ordered[index] }
        var isActive: Bool { id == layout.active }

        func isSameDesktop(as other: Location) -> Bool {
            id == other.id && layout.display == other.layout.display
        }
    }

    enum RestoreResult { case skipped, restored, failed }

    private static let log = Logger(subsystem: "app.premote.mac", category: "window")
    private static let skyLight = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_LAZY | RTLD_LOCAL)
    private static let hiServices = dlopen("/System/Library/Frameworks/ApplicationServices.framework/Frameworks/HIServices.framework/HIServices", RTLD_LAZY | RTLD_LOCAL)
    private typealias Connection = @convention(c) () -> Int32
    private typealias WindowSpaces = @convention(c) (Int32, Int32, CFArray) -> Unmanaged<CFArray>?
    private typealias DisplaySpaces = @convention(c) (Int32) -> Unmanaged<CFArray>?
    private typealias ActiveSpace = @convention(c) (Int32) -> UInt64
    private typealias SpaceType = @convention(c) (Int32, UInt64) -> Int32
    private typealias DockNotification = @convention(c) (CFString, Int32) -> Int32
    private typealias AXWindowID = @convention(c) (AXUIElement, UnsafeMutablePointer<CGWindowID>) -> Int32
    private static let readAXWindowID: AXWindowID? = {
        guard let hiServices, let symbol = dlsym(hiServices, "_AXUIElementGetWindow") else { return nil }
        return unsafeBitCast(symbol, to: AXWindowID.self)
    }()

    static func windowID(for element: AXUIElement) -> CGWindowID? {
        var id = kCGNullWindowID
        guard readAXWindowID?(element, &id) == 0, id != kCGNullWindowID else { return nil }
        return id
    }

    static var stageManagerEnabled: Bool {
        UserDefaults(suiteName: "com.apple.WindowManager")?.bool(forKey: "GloballyEnabled") == true
    }

    static var focusedSpaceIsFullScreen: Bool? {
        guard let skyLight, let connection = dlsym(skyLight, "SLSMainConnectionID"),
              let activeSpace = dlsym(skyLight, "SLSGetActiveSpace"), let spaceType = dlsym(skyLight, "SLSSpaceGetType") else { return nil }
        let cid = unsafeBitCast(connection, to: Connection.self)()
        let id = unsafeBitCast(activeSpace, to: ActiveSpace.self)(cid)
        guard id != 0 else { return nil }
        switch unsafeBitCast(spaceType, to: SpaceType.self)(cid, id) {
        case 0: return false
        case 4: return true
        default: return nil
        }
    }

    static func location(for spaces: Set<UInt64>, in displays: [DisplayLayout]) -> Location? {
        guard spaces.count == 1, let id = spaces.first, id != 0 else { return nil }
        let matches = displays.filter { $0.ordered.contains(id) }
        guard matches.count == 1, let layout = matches.first, let index = layout.ordered.firstIndex(of: id),
              Set(layout.ordered).count == layout.ordered.count, layout.ordered.contains(layout.active) else { return nil }
        return Location(layout: layout, index: index)
    }

    static func location(for window: CGWindowID) -> Location? {
        // Optional, read-only WindowServer queries. If the OS changes their layout,
        // leave window activation to the standard accessibility and menu paths.
        guard let skyLight, let connectionSymbol = dlsym(skyLight, "SLSMainConnectionID"),
              let windowSymbol = dlsym(skyLight, "SLSCopySpacesForWindows"),
              let displaysSymbol = dlsym(skyLight, "SLSCopyManagedDisplaySpaces") else { return nil }
        let connection = unsafeBitCast(connectionSymbol, to: Connection.self)()
        let windowSpaces = unsafeBitCast(windowSymbol, to: WindowSpaces.self)
        let displaySpaces = unsafeBitCast(displaysSymbol, to: DisplaySpaces.self)
        guard let spaces = windowSpaces(connection, 0x7, [NSNumber(value: window)] as CFArray)?
            .takeRetainedValue() as? [NSNumber],
              let rows = displaySpaces(connection)?.takeRetainedValue() as? [[String: Any]] else { return nil }
        let displays = rows.compactMap { row -> DisplayLayout? in
            guard let identifier = row["Display Identifier"] as? String,
                  let display = displayID(for: identifier),
                  let current = row["Current Space"] as? [String: Any],
                  let active = current["ManagedSpaceID"] as? NSNumber,
                  let ordered = row["Spaces"] as? [[String: Any]] else { return nil }
            let ids = ordered.compactMap { ($0["ManagedSpaceID"] as? NSNumber)?.uint64Value }
            guard ids.count == ordered.count else { return nil }
            return DisplayLayout(display: display, active: active.uint64Value, ordered: ids)
        }
        guard displays.count == rows.count else { return nil }
        return location(for: Set(spaces.map(\.uint64Value)), in: displays)
    }

    static func restore(window: CGWindowID, pid: pid_t, valid: () -> Bool,
                        onSwitch: () -> Void) async throws -> RestoreResult {
        try Task.checkCancellation()
        guard valid() else { throw RemoteError.authentication }
        guard let initial = location(for: window), !initial.isActive else { return .skipped }

        let alreadyOpen = !missionControlDisplays().isEmpty
        try Task.checkCancellation()
        guard valid() else { throw RemoteError.authentication }
        onSwitch()
        guard alreadyOpen || toggleMissionControl() else {
            log.notice("无法打开调度中心")
            return .failed
        }
        var restored = false
        let frame = CGDisplayBounds(initial.layout.display)
        let barPoint = CGPoint(x: frame.midX, y: frame.minY + 20)
        var priorPointer: CGPoint?
        defer {
            if !alreadyOpen, !restored, Desktop.unlocked, !missionControlDisplays().isEmpty {
                _ = toggleMissionControl()
            }
            if let priorPointer, let current = CGEvent(source: nil)?.location,
               abs(current.x - barPoint.x) < 2, abs(current.y - barPoint.y) < 2 {
                CGWarpMouseCursorPosition(priorPointer)
            }
        }

        // Hover over the target display's bar to expand the desktop previews.
        try await Task.sleep(for: .milliseconds(135))
        guard valid() else { throw RemoteError.authentication }
        if !alreadyOpen, let previous = CGEvent(source: nil)?.location,
           let move = CGEvent(mouseEventSource: nil, mouseType: .mouseMoved, mouseCursorPosition: barPoint, mouseButton: .left) {
            priorPointer = previous
            move.post(tap: .cghidEventTap)
        }
        try await Task.sleep(for: .milliseconds(220))
        for _ in 0..<16 {
            try Task.checkCancellation()
            guard valid() else { throw RemoteError.authentication }
            if let current = location(for: window), current.isSameDesktop(as: initial) {
                if current.isActive {
                    if missionControlDisplays().isEmpty {
                        restored = true
                        return .restored
                    }
                // Re-read the ordering immediately before selecting a preview.
                } else if let tile = spaceButton(at: current), location(for: window) == current,
                          Desktop.windowRecord(id: window, pid: pid, in: Desktop.windowRecords(.optionAll) ?? [])?[kCGWindowLayer as String] as? Int == 0 {
                    try Task.checkCancellation()
                    guard valid() else { throw RemoteError.authentication }
                    let result = AXUIElementPerformAction(tile, kAXPressAction as CFString)
                    guard result == .success || result == .cannotComplete else {
                        log.notice("调度中心未接受桌面切换，辅助功能错误 \(result.rawValue, privacy: .public)")
                        return .failed
                    }
                    for _ in 0..<24 {
                        try await Task.sleep(for: .milliseconds(100))
                        guard valid() else { throw RemoteError.authentication }
                        if let current = location(for: window), current.isSameDesktop(as: initial),
                           current.isActive, missionControlDisplays().isEmpty {
                            restored = true
                            return .restored
                        }
                    }
                    let active = location(for: window)?.layout.active ?? 0
                    let overview = !missionControlDisplays().isEmpty
                    log.notice("目标桌面未完成切换 · 当前 \(active, privacy: .public) · 目标 \(initial.id, privacy: .public) · 调度中心仍打开 \(overview, privacy: .public)")
                    return .failed
                }
            }
            try await Task.sleep(for: .milliseconds(85))
        }
        log.notice("调度中心未找到可验证的原专用窗桌面按钮")
        return .failed
    }

    private static func displayID(for identifier: String) -> CGDirectDisplayID? {
        if identifier == "Main" { return CGMainDisplayID() }
        return NSScreen.screens.compactMap { screen -> CGDirectDisplayID? in
            guard let number = screen.deviceDescription[NSDeviceDescriptionKey("NSScreenNumber")] as? NSNumber else { return nil }
            let id = number.uint32Value
            guard let uuid = CGDisplayCreateUUIDFromDisplayID(id)?.takeRetainedValue(),
                  let name = CFUUIDCreateString(nil, uuid) as String?, name.caseInsensitiveCompare(identifier) == .orderedSame
            else { return nil }
            return id
        }.first
    }

    private static func toggleMissionControl() -> Bool {
        guard let hiServices, let symbol = dlsym(hiServices, "CoreDockSendNotification") else { return false }
        return unsafeBitCast(symbol, to: DockNotification.self)("com.apple.expose.awake" as CFString, 0) == 0
    }

    private static func systemElement(_ bundle: String, name: String) -> AXUIElement? {
        let path = "/System/Library/CoreServices/\(name).app"
        guard let app = NSRunningApplication.runningApplications(withBundleIdentifier: bundle).first(where: {
            $0.bundleURL?.resolvingSymlinksInPath().path == path
        }) else { return nil }
        let element = AXUIElementCreateApplication(app.processIdentifier)
        _ = AXUIElementSetMessagingTimeout(element, 0.25)
        return element
    }

    private static func children(_ element: AXUIElement, identifiedBy name: String) -> [AXUIElement] {
        Desktop.list(element, kAXChildrenAttribute).filter {
            Desktop.get($0, kAXIdentifierAttribute) as? String == name
        }
    }

    private static func missionControlDisplays() -> [AXUIElement] {
        // macOS 27 exposes the live tree under WindowManager. Older systems use Dock.
        if let manager = systemElement("com.apple.WindowManager", name: "WindowManager") {
            let displays = children(manager, identifiedBy: "mc.display")
            if !displays.isEmpty { return displays }
        }
        guard let dock = systemElement("com.apple.dock", name: "Dock") else { return [] }
        return children(dock, identifiedBy: "mc").flatMap { children($0, identifiedBy: "mc.display") }
    }

    static func showStage(containing id: CGWindowID, pid: pid_t, valid: () -> Bool) -> Bool {
        guard stageManagerEnabled, valid(), location(for: id)?.isActive == true,
              missionControlDisplays().isEmpty,
              let manager = systemElement("com.apple.WindowManager", name: "WindowManager") else { return false }
        var match: AXUIElement?
        var pending = [(manager, 0)]
        var visited = 0
        while let (element, depth) = pending.popLast() {
            visited += 1
            guard visited <= 120 else { return false }
            if Desktop.get(element, kAXRoleAttribute) as? String == kAXButtonRole,
               let ids = Desktop.get(element, "AXWindowsIDs") as? [NSNumber], ids.contains(NSNumber(value: id)) {
                guard match == nil else { return false }
                match = element
            }
            if depth < 4 {
                pending.append(contentsOf: Desktop.list(element, kAXChildrenAttribute).map { ($0, depth + 1) })
            }
        }
        guard let target = match, valid(), location(for: id)?.isActive == true,
              Desktop.windowRecord(id: id, pid: pid, in: Desktop.windowRecords(.optionAll) ?? [])?[kCGWindowLayer as String] as? Int == 0
        else { return false }
        let action = AXUIElementPerformAction(target, kAXPressAction as CFString)
        return action == .success || action == .cannotComplete
    }

    private static func displayGroup(_ display: CGDirectDisplayID) -> AXUIElement? {
        let frame = CGDisplayBounds(display)
        let matching = missionControlDisplays().filter { group in
            if let number = Desktop.get(group, "AXDisplayID") as? NSNumber, number.uint32Value != 0 {
                return number.uint32Value == display
            }
            let value = Desktop.get(group, "AXFrame")
            var actual = Desktop.bounds(group) ?? .null
            if let value, CFGetTypeID(value) == AXValueGetTypeID() {
                _ = AXValueGetValue(unsafeBitCast(value, to: AXValue.self), .cgRect, &actual)
            }
            return !actual.isNull && abs(actual.minX - frame.minX) <= 2 && abs(actual.minY - frame.minY) <= 2
        }
        return matching.count == 1 ? matching.first : nil
    }

    private static func spaceButton(at location: Location) -> AXUIElement? {
        guard let group = displayGroup(location.layout.display) else { return nil }
        let bars = children(group, identifiedBy: "mc.spaces")
        guard bars.count == 1, let bar = bars.first else { return nil }
        let lists = children(bar, identifiedBy: "mc.spaces.list")
        guard lists.count == 1, let list = lists.first else { return nil }
        let tiles = Desktop.list(list, kAXChildrenAttribute)
        guard tiles.count == location.layout.ordered.count else { return nil }
        let tile = tiles[location.index]
        guard Desktop.get(tile, kAXRoleAttribute) as? String == kAXButtonRole,
              Desktop.get(tile, kAXEnabledAttribute) as? Bool != false else { return nil }
        return tile
    }
}
