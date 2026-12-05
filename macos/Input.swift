import AppKit
import ApplicationServices
import Carbon.HIToolbox
import CoreGraphics

enum CodexShortcut: String {
    case closeFloatingWindow = "close-floating-window"
    case hidePictureInPicture = "hide-picture-in-picture"
    case toggleTabs = "toggle-tabs"
    case toggleSidebar = "toggle-sidebar"

    var hidesPreview: Bool { self == .closeFloatingWindow || self == .hidePictureInPicture }
}

@MainActor
final class InputGate {
    private struct Request {
        let tag: Int64
        let window: CodexWindow
        let point: CGPoint
        let type: CGEventType
        let identity: Int64
        let wheel: (Int32, Int32, CGScrollPhase?)?
        let permits: () -> Bool
        let result: CheckedContinuation<Bool, Never>
    }

    private var request: Request?
    private var taps: [CFMachPort] = []
    private var sources: [CFRunLoopSource] = []
    private var timeout: Task<Void, Never>?
    private var scrollEnd: Task<Void, Never>?
    private var scrollWindow: CGWindowID?
    private var scrollPoint: CGPoint?
    private let prefix = Int64.random(in: 1...Int64(Int32.max)) << 32
    private var sequence: UInt32 = 0

    func click(_ window: CodexWindow, point: CGPoint, valid: @escaping () -> Bool) async -> Bool {
        resetScroll()
        let identity = Int64(DispatchTime.now().uptimeNanoseconds & 0x7fff_ffff)
        let down = await route(window, point, .leftMouseDown, identity: identity, valid: valid)
        guard down else { return false }
        return await route(window, point, .leftMouseUp, identity: identity, valid: valid)
    }

    func scroll(_ window: CodexWindow, point: CGPoint, dy: Int32, dx: Int32, valid: @escaping () -> Bool) async -> Bool {
        scrollEnd?.cancel()
        let sameGesture = scrollWindow == window.id && scrollPoint == point
        let phase: CGScrollPhase? = dx == 0 ? (sameGesture ? .changed : .began) : nil
        let delivered = await route(window, point, .scrollWheel, wheel: (dy, dx, phase), valid: valid)
        if delivered && phase != nil {
            scrollWindow = window.id
            scrollPoint = point
            scrollEnd = Task { [weak self] in
                try? await Task.sleep(for: .milliseconds(110))
                guard !Task.isCancelled, let self else { return }
                self.scrollWindow = nil
                self.scrollPoint = nil
                _ = await self.route(window, point, .scrollWheel, wheel: (0, 0, .ended), valid: valid)
            }
        } else { resetScroll() }
        return delivered
    }

    func resetScroll() {
        scrollEnd?.cancel()
        scrollEnd = nil
        scrollWindow = nil
        scrollPoint = nil
    }

    private func route(_ window: CodexWindow, _ point: CGPoint, _ type: CGEventType, identity: Int64 = 0,
                       wheel: (Int32, Int32, CGScrollPhase?)? = nil, valid: @escaping () -> Bool) async -> Bool {
        guard request == nil, valid(), !Task.isCancelled, CGPreflightPostEventAccess(), prepare(),
              let probe = CGEvent(mouseEventSource: nil, mouseType: .mouseMoved,
                                  mouseCursorPosition: point, mouseButton: .left) else { return false }
        sequence &+= 1
        let tag = prefix | Int64(sequence)
        probe.flags = []
        probe.setIntegerValueField(.eventSourceUserData, value: tag)
        return await withCheckedContinuation { promise in
            request = Request(tag: tag, window: window, point: point, type: type, identity: identity,
                              wheel: wheel, permits: valid, result: promise)
            timeout = Task { [weak self] in
                try? await Task.sleep(for: .milliseconds(180))
                if !Task.isCancelled { self?.finish(tag, accepted: false) }
            }
            probe.post(tap: .cgSessionEventTap)
        }
    }

    private func prepare() -> Bool {
        if taps.count == 2, taps.allSatisfy({ CGEvent.tapIsEnabled(tap: $0) }) { return true }
        for source in sources { CFRunLoopRemoveSource(CFRunLoopGetMain(), source, .commonModes) }
        taps.forEach { CFMachPortInvalidate($0) }
        taps.removeAll()
        sources.removeAll()
        let context = Unmanaged.passUnretained(self).toOpaque()
        let probe = CGEventMask(1) << CGEventType.mouseMoved.rawValue
        let routed = [CGEventType.leftMouseDown, .leftMouseUp, .scrollWheel].reduce(probe) {
            $0 | (CGEventMask(1) << $1.rawValue)
        }
        guard let late = CGEvent.tapCreate(tap: .cgAnnotatedSessionEventTap, place: .headInsertEventTap,
            options: .defaultTap, eventsOfInterest: routed, callback: { _, type, event, ctx in
                MainActor.assumeIsolated { Unmanaged<InputGate>.fromOpaque(ctx!).takeUnretainedValue().verify(type, event) }
            }, userInfo: context) else { return false }
        guard let early = CGEvent.tapCreate(tap: .cgSessionEventTap, place: .headInsertEventTap,
            options: .defaultTap, eventsOfInterest: probe, callback: { _, type, event, ctx in
                MainActor.assumeIsolated { Unmanaged<InputGate>.fromOpaque(ctx!).takeUnretainedValue().promote(type, event) }
            }, userInfo: context) else {
            CFMachPortInvalidate(late)
            return false
        }
        taps = [late, early]
        sources = taps.compactMap { CFMachPortCreateRunLoopSource(nil, $0, 0) }
        for source in sources { CFRunLoopAddSource(CFRunLoopGetMain(), source, .commonModes) }
        for tap in taps { CGEvent.tapEnable(tap: tap, enable: true) }
        return sources.count == 2 && taps.allSatisfy { CGEvent.tapIsEnabled(tap: $0) }
    }

    private func tag(_ event: CGEvent) -> Int64? {
        let value = event.getIntegerValueField(.eventSourceUserData)
        return value >> 32 == prefix >> 32 && event.getIntegerValueField(.eventSourceUnixProcessID) == Int64(getpid()) ? value : nil
    }

    private func promote(_ type: CGEventType, _ event: CGEvent) -> Unmanaged<CGEvent>? {
        if type == .tapDisabledByTimeout || type == .tapDisabledByUserInput { return nil }
        guard let tag = tag(event) else { return Unmanaged.passUnretained(event) }
        guard let request, request.tag == tag, request.permits(), let late = taps.first,
              CGEvent.tapIsEnabled(tap: late) else { finish(tag, accepted: false); return nil }
        if request.wheel == nil {
            event.type = request.type
            event.setIntegerValueField(.mouseEventNumber, value: request.identity)
            event.setIntegerValueField(.mouseEventClickState, value: 1)
            event.setDoubleValueField(.mouseEventPressure, value: request.type == .leftMouseDown ? 1 : 0)
        }
        return Unmanaged.passUnretained(event)
    }

    private func verify(_ type: CGEventType, _ event: CGEvent) -> Unmanaged<CGEvent>? {
        if type == .tapDisabledByTimeout || type == .tapDisabledByUserInput { return nil }
        guard let tag = tag(event) else { return Unmanaged.passUnretained(event) }
        guard let request, request.tag == tag else { return nil }
        let target = request.window
        let correct = event.getIntegerValueField(.eventTargetUnixProcessID) == Int64(target.pid) &&
            event.getIntegerValueField(.mouseEventWindowUnderMousePointer) == Int64(target.id) &&
            event.getIntegerValueField(.mouseEventWindowUnderMousePointerThatCanHandleThisEvent) == Int64(target.id)
        guard correct, request.permits(),
              hypot(event.location.x - request.point.x, event.location.y - request.point.y) < 3,
              type == (request.wheel == nil ? request.type : .mouseMoved) else {
            finish(tag, accepted: false)
            return nil
        }
        if let (dy, dx, phase) = request.wheel {
            guard let wheel = CGEvent(scrollWheelEvent2Source: nil, units: .pixel, wheelCount: 2,
                                      wheel1: dy, wheel2: dx, wheel3: 0) else {
                finish(tag, accepted: false)
                return nil
            }
            event.type = .scrollWheel
            for field in [CGEventField.scrollWheelEventDeltaAxis1, .scrollWheelEventFixedPtDeltaAxis1, .scrollWheelEventPointDeltaAxis1,
                          .scrollWheelEventDeltaAxis2, .scrollWheelEventFixedPtDeltaAxis2, .scrollWheelEventPointDeltaAxis2,
                          .scrollWheelEventIsContinuous] {
                event.setDoubleValueField(field, value: wheel.getDoubleValueField(field))
            }
            if let phase { event.setIntegerValueField(.scrollWheelEventScrollPhase, value: Int64(phase.rawValue)) }
        }
        finish(tag, accepted: true)
        return Unmanaged.passUnretained(event)
    }

    private func finish(_ tag: Int64, accepted: Bool) {
        guard let current = request, current.tag == tag else { return }
        request = nil
        timeout?.cancel()
        timeout = nil
        current.result.resume(returning: accepted)
    }

    func type(_ text: String, in window: CodexWindow, confirmed: Bool) throws {
        guard text.utf8.count <= 20_000, window.acceptsKeyboard, confirmed || window.editor() != nil, CGPreflightPostEventAccess() else {
            throw RemoteError.unavailable("请先轻点 Codex 输入框")
        }
        var chunk: [UInt16] = []
        for character in text {
            let units = Array(String(character).utf16)
            if chunk.count + units.count > 20 {
                if !chunk.isEmpty { try key(0, text: chunk, in: window, confirmed: confirmed) }
                chunk.removeAll(keepingCapacity: true)
            }
            if units.count > 20 { throw RemoteError.unsupported }
            chunk.append(contentsOf: units)
        }
        if !chunk.isEmpty { try key(0, text: chunk, in: window, confirmed: confirmed) }
    }

    func key(_ code: CGKeyCode, text: [UInt16] = [], in window: CodexWindow, confirmed: Bool) throws {
        guard window.acceptsKeyboard, confirmed || window.editor() != nil, CGPreflightPostEventAccess() else {
            throw RemoteError.unavailable("Codex 输入框尚未获得焦点")
        }
        try postKey(code, modifiers: [], text: text, to: window.pid)
    }

    func shortcut(_ shortcut: CodexShortcut, in window: CodexWindow?, valid: () -> Bool) async throws {
        guard valid(), Desktop.unlocked, !IsSecureEventInputEnabled(), CGPreflightPostEventAccess() else {
            throw RemoteError.unavailable("当前无法向 Codex 发送快捷键")
        }
        guard let window, window.available else {
            throw RemoteError.unavailable("Codex 专用窗口尚未就绪")
        }
        if !window.acceptsKeyboard { try await window.bringForward(valid: valid) }
        guard valid(), window.available, window.acceptsKeyboard else {
            throw RemoteError.unavailable("Mac 暂未切回 Codex 专用窗")
        }
        switch shortcut {
        case .closeFloatingWindow, .hidePictureInPicture:
            try await window.hideComputerUsePreview(valid: valid)
        case .toggleTabs:
            try postKey(CGKeyCode(kVK_ANSI_B), modifiers: [.maskCommand, .maskShift], to: window.pid)
        case .toggleSidebar:
            try postKey(CGKeyCode(kVK_ANSI_S), modifiers: [.maskCommand, .maskShift], to: window.pid)
        }
    }

    private func postKey(_ code: CGKeyCode, modifiers: CGEventFlags, text: [UInt16] = [], to pid: pid_t) throws {
        guard let down = CGEvent(keyboardEventSource: nil, virtualKey: code, keyDown: true),
              let up = CGEvent(keyboardEventSource: nil, virtualKey: code, keyDown: false) else {
            throw RemoteError.unavailable("无法构造 Codex 按键事件")
        }
        for event in [down, up] {
            event.flags = modifiers
            if !text.isEmpty {
                text.withUnsafeBufferPointer {
                    event.keyboardSetUnicodeString(stringLength: $0.count, unicodeString: $0.baseAddress)
                }
            }
            event.postToPid(pid)
        }
    }
}
