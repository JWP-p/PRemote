import AppKit
import ApplicationServices
import CryptoKit
import Foundation
import OSLog
import ScreenCaptureKit
import ServiceManagement
import SwiftUI

struct Command: Codable {
    let type: String
    var session: String?
    var index: UInt64?
    var x: Double?
    var y: Double?
    var dx: Double?
    var dy: Double?
    var width: Int?
    var height: Int?
    var request: String?
    var text: String?
    var flag: Bool?
    var keyboard: Bool?

    init(_ type: String) { self.type = type }
}

@MainActor
final class Host: ObservableObject {
    @Published var screen = false
    @Published var accessibility = false
    @Published var status = "正在准备服务…"
    @Published var online = false
    @Published var transportReady = false
    @Published var needsKeychainAccess = false
    @Published var paired = false
    @Published private(set) var hasIdentity = false
    @Published private var pairingInvitation: PairingInvitation?
    @Published private(set) var tailnetLoginURL: URL?
    @Published private var pairingApproval: PairingApproval?
    @Published var startsAtLogin = SMAppService.mainApp.status == .enabled
    @Published var watchdog = SMAppService.agent(plistName: "app.premote.mac.watchdog.plist").status == .enabled
    @Published var preventIdleSleep = UserDefaults.standard.bool(forKey: "prevent-idle-sleep")
    @Published var paused = UserDefaults.standard.bool(forKey: "paused")
    @Published private(set) var screenSharingConfigured = false
    private var booted = false
    private var loadingCredentials = false
    private var credentials: VaultRecord?
    private var tailnetBridge: EmbeddedTailnet?
    private var tailnetAddress: String?
    private var identity: P256.Signing.PrivateKey?
    private var hello: Hello?
    private var ephemeral: P256.KeyAgreement.PrivateKey?
    private var channel: Channel?
    private var authorizedUntil: ContinuousClock.Instant?
    private var activity: ContinuousClock.Instant?
    private var hostTimer: Task<Void, Never>?
    private var retryAt: ContinuousClock.Instant?
    private let wire = Transport()
    private let input = InputGate()
    private let power = Power()
    private let log = Logger(subsystem: "app.premote.mac", category: "session")
    private var target: CodexWindow?
    private var restoreOnUnlock: CodexWindow?
    private var capture: Capture?
    private var captureID: UUID?
    private var changeWindow: Task<Void, Never>?
    private var firstFrameDeadline: ContinuousClock.Instant?
    private var captureWasRetried = false
    private var resizeWindow: Task<Void, Never>?
    private var pointerTask: Task<Void, Never>?
    private var shortcutTask: Task<Void, Never>?
    private var pendingScroll: (Command, ContinuousClock.Instant)?
    private var session: String?
    private var lastPicture: Picture?
    private var pendingPicture: Picture?
    private var minimumIndex: UInt64 = 1
    private var lastKeyframe: ContinuousClock.Instant?
    private var lastScrollReport: ContinuousClock.Instant?
    private var lastProgress: (UInt64, UInt64)?
    private var pressure = 0
    private var healthy = 0
    private var quality = 0
    private var normalViewport: (Int, Int)?
    private var resizedViewport: (Int, Int, Bool)?
    private var liveSize: CGSize?
    private var usingOriginalWindowSize = false
    private var resumeAfterUnlock = false
    private var unlockRequest: (id: String, deadline: ContinuousClock.Instant)?
    private var unlockTask: Task<Void, Never>?
    private var lastUnlockAttempt: ContinuousClock.Instant?
    private var editing = false
    private var verifiedTap = false
    private var confirmedEditor = false

    var invitation: String { pairingInvitation?.text ?? "" }
    var invitationContainsEnrollment: Bool { pairingInvitation?.containsEnrollmentKey == true }
    var pendingApproval: String? { pairingApproval?.code }
    var canMakeInvitation: Bool { !paused && tailnetBridge != nil && tailnetAddress != nil }

    func start() {
        guard !booted else { return }
        booted = true
        wire.onRead = { [weak self] in self?.receive($0) }
        wire.onStop = { [weak self] in
            guard let self else { return }
            self.resetPeer()
            self.transportReady = false
            self.status = "Tailscale 私网连接中断，正在恢复…"
            self.retryAt = .now + .seconds(3)
        }
        wire.onDrain = { [weak self] in self?.flushVideo() }
        load()
        hostTimer = Task { [weak self] in
            while !Task.isCancelled {
                try? await Task.sleep(for: .milliseconds(400))
                self?.tick()
            }
        }
    }

    func refreshPermissions() {
        let recording = CGPreflightScreenCaptureAccess()
        let trusted = AXIsProcessTrusted()
        if recording != screen { screen = recording }
        if trusted != accessibility { accessibility = trusted }
    }

    func requestScreen() {
        _ = CGRequestScreenCaptureAccess()
        openPrivacy("Privacy_ScreenCapture")
    }

    func requestAccessibility() {
        let options = [kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String: true] as CFDictionary
        _ = AXIsProcessTrustedWithOptions(options)
        openPrivacy("Privacy_Accessibility")
    }

    private func openPrivacy(_ name: String) {
        if let settings = URL(string: "x-apple.systempreferences:com.apple.preference.security?" + name) {
            NSWorkspace.shared.open(settings)
        }
    }

    func load(allowKeychainPrompt: Bool = false) {
        guard !loadingCredentials else { return }
        loadingCredentials = true
        needsKeychainAccess = false
        status = allowKeychainPrompt ? "正在等待 macOS 确认钥匙串授权…" : "正在读取本机凭据…"
        Task {
            defer { loadingCredentials = false }
            do {
                let record = try await Task.detached(priority: .userInitiated) {
                    try Vault.load(allowInteraction: allowKeychainPrompt)
                }.value
                identity = try P256.Signing.PrivateKey(rawRepresentation: record.secretKey)
                credentials = record
                paired = record.phone != nil
                hasIdentity = true
                screenSharingConfigured = record.screenSharingPassword != nil
                refreshPermissions()
                log.notice("启动权限 屏幕录制 \(self.screen, privacy: .public) 辅助功能 \(self.accessibility, privacy: .public)")
                if !paused { connect() }
                else { status = "远控已暂停" }
            } catch {
                if case RemoteError.keychain = error { needsKeychainAccess = true }
                status = error.localizedDescription
            }
        }
    }

    func configureLockScreen(_ password: String?) async throws {
        guard Desktop.unlocked else { throw RemoteError.authentication }
        if let password {
            guard LockScreen.localSharingRestricted else {
                throw RemoteError.unavailable("请先限制屏幕共享只接受本机连接")
            }
            guard LockScreen.validSharingPassword(password) else {
                throw RemoteError.unavailable("请输入屏幕共享里单独设置的 8 位 VNC 密码")
            }
            try await LockScreen.verifySharing(password)
        }
        guard Desktop.unlocked, var record = credentials else { throw RemoteError.authentication }
        record.screenSharingPassword = password
        try Vault.save(record)
        credentials = record
        screenSharingConfigured = password != nil
    }

    func openSharingSettings() {
        if let url = URL(string: "x-apple.systempreferences:com.apple.Sharing-Settings.extension") {
            NSWorkspace.shared.open(url)
        }
    }

    func makeInvitation(phoneAuthKey: String = "") {
        do {
            guard canMakeInvitation, let identity, let credentials,
                  let address = tailnetAddress else { throw RemoteError.unavailable("内置 Tailscale 私网尚未就绪") }
            pairingInvitation = try PairingInvitation(address: address, credentials: credentials,
                                                      identity: identity, enrollmentKey: phoneAuthKey)
        } catch { status = error.localizedDescription }
    }

    func copyInvite() {
        guard !invitation.isEmpty, !invitationContainsEnrollment else { return }
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(invitation, forType: .string)
    }

    func clearInvite() {
        pairingInvitation = nil
    }

    func approve() {
        guard let pairingApproval, var record = credentials, channel != nil else { return }
        do {
            record.phone = pairingApproval.phone
            try Vault.save(record)
            credentials = record
            tailnetBridge?.authorizeAndroidDebugging(record.phone)
            paired = true
            self.pairingApproval = nil
            authenticated()
        } catch { status = error.localizedDescription }
    }

    func decline() {
        if pendingApproval != nil { send(Command("denied")) }
        resetPeer()
        connect()
    }

    func forget() {
        guard var record = credentials else { return }
        do {
            record.phone = nil
            try Vault.save(record)
            credentials = record
            tailnetBridge?.authorizeAndroidDebugging(nil)
            paired = false
            clearInvite()
            setPaused(false)
        } catch { status = error.localizedDescription }
    }

    func setPaused(_ value: Bool) {
        paused = value
        UserDefaults.standard.set(value, forKey: "paused")
        if value {
            retryAt = nil
            wire.stop()
            tailnetBridge = nil
            tailnetAddress = nil
            tailnetLoginURL = nil
            clearInvite()
            resetPeer()
            transportReady = false
            status = "远控已暂停"
        } else { connect() }
    }

    func setLogin(_ value: Bool) {
        do {
            if value { try SMAppService.mainApp.register() }
            else { try SMAppService.mainApp.unregister() }
        } catch { status = error.localizedDescription }
        startsAtLogin = SMAppService.mainApp.status == .enabled
    }

    func setWatchdog(_ value: Bool) {
        let service = SMAppService.agent(plistName: "app.premote.mac.watchdog.plist")
        do { if value { try service.register() } else { try service.unregister() } }
        catch { status = error.localizedDescription }
        watchdog = service.status == .enabled
        if value && service.status == .requiresApproval { SMAppService.openSystemSettingsLoginItems() }
    }

    func setPreventIdleSleep(_ value: Bool) {
        preventIdleSleep = value
        UserDefaults.standard.set(value, forKey: "prevent-idle-sleep")
        if !value { power.update(connected: false) }
    }

    private func connect() {
        guard !paused else { return }
        retryAt = nil
        resetPeer()
        transportReady = false
        guard let record = credentials else {
            status = "未能读取本机连接身份"
            return
        }
        do {
            if tailnetBridge == nil {
                tailnetBridge = try EmbeddedTailnet(seed: record.transportSeed,
                                                    localToken: record.tailnet.macToken, phoneToken: record.tailnet.phoneToken)
                tailnetBridge?.authorizeAndroidDebugging(record.phone)
            }
            wire.stop()
            status = "正在启动内置 Tailscale…"
            advanceTailnet()
        } catch {
            status = error.localizedDescription
            retryAt = .now + .seconds(3)
        }
    }

    private func advanceTailnet() {
        guard !paused, retryAt == nil, let bridge = tailnetBridge, let native = bridge.status(),
              let profile = credentials?.tailnet else { return }
        switch native.phase {
        case "ready":
            if tailnetLoginURL != nil { tailnetLoginURL = nil }
            if let address = native.address, !wire.running {
                tailnetAddress = address
                wire.start(bridge.request(token: profile.macToken), session: EmbeddedTailnet.session)
            }
        case "login":
            let url = native.loginURL
            let allowed = url?.scheme == "https" && url?.host == "login.tailscale.com" && url?.user == nil
            let loginURL = allowed ? url : nil
            if tailnetLoginURL != loginURL { tailnetLoginURL = loginURL }
            if status != "等待此 Mac 加入 Tailscale 私网" { status = "等待此 Mac 加入 Tailscale 私网" }
        case "approval":
            if tailnetLoginURL != nil { tailnetLoginURL = nil }
            if status != "等待你在 Tailscale 批准这台 Mac" { status = "等待你在 Tailscale 批准这台 Mac" }
        case "error":
            tailnetBridge = nil
            tailnetAddress = nil
            if tailnetLoginURL != nil { tailnetLoginURL = nil }
            status = "内置 Tailscale 连接失败，正在重试…"
            retryAt = .now + .seconds(3)
        default: break
        }
    }

    private func receive(_ message: URLSessionWebSocketTask.Message) {
        var stage = "读取消息"
        do {
            switch message {
            case .string(let text):
                guard text.utf8.count <= 4096, let object = try JSONSerialization.jsonObject(with: Data(text.utf8)) as? [String: Any]
                else { throw RemoteError.invalid }
                if object["op"] as? String == "peer" {
                    transportReady = true
                    if object["online"] as? Bool == true {
                        stage = "生成 Mac 身份握手"
                        try beginHello()
                    }
                    else {
                        resetPeer()
                        status = "Tailscale 私网就绪，等待手机连接"
                    }
                } else if object["op"] as? String == "hello" {
                    stage = "验证手机身份握手"
                    try completeHello(Data(text.utf8))
                }
            case .data(let data):
                guard let channel, pendingApproval == nil else { return }
                stage = "验证会话数据"
                let opened = try channel.open(data)
                guard opened.first == 0, opened.count <= 32_768 else { throw RemoteError.invalid }
                let command = try JSONDecoder().decode(Command.self, from: opened.dropFirst())
                receive(command)
            @unknown default: throw RemoteError.invalid
            }
        } catch {
            let failure = (error as? Hello.VerificationFailure)?.rawValue ?? String(describing: type(of: error))
            log.notice("校验失败 \(stage, privacy: .public) \(failure, privacy: .public)")
            wire.stop()
            resetPeer()
            transportReady = false
            status = "设备验证未通过，正在重连…"
            retryAt = .now + .seconds(3)
        }
    }

    private func beginHello() throws {
        resetPeer()
        guard let identity, let profile = credentials?.tailnet else { throw RemoteError.invalid }
        let key = P256.KeyAgreement.PrivateKey()
        let hello = try Hello.mac(identity: identity, ephemeral: key, group: profile.group)
        ephemeral = key
        self.hello = hello
        let bytes = try JSONEncoder().encode(hello)
        wire.put(.string(String(decoding: bytes, as: UTF8.self)))
        status = "正在验证手机身份…"
    }

    private func completeHello(_ body: Data) throws {
        guard channel == nil, let hello, let ephemeral, let record = credentials else { throw RemoteError.authentication }
        let group = record.tailnet.group
        let phone = try JSONDecoder().decode(Hello.self, from: body)
        let allowed = try phone.validatePhone(group: group, challenge: hello.nonce, known: record.phone,
                                              invite: pairingInvitation?.validSecret)
        channel = try Channel(mac: hello, phone: phone, group: group, ephemeral: ephemeral)
        self.hello = nil
        self.ephemeral = nil
        if allowed.needsApproval {
            let approval = PairingApproval(phone: allowed.publicKey, macHello: hello, phoneHello: phone, group: group)
            pairingApproval = approval
            var verify = Command("pair-check")
            verify.text = approval.code
            send(verify)
            status = "请在两端核对 6 位配对码"
        } else { authenticated() }
    }

    private func authenticated() {
        clearInvite()
        authorizedUntil = .now + .seconds(12)
        online = true
        transportReady = true
        log.notice("已验证绑定手机身份")
        status = "手机已通过 Tailscale 私网连接"
        send(Command("accepted"))
    }

    private func receive(_ command: Command) {
        guard online, authorizedUntil.map({ $0 > .now }) == true else { return }
        switch command.type {
        case "lease":
            authorizedUntil = .now + .seconds(10)
            if command.session == session, let shown = command.index, let sent = lastPicture?.number,
               shown > 0, shown <= sent {
                target?.confirmFirstFrame()
                if firstFrameDeadline != nil { log.notice("手机已确认收到专用窗画面") }
                firstFrameDeadline = nil
                observe(shown: shown, sent: sent)
            }
        case "stop":
            stopCapture()
            resumeAfterUnlock = false
            cancelUnlock()
        case "open":
            guard let width = command.width, let height = command.height,
                  (150...10_000).contains(width), (150...10_000).contains(height) else { return }
            normalViewport = (width, height)
            if Desktop.unlocked {
                cancelUnlock()
                open(width: width, height: height)
            } else {
                var notice = Command("locked")
                if !resumeAfterUnlock { notice.flag = power.wakeDisplay() }
                resumeAfterUnlock = true
                if command.flag == true, Desktop.lockedForCurrentUser {
                    offerUnlock(for: &notice)
                }
                send(notice)
            }
        case "unlock": submitUnlock(command)
        case "shortcut": runShortcut(command)
        default:
            guard let session, command.session == session, Desktop.unlocked,
                  let target else { return }
            if ["tap", "scroll", "text", "key"].contains(command.type) { activity = .now }
            switch command.type {
            case "tap", "scroll": pointer(command, target: target, session: session)
            case "keyboard":
                guard verifiedTap, target.acceptsKeyboard else { return }
                editing = true
                confirmedEditor = true
                var response = Command("tap-result")
                response.request = command.request
                response.keyboard = true
                send(response)
            case "keyboard-end":
                editing = false
                confirmedEditor = false
            case "text":
                guard editing, let text = command.text else { return }
                do { try input.type(text, in: target, confirmed: confirmedEditor); capture?.interact() }
                catch { notice(error.localizedDescription) }
            case "key":
                guard editing, let key = command.text, let number: UInt16 = ["delete":51, "return":36][key] else { return }
                do { try input.key(number, in: target, confirmed: confirmedEditor); capture?.interact() }
                catch { notice(error.localizedDescription) }
            case "viewport": resize(command, target: target, session: session)
            case "keyframe":
                if lastKeyframe.map({ $0.duration(to: .now) >= .milliseconds(275) }) != false {
                    lastKeyframe = .now
                    capture?.keyframe()
                }
            default: break
            }
        }
    }

    private func runShortcut(_ command: Command) {
        guard command.session == session, Desktop.unlocked, shortcutTask == nil,
              let name = command.text, let shortcut = CodexShortcut(rawValue: name) else { return }
        let selected = target
        let expected = session
        shortcutTask = Task { [weak self] in
            guard let self else { return }
            defer { if !Task.isCancelled { self.shortcutTask = nil } }
            let valid = {
                !Task.isCancelled && self.online && self.session == expected && Desktop.unlocked &&
                    self.authorizedUntil.map({ $0 > .now }) == true
            }
            do {
                var window = selected
                if window == nil && (shortcut.hidesPreview || shortcut == .toggleTabs) {
                    window = try await Desktop.select(originalSize: true)
                }
                try await self.input.shortcut(shortcut, in: window, valid: valid)
                guard valid() else { return }
                self.activity = .now
                self.capture?.interact()
                self.log.notice("已执行 Codex 控制 \(shortcut.rawValue, privacy: .public)")
            } catch {
                if valid() { self.notice(error.localizedDescription) }
            }
        }
    }

    private func offerUnlock(for notice: inout Command) {
        guard screenSharingConfigured, LockScreen.localSharingRestricted else {
            notice.text = "Mac 已锁屏 · 请先在 Mac 的 PRemote 设置自动解锁"
            return
        }
        guard unlockTask == nil, unlockRequest == nil else {
            notice.text = "Mac 已锁屏 · 正在准备解锁"
            return
        }
        guard lastUnlockAttempt.map({ $0.duration(to: .now) >= .seconds(60) }) != false else {
            notice.text = "自动解锁暂停 · 请核对密码后稍后重试"
            return
        }
        let request = UUID().uuidString
        unlockRequest = (request, .now + .seconds(12))
        notice.request = request
    }

    private func submitUnlock(_ command: Command) {
        guard unlockTask == nil, resumeAfterUnlock, Desktop.lockedForCurrentUser,
              let request = unlockRequest, request.deadline > .now, request.id == command.request,
              let password = command.text, LockScreen.validAccountPassword(password),
              let sharing = credentials?.screenSharingPassword else { return }
        unlockRequest = nil
        lastUnlockAttempt = .now
        notice("正在由 macOS 验证密码…")
        unlockTask = Task { [weak self] in
            guard let self else { return }
            defer { if !Task.isCancelled { self.unlockTask = nil } }
            do {
                try await LockScreen.submit(accountPassword: password, sharingPassword: sharing) {
                    self.online && self.authorizedUntil.map { $0 > .now } == true &&
                        self.resumeAfterUnlock && Desktop.lockedForCurrentUser
                }
                for _ in 0..<8 {
                    if Desktop.unlocked { return }
                    try await Task.sleep(for: .milliseconds(300))
                }
                self.notice("Mac 仍处于锁屏 · 请检查保存的密码或屏幕共享设置")
            } catch {
                if !Task.isCancelled, !Desktop.unlocked { self.notice(error.localizedDescription) }
            }
        }
    }

    private func cancelUnlock() {
        unlockRequest = nil
        unlockTask?.cancel()
        unlockTask = nil
    }

    private func open(width: Int, height: Int, retryingCapture: Bool = false) {
        if changeWindow != nil && !retryingCapture {
            if let session {
                announceWindow(session)
                capture?.keyframe()
            } else { send(Command("opening")) }
            return
        }
        let current = target
        let keepOriginalSize = retryingCapture && usingOriginalWindowSize
        stopCapture(restoreWindow: false)
        target = current
        let id = UUID()
        captureID = id
        captureWasRetried = retryingCapture
        activity = .now
        send(Command("opening"))
        changeWindow = Task { [weak self] in
            guard let self else { return }
            defer { if self.captureID == id { self.changeWindow = nil } }
            do {
                let recovery = Desktop.Recovery(valid: {
                    !Task.isCancelled && self.captureID == id && self.online && Desktop.unlocked &&
                        self.authorizedUntil.map({ $0 > .now }) == true
                }, allowNewWindow: !retryingCapture, switchingSpace: {
                    self.log.notice("正在切到原专用窗所在的桌面")
                    self.notice("正在切到原专用窗所在的桌面…")
                }, leavingFullScreen: {
                    self.log.notice("正在退出原专用窗的全屏")
                    self.notice("正在退出原专用窗的全屏…")
                }, leavingBlockingFullScreen: {
                    self.notice("正在让当前全屏窗口回到普通桌面…")
                }, startingCodex: {
                    self.send(Command("opening"))
                    self.notice("正在等待 Codex 的启动窗口…")
                }, openingNewWindow: {
                    self.notice("正在新建 Codex 专用窗…")
                })
                let window = try await Desktop.select(keeping: current, originalSize: keepOriginalSize, recovery: recovery)
                try Task.checkCancellation()
                guard self.captureID == id, self.online, Desktop.unlocked else { throw RemoteError.authentication }
                self.target = window
                try await window.bringForward(valid: recovery.valid)
                let actualSize: () async throws -> (SCWindow, CGRect, Bool) = {
                    let (source, frame) = try await Desktop.captureSource(for: window, originalSize: true)
                    return (source, frame, true)
                }
                let prepared: (SCWindow, CGRect, Bool)
                if keepOriginalSize {
                    prepared = try await actualSize()
                } else {
                    prepared = try await WindowGeometryRecovery.prepare(
                        standard: {
                            try await window.resize(width: width, height: height, requiresFit: true)
                            let (source, frame) = try await Desktop.captureSource(for: window)
                            return (source, frame, false)
                        },
                        original: actualSize,
                        onFallback: { self.notice("正在按原专用窗的当前尺寸连接…") })
                }
                let (source, frame, originalSize) = prepared
                guard !Task.isCancelled, self.captureID == id, self.online else { return }
                self.usingOriginalWindowSize = originalSize
                self.liveSize = frame.size
                self.resizedViewport = (width, height, false)
                self.session = id.uuidString
                let video = Capture(output: { [weak self] picture in
                    Task { @MainActor in self?.picture(picture, id: id) }
                }, failed: { [weak self] in
                    Task { @MainActor in
                        guard let self, self.captureID == id else { return }
                        self.recoverFirstFrameOrReport("画面同步已暂停，请轻点重试")
                    }
                })
                self.capture = video
                self.firstFrameDeadline = .now + .seconds(7)
                self.announceWindow(id.uuidString)
                try await video.start(window: source, frame: frame)
                guard !Task.isCancelled, self.captureID == id else { video.stop(); return }
                self.log.notice("已登记 Codex 专用窗口 \(window.id, privacy: .public) · 进程 \(window.pid, privacy: .public) · \(Int(frame.width), privacy: .public)×\(Int(frame.height), privacy: .public) · 原尺寸 \(originalSize, privacy: .public)")
            } catch {
                guard !Task.isCancelled, self.captureID == id else { return }
                self.stopCapture()
                if let geometry = error as? WindowGeometryFailure {
                    self.log.notice("原专用窗恢复失败 \(String(describing: geometry), privacy: .public)")
                }
                self.notice(error.localizedDescription)
                self.send(Command("unavailable"))
            }
        }
    }

    private func announceWindow(_ session: String) {
        var state = Command("window")
        state.session = session
        send(state)
    }

    private func recoverFirstFrameOrReport(_ message: String) {
        if firstFrameDeadline != nil, !captureWasRetried, online, Desktop.unlocked,
           authorizedUntil.map({ $0 > .now }) == true, let (width, height) = normalViewport {
            log.notice("首帧未确认，重新采集已登记的 Codex 专用窗口")
            open(width: width, height: height, retryingCapture: true)
            return
        }
        stopCapture()
        notice(message)
        send(Command("unavailable"))
    }

    private func resize(_ command: Command, target: CodexWindow, session: String) {
        guard let width = command.width, let height = command.height, let keyboard = command.keyboard,
              keyboard == false || editing, (150...10_000).contains(width), (150...10_000).contains(height) else { return }
        if !keyboard { normalViewport = (width, height) }
        let landscape = normalViewport.map { $0.0 > $0.1 } ?? (width > height)
        let reset = command.flag == true && !keyboard
        if reset && target.isFullScreen {
            open(width: width, height: height)
            return
        }
        if usingOriginalWindowSize && !reset { return }
        if !reset, let resizedViewport, resizedViewport == (width, height, keyboard) { return }
        resizeWindow?.cancel()
        resizeWindow = Task { [weak self] in
            guard let self else { return }
            defer { if !Task.isCancelled { self.resizeWindow = nil } }
            do {
                try await target.resize(width: width, height: height, keyboard: keyboard, landscape: landscape)
                guard !Task.isCancelled, self.session == session else { return }
                self.usingOriginalWindowSize = false
                self.resizedViewport = (width, height, keyboard)
                let actualSize = Desktop.bounds(target.element)?.size
                self.updateSize(actualSize)
                if !keyboard, let actualSize {
                    do { try await self.capture?.updateOutputOrientation(for: actualSize) }
                    catch { self.log.error("无法调整视频画布方向：\(error.localizedDescription, privacy: .public)") }
                }
                guard !Task.isCancelled, self.session == session else { return }
                self.capture?.interact()
                if reset {
                    self.capture?.keyframe()
                    self.log.notice("已原位调整 Codex 专用窗口 \(target.id, privacy: .public) · \(width, privacy: .public)×\(height, privacy: .public)")
                }
            } catch { if !Task.isCancelled { self.notice(error.localizedDescription) } }
        }
    }

    private func updateSize(_ size: CGSize?) {
        guard let size, size.width > 0, size.height > 0 else { return }
        if let liveSize, abs(size.width - liveSize.width) < 3 && abs(size.height - liveSize.height) < 3 { return }
        liveSize = size
        minimumIndex = (lastPicture?.number ?? 0) + 1
        capture?.keyframe()
    }

    private func pointer(_ command: Command, target: CodexWindow, session: String) {
        if command.type == "tap", target.isFullScreen, let (width, height) = normalViewport {
            open(width: width, height: height)
            return
        }
        guard let x = command.x, let y = command.y, (0...1).contains(x), (0...1).contains(y),
              let frame = command.index, let picture = lastPicture, frame >= minimumIndex, frame <= picture.number,
              resizeWindow == nil, abs(command.dy ?? 0) <= 0.15, abs(command.dx ?? 0) <= 0.15 else { return }
        if pointerTask != nil {
            if command.type == "scroll" {
                let now = ContinuousClock.now
                var combined = command
                var receivedAt = now
                if let (previous, time) = pendingScroll, time.duration(to: now) < .milliseconds(85),
                   previous.x == x, previous.y == y, (previous.index ?? 0) >= minimumIndex,
                   (previous.dx == nil) == (command.dx == nil) {
                    if let dx = command.dx { combined.dx = min(0.15, max(-0.15, dx + (previous.dx ?? 0))) }
                    if let dy = command.dy { combined.dy = min(0.15, max(-0.15, dy + (previous.dy ?? 0))) }
                    receivedAt = time
                }
                pendingScroll = (combined, receivedAt)
            }
            return
        }
        let now = ContinuousClock.now
        capture?.interact()
        pointerTask = Task { [weak self] in
            guard let self else { return }
            defer {
                if self.session == session {
                    self.pointerTask = nil
                    if let (next, received) = self.pendingScroll {
                        self.pendingScroll = nil
                        if received.duration(to: .now) < .milliseconds(85) { self.pointer(next, target: target, session: session) }
                    }
                }
            }
            let valid = {
                self.session == session && self.authorizedUntil.map({ $0 > .now }) == true &&
                    Desktop.unlocked && frame >= self.minimumIndex && self.resizeWindow == nil
            }
            do {
                if command.type == "tap", valid() {
                    Desktop.dismissBlockingMenu(app: target.app, process: target.process)
                }
                let focused = Desktop.item(target.app, kAXFocusedWindowAttribute).map { CFEqual($0, target.element) } == true
                if !target.process.isActive || !focused || target.screenBounds() == nil {
                    try await target.bringForward(valid: valid)
                }
                guard valid(), let bounds = target.screenBounds(), let expected = self.liveSize,
                      abs(bounds.width - expected.width) <= 4 && abs(bounds.height - expected.height) <= 4 else { return }
                let visibleAspect = Double(picture.width) * Double(picture.region.width) /
                    (Double(picture.height) * Double(picture.region.height))
                guard abs(visibleAspect / (bounds.width / bounds.height) - 1) < 0.05 else { return }
                let point = CGPoint(x: bounds.minX + min(x, 0.9999) * bounds.width,
                                    y: bounds.minY + min(y, 0.9999) * bounds.height)
                if command.type == "tap" {
                    self.editing = false
                    self.verifiedTap = false
                    self.confirmedEditor = false
                    let before = await self.capture?.caretFrame()
                    guard await self.input.click(target, point: point, valid: valid) else {
                        throw RemoteError.unavailable("窗口状态已变化，请轻触重试")
                    }
                    try await Task.sleep(for: .milliseconds(35))
                    guard valid() else { return }
                    self.verifiedTap = target.acceptsKeyboard
                    var native = target.editor(at: point) != nil
                    let detected = !native && self.verifiedTap ? await self.capture?.tappedComposer(x: x, y: y) == true : false
                    guard valid(), self.verifiedTap == target.acceptsKeyboard else { return }
                    if !native && !detected { native = target.editor(at: point) != nil }
                    let caret = !native && !detected && self.verifiedTap
                        ? await self.capture?.caretAppeared(since: before, x: x, y: y) == true : false
                    guard valid(), self.verifiedTap == target.acceptsKeyboard else { return }
                    self.editing = native || detected || caret
                    self.confirmedEditor = detected || caret || (native && target.editor() == nil)
                    var response = Command("tap-result")
                    response.request = command.request
                    response.keyboard = self.editing
                    response.flag = self.verifiedTap
                    self.send(response)
                    self.log.notice("专用窗收到点按 输入框识别 \(self.editing, privacy: .public) · 辅助功能 \(native, privacy: .public) · 文字 \(detected, privacy: .public) · 光标 \(caret, privacy: .public)")
                } else if now.duration(to: .now) < .milliseconds(155) {
                    let dy = Int32(((command.dy ?? 0) * bounds.height).rounded())
                    let dx = Int32(((command.dx ?? 0) * bounds.width).rounded())
                    if dx != 0 || dy != 0 {
                        let delivered = await self.input.scroll(target, point: point, dy: dy, dx: dx, valid: valid)
                        if self.lastScrollReport.map({ $0.duration(to: .now) >= .seconds(2) }) != false {
                            self.lastScrollReport = .now
                            self.log.notice("窗口滚动送达 \(delivered, privacy: .public)")
                        }
                    }
                }
            } catch {
                if command.type == "tap", valid() { self.notice(error.localizedDescription) }
            }
        }
    }

    private func picture(_ picture: Picture, id: UUID) {
        guard captureID == id, online, Desktop.unlocked, authorizedUntil.map({ $0 > .now }) == true else { return }
        pendingPicture = picture
        flushVideo()
    }

    private func flushVideo() {
        guard !wire.busy, let picture = pendingPicture, let channel, let capture else { return }
        pendingPicture = nil
        guard Desktop.unlocked, online else { capture.ready(); return }
        do {
            if let old = lastPicture,
               old.width != picture.width || old.height != picture.height || picture.region.differs(from: old.region) {
                minimumIndex = picture.number
            }
            lastPicture = picture
            wire.put(.data(try channel.seal(picture.bytes)))
            capture.ready()
        } catch { stopCapture() }
    }

    private func observe(shown: UInt64, sent: UInt64) {
        guard shown <= sent, shown > 0 else { return }
        if let (previous, lag) = lastProgress, sent >= previous + 24 {
            let difference = sent - shown
            let worsening = difference >= 12 && difference >= lag + 6
            pressure = worsening ? pressure + 1 : 0
            healthy = difference <= lag + 3 ? healthy + 1 : 0
            let next = pressure >= 2 ? min(2, quality + 1) : healthy >= 4 ? max(0, quality - 1) : quality
            if next != quality { quality = next; capture?.quality(next); pressure = 0; healthy = 0 }
        }
        lastProgress = (sent, sent - shown)
    }

    private func send(_ command: Command) {
        guard let channel, let data = try? JSONEncoder().encode(command),
              let encrypted = try? channel.seal(Data([0]) + data) else { return }
        wire.put(.data(encrypted))
    }

    private func notice(_ text: String) {
        var message = Command("notice")
        message.text = text
        send(message)
    }

    private func tick() {
        refreshPermissions()
        if preventIdleSleep { power.update(connected: hasIdentity && !paused) }
        if let pairingInvitation, pairingInvitation.expiresAt < Date() { clearInvite() }
        if !paused, retryAt.map({ $0 <= .now }) == true { connect() }
        advanceTailnet()
        if online, authorizedUntil.map({ $0 <= .now }) == true {
            wire.stop()
            resetPeer()
            retryAt = .now + .seconds(1)
        }
        if Desktop.unlocked {
            if let restoreOnUnlock { restoreOnUnlock.restore(); self.restoreOnUnlock = nil }
            if resumeAfterUnlock, online, let (width, height) = normalViewport {
                resumeAfterUnlock = false
                cancelUnlock()
                lastUnlockAttempt = nil
                open(width: width, height: height)
            } else if let target, changeWindow == nil, resizeWindow == nil {
                if target.process.isTerminated {
                    stopCapture()
                    send(Command("unavailable"))
                } else { updateSize(Desktop.bounds(target.element)?.size) }
            }
        } else if captureID != nil {
            resumeAfterUnlock = online
            stopCapture()
            send(Command("locked"))
        }
        if unlockRequest.map({ $0.deadline <= .now }) == true { unlockRequest = nil }
        if let firstFrameDeadline, firstFrameDeadline <= .now {
            recoverFirstFrameOrReport("原专用窗的画面未能同步，请重试")
            return
        }
        if let activity, activity.duration(to: .now) >= .seconds(120) {
            stopCapture()
            send(Command("idle"))
        }
    }

    private func resetPeer() {
        online = false
        pairingApproval = nil
        authorizedUntil = nil
        channel = nil
        ephemeral = nil
        hello = nil
        resumeAfterUnlock = false
        cancelUnlock()
        stopCapture()
    }

    private func stopCapture(restoreWindow: Bool = true) {
        changeWindow?.cancel()
        resizeWindow?.cancel()
        pointerTask?.cancel()
        shortcutTask?.cancel()
        changeWindow = nil
        resizeWindow = nil
        pointerTask = nil
        shortcutTask = nil
        pendingScroll = nil
        input.resetScroll()
        captureID = nil
        firstFrameDeadline = nil
        captureWasRetried = false
        session = nil
        activity = nil
        editing = false
        verifiedTap = false
        confirmedEditor = false
        if restoreWindow, let target {
            if Desktop.unlocked { target.restore() }
            else { restoreOnUnlock = target }
        }
        target = nil
        capture?.stop()
        capture = nil
        pendingPicture = nil
        lastPicture = nil
        lastKeyframe = nil
        lastScrollReport = nil
        lastProgress = nil
        liveSize = nil
        usingOriginalWindowSize = false
        resizedViewport = nil
        minimumIndex = 1
        quality = 0
        pressure = 0
        healthy = 0
    }
}
