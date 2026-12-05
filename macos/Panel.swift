import AppKit
import CoreImage.CIFilterBuiltins
import SwiftUI
import UniformTypeIdentifiers

@main
@MainActor
struct PRemoteApp: App {
    @StateObject private var host: Host

    init() {
        let host = Host()
        _host = StateObject(wrappedValue: host)
        Task { host.start() }
    }

    var body: some Scene {
        WindowGroup("PRemote", id: "premote") {
            Panel(host: host)
                .background(TitaniumWindowConfigurator())
        }
        .windowStyle(.hiddenTitleBar)
        .defaultSize(width: 448, height: 470)
        .windowResizability(.contentMinSize)
    }
}

private struct TitaniumWindowConfigurator: NSViewRepresentable {
    func makeNSView(context: Context) -> NSView {
        let view = NSView()
        DispatchQueue.main.async { configure(view.window) }
        return view
    }
    func updateNSView(_ nsView: NSView, context: Context) {
        DispatchQueue.main.async { configure(nsView.window) }
    }
    private func configure(_ window: NSWindow?) {
        guard let window else { return }
        window.styleMask.insert(.fullSizeContentView)
        window.titlebarAppearsTransparent = true
        window.titleVisibility = .hidden
        window.isMovableByWindowBackground = true
        window.isOpaque = false
        window.backgroundColor = .clear
        window.standardWindowButton(.zoomButton)?.isHidden = true
    }
}

private struct VisualEffectBackdrop: NSViewRepresentable {
    let material: NSVisualEffectView.Material
    let blendingMode: NSVisualEffectView.BlendingMode

    func makeNSView(context: Context) -> NSVisualEffectView {
        let view = NSVisualEffectView()
        view.material = material
        view.blendingMode = blendingMode
        view.state = .active
        return view
    }
    func updateNSView(_ nsView: NSVisualEffectView, context: Context) {
        nsView.material = material
        nsView.blendingMode = blendingMode
        nsView.state = .active
    }
}

private enum TitaniumTheme {
    static func accent(_ scheme: ColorScheme) -> Color {
        scheme == .dark
            ? Color(red: 0.039, green: 0.518, blue: 1.0)
            : Color(red: 0.0, green: 0.478, blue: 1.0)
    }
    static func emerald(_ scheme: ColorScheme) -> Color {
        scheme == .dark
            ? Color(red: 0.188, green: 0.820, blue: 0.345)
            : Color(red: 0.157, green: 0.804, blue: 0.255)
    }
    static func amber(_ scheme: ColorScheme) -> Color {
        scheme == .dark
            ? Color(red: 1.0, green: 0.624, blue: 0.039)
            : Color(red: 0.96, green: 0.57, blue: 0.0)
    }
    static func coral(_ scheme: ColorScheme) -> Color {
        scheme == .dark
            ? Color(red: 1.0, green: 0.271, blue: 0.227)
            : Color(red: 1.0, green: 0.231, blue: 0.188)
    }
    static func cardFill(_ scheme: ColorScheme) -> Color {
        scheme == .dark ? Color.white.opacity(0.065) : Color.white.opacity(0.72)
    }
    static func hairline(_ scheme: ColorScheme) -> Color {
        scheme == .dark ? Color.white.opacity(0.09) : Color.black.opacity(0.07)
    }
    static func borderGradient(_ scheme: ColorScheme) -> LinearGradient {
        LinearGradient(
            colors: scheme == .dark
                ? [Color.white.opacity(0.22), Color.white.opacity(0.05)]
                : [Color.white.opacity(0.95), Color.black.opacity(0.08)],
            startPoint: .top,
            endPoint: .bottom
        )
    }
    static func canvasSheen(_ scheme: ColorScheme) -> LinearGradient {
        LinearGradient(
            colors: scheme == .dark
                ? [Color(red: 0.09, green: 0.10, blue: 0.13).opacity(0.58), Color(red: 0.06, green: 0.07, blue: 0.09).opacity(0.68)]
                : [Color(red: 0.96, green: 0.97, blue: 0.99).opacity(0.62), Color(red: 0.90, green: 0.92, blue: 0.95).opacity(0.55)],
            startPoint: .top,
            endPoint: .bottom
        )
    }
}

private struct TitaniumCard<Content: View>: View {
    @Environment(\.colorScheme) private var scheme
    var padding: CGFloat = 18
    var radius: CGFloat = 18
    @ViewBuilder let content: Content

    var body: some View {
        content
            .padding(padding)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(
                RoundedRectangle(cornerRadius: radius, style: .continuous)
                    .fill(.regularMaterial)
                    .overlay(
                        RoundedRectangle(cornerRadius: radius, style: .continuous)
                            .fill(TitaniumTheme.cardFill(scheme))
                    )
            )
            .overlay(
                RoundedRectangle(cornerRadius: radius, style: .continuous)
                    .strokeBorder(TitaniumTheme.borderGradient(scheme), lineWidth: 0.75)
            )
            .shadow(color: Color.black.opacity(scheme == .dark ? 0.24 : 0.05), radius: 14, x: 0, y: 5)
    }
}

private struct TitaniumPrimaryButtonStyle: ButtonStyle {
    @Environment(\.colorScheme) private var scheme
    @Environment(\.isEnabled) private var isEnabled

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 13.5, weight: .semibold))
            .foregroundStyle(Color.white)
            .padding(.horizontal, 18)
            .padding(.vertical, 9.5)
            .background(
                Capsule(style: .continuous)
                    .fill(
                        LinearGradient(
                            colors: [
                                TitaniumTheme.accent(scheme).opacity(isEnabled ? 1.0 : 0.45),
                                TitaniumTheme.accent(scheme).opacity(isEnabled ? 0.88 : 0.38)
                            ],
                            startPoint: .top,
                            endPoint: .bottom
                        )
                    )
            )
            .overlay(
                Capsule(style: .continuous)
                    .strokeBorder(Color.white.opacity(0.28), lineWidth: 0.6)
            )
            .shadow(color: TitaniumTheme.accent(scheme).opacity(configuration.isPressed ? 0.14 : 0.28), radius: 8, x: 0, y: 3)
            .scaleEffect(configuration.isPressed ? 0.975 : 1.0)
            .animation(.easeOut(duration: 0.14), value: configuration.isPressed)
    }
}

private struct TitaniumGlassButtonStyle: ButtonStyle {
    @Environment(\.colorScheme) private var scheme
    var destructive = false

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 13, weight: .medium))
            .foregroundStyle(destructive ? TitaniumTheme.coral(scheme) : Color.primary)
            .padding(.horizontal, 15)
            .padding(.vertical, 8.5)
            .background(
                Capsule(style: .continuous)
                    .fill(scheme == .dark ? Color.white.opacity(configuration.isPressed ? 0.14 : 0.09)
                                          : Color.white.opacity(configuration.isPressed ? 0.95 : 0.78))
            )
            .overlay(
                Capsule(style: .continuous)
                    .strokeBorder(TitaniumTheme.borderGradient(scheme), lineWidth: 0.7)
            )
            .scaleEffect(configuration.isPressed ? 0.975 : 1.0)
            .animation(.easeOut(duration: 0.14), value: configuration.isPressed)
    }
}

struct Panel: View {
    @Environment(\.colorScheme) private var scheme
    @ObservedObject var host: Host
    @State private var settings = false
    @State private var forget = false
    @State private var sharingPassword = ""
    @State private var unlockSetupMessage = ""
    @State private var checkingUnlockSetup = false
    @State private var copied = false
    @State private var pulse = false
    @State private var showPairing = false
    @State private var phoneAuthKey = ""

    private static let brandImage: NSImage? = {
        if let url = Bundle.main.url(forResource: "BrandIcon", withExtension: "png"),
           let image = NSImage(contentsOf: url) {
            return image
        }
        return NSApp.applicationIconImage
    }()

    var body: some View {
        ZStack {
            VisualEffectBackdrop(material: .underWindowBackground, blendingMode: .behindWindow)
                .ignoresSafeArea()
            TitaniumTheme.canvasSheen(scheme)
                .ignoresSafeArea()

            VStack(spacing: 0) {
                topBar
                    .padding(.top, 30)
                    .padding(.horizontal, 22)
                    .padding(.bottom, 14)

                ScrollView(.vertical, showsIndicators: false) {
                    VStack(alignment: .leading, spacing: 14) {
                        if let url = host.tailnetLoginURL {
                            Link("登录 Tailscale，启用内置直连", destination: url)
                                .buttonStyle(TitaniumPrimaryButtonStyle())
                        }
                        if !host.paired {
                            setupFlow
                        } else {
                            dailyHub
                            if !host.online || !host.invitation.isEmpty || showPairing {
                                pairingCard
                            }
                        }
                        footerBar
                            .padding(.top, 4)
                    }
                    .padding(.horizontal, 22)
                    .padding(.bottom, 22)
                }
            }
        }
        .frame(minWidth: 424, idealWidth: 448, minHeight: 370)
        .task {
            host.start()
            withAnimation(.easeInOut(duration: 1.9).repeatForever(autoreverses: true)) {
                pulse = true
            }
        }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
            host.refreshPermissions()
        }
        .onChange(of: host.online) { _, online in
            if online { showPairing = false }
        }
        .sheet(isPresented: $settings) {
            settingsSheet
        }
    }

    // MARK: - Top Header Bar

    private var topBar: some View {
        HStack(spacing: 12) {
            if let image = Self.brandImage {
                Image(nsImage: image)
                    .resizable()
                    .interpolation(.high)
                    .aspectRatio(contentMode: .fit)
                    .frame(width: 38, height: 38)
                    .clipShape(RoundedRectangle(cornerRadius: 9.5, style: .continuous))
                    .overlay(
                        RoundedRectangle(cornerRadius: 9.5, style: .continuous)
                            .strokeBorder(TitaniumTheme.borderGradient(scheme), lineWidth: 0.6)
                    )
                    .shadow(color: Color.black.opacity(scheme == .dark ? 0.35 : 0.12), radius: 5, x: 0, y: 2)
            }

            VStack(alignment: .leading, spacing: 1.5) {
                Text("PRemote")
                    .font(.system(size: 18.5, weight: .semibold, design: .default))
                    .tracking(-0.3)
                Text("Codex 专属远控主机")
                    .font(.system(size: 11.5, weight: .regular))
                    .foregroundStyle(.secondary)
            }

            Spacer()

            statusPill

            if host.paired {
                Button { settings = true } label: {
                    Image(systemName: "gearshape")
                        .font(.system(size: 13.5, weight: .medium))
                        .foregroundStyle(.primary)
                        .frame(width: 30, height: 30)
                        .background(
                            Circle()
                                .fill(scheme == .dark ? Color.white.opacity(0.08) : Color.white.opacity(0.74))
                        )
                        .overlay(
                            Circle().strokeBorder(TitaniumTheme.borderGradient(scheme), lineWidth: 0.7)
                        )
                }
                .buttonStyle(.plain)
                .help("设置")
                .accessibilityLabel("设置")
            }
        }
    }

    private var statusBadgeInfo: (label: String, color: Color, active: Bool) {
        if host.online {
            return ("已连接", TitaniumTheme.emerald(scheme), true)
        }
        if host.paused {
            return ("已暂停", TitaniumTheme.amber(scheme), false)
        }
        if !host.hasIdentity {
            return ("待配置", Color.secondary, false)
        }
        if host.transportReady {
            return (host.paired ? "待命中" : "待配对", TitaniumTheme.accent(scheme), true)
        }
        return ("连接中", TitaniumTheme.amber(scheme), true)
    }

    private var statusPill: some View {
        let info = statusBadgeInfo
        return HStack(spacing: 6) {
            ZStack {
                if info.active {
                    Circle()
                        .fill(info.color.opacity(0.32))
                        .frame(width: 12, height: 12)
                        .scaleEffect(pulse ? 1.35 : 0.85)
                        .opacity(pulse ? 0.15 : 0.75)
                }
                Circle()
                    .fill(info.color)
                    .frame(width: 6.5, height: 6.5)
            }
            Text(info.label)
                .font(.system(size: 11.5, weight: .medium))
                .foregroundStyle(.primary.opacity(0.88))
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 5)
        .background(
            Capsule(style: .continuous)
                .fill(scheme == .dark ? Color.white.opacity(0.07) : Color.white.opacity(0.72))
        )
        .overlay(
            Capsule(style: .continuous)
                .strokeBorder(TitaniumTheme.borderGradient(scheme), lineWidth: 0.6)
        )
    }

    // MARK: - Setup Wizard (Unpaired)

    private var currentStep: Int {
        if !host.hasIdentity { return 1 }
        if !host.screen || !host.accessibility { return 2 }
        return 3
    }

    private var setupFlow: some View {
        VStack(alignment: .leading, spacing: 14) {
            stepProgressBar

            if !host.hasIdentity {
                TitaniumCard(padding: 22) {
                    VStack(alignment: .leading, spacing: 14) {
                        HStack(spacing: 12) {
                            iconBadge(systemName: "network.badge.shield.half.filled", tint: TitaniumTheme.accent(scheme))
                            VStack(alignment: .leading, spacing: 3) {
                                Text("正在准备 PRemote")
                                    .font(.system(size: 16, weight: .semibold))
                                Text(host.status)
                                    .font(.system(size: 12.5))
                                    .foregroundStyle(.secondary)
                                    .fixedSize(horizontal: false, vertical: true)
                            }
                        }

                        if host.needsKeychainAccess {
                            Button("授权读取钥匙串") { host.load(allowKeychainPrompt: true) }
                                .buttonStyle(TitaniumGlassButtonStyle())
                        }
                    }
                }
            } else {
                pairingCard
                if !host.screen || !host.accessibility {
                    permissionsCard
                } else {
                    compactPermissionsReadyBadge
                }
            }
        }
    }

    private var stepProgressBar: some View {
        HStack(spacing: 8) {
            stepChip(index: 1, title: "连接配置")
            Rectangle()
                .fill(TitaniumTheme.hairline(scheme))
                .frame(height: 1)
                .frame(maxWidth: 20)
            stepChip(index: 2, title: "系统权限")
            Rectangle()
                .fill(TitaniumTheme.hairline(scheme))
                .frame(height: 1)
                .frame(maxWidth: 20)
            stepChip(index: 3, title: "扫码配对")
            Spacer(minLength: 0)
        }
        .padding(.horizontal, 2)
    }

    private func stepChip(index: Int, title: String) -> some View {
        let done = index < currentStep
        let active = index == currentStep
        return HStack(spacing: 5) {
            ZStack {
                Circle()
                    .fill(done ? TitaniumTheme.emerald(scheme)
                               : (active ? TitaniumTheme.accent(scheme) : Color.primary.opacity(0.10)))
                    .frame(width: 18, height: 18)
                if done {
                    Image(systemName: "checkmark")
                        .font(.system(size: 9.5, weight: .bold))
                        .foregroundStyle(.white)
                } else {
                    Text("\(index)")
                        .font(.system(size: 10.5, weight: .semibold, design: .rounded))
                        .foregroundStyle(active ? .white : .secondary)
                }
            }
            Text(title)
                .font(.system(size: 12, weight: active ? .semibold : .regular))
                .foregroundStyle(active || done ? .primary : .secondary)
        }
    }

    private var compactPermissionsReadyBadge: some View {
        HStack(spacing: 8) {
            Image(systemName: "checkmark.seal.fill")
                .font(.system(size: 13))
                .foregroundStyle(TitaniumTheme.emerald(scheme))
            Text("屏幕录制与辅助功能已就绪")
                .font(.system(size: 12.5, weight: .medium))
                .foregroundStyle(.primary.opacity(0.85))
            Spacer()
        }
        .padding(.horizontal, 14)
        .padding(.vertical, 10)
        .background(
            RoundedRectangle(cornerRadius: 12, style: .continuous)
                .fill(TitaniumTheme.emerald(scheme).opacity(scheme == .dark ? 0.12 : 0.09))
        )
        .overlay(
            RoundedRectangle(cornerRadius: 12, style: .continuous)
                .strokeBorder(TitaniumTheme.emerald(scheme).opacity(0.24), lineWidth: 0.6)
        )
    }

    private var permissionsCard: some View {
        TitaniumCard(padding: 18) {
            VStack(alignment: .leading, spacing: 12) {
                VStack(alignment: .leading, spacing: 2) {
                    Text("系统权限")
                        .font(.system(size: 15, weight: .semibold))
                    Text("仅用于采集与操控本机 Codex 专用窗口。")
                        .font(.system(size: 12))
                        .foregroundStyle(.secondary)
                }

                VStack(spacing: 0) {
                    permissionRow(
                        name: "屏幕录制",
                        subtitle: "实时采集并压缩 Codex 窗口画面",
                        symbol: "rectangle.dashed.badge.record",
                        enabled: host.screen,
                        action: host.requestScreen
                    )
                    Divider()
                        .overlay(TitaniumTheme.hairline(scheme))
                        .padding(.vertical, 10)
                    permissionRow(
                        name: "辅助功能",
                        subtitle: "响应来自手机的点按、滚动与输入",
                        symbol: "hand.point.up.left.fill",
                        enabled: host.accessibility,
                        action: host.requestAccessibility
                    )
                }

                if !host.screen {
                    HStack(spacing: 6) {
                        Image(systemName: "info.circle")
                            .font(.system(size: 11.5))
                            .foregroundStyle(.secondary)
                        Text("开启屏幕录制后如状态未刷新，请退出并重新打开 PRemote。")
                            .font(.system(size: 11.5))
                            .foregroundStyle(.secondary)
                    }
                    .padding(.top, 2)
                }
            }
        }
    }

    private func permissionRow(name: String, subtitle: String, symbol: String, enabled: Bool, action: @escaping () -> Void) -> some View {
        HStack(spacing: 11) {
            iconBadge(
                systemName: symbol,
                tint: enabled ? TitaniumTheme.emerald(scheme) : TitaniumTheme.accent(scheme),
                size: 32
            )
            VStack(alignment: .leading, spacing: 1.5) {
                Text(name)
                    .font(.system(size: 13.5, weight: .medium))
                Text(subtitle)
                    .font(.system(size: 11.5))
                    .foregroundStyle(.secondary)
            }
            Spacer(minLength: 8)
            if enabled {
                HStack(spacing: 4) {
                    Image(systemName: "checkmark.circle.fill")
                        .font(.system(size: 12))
                    Text("已开启")
                        .font(.system(size: 12, weight: .medium))
                }
                .foregroundStyle(TitaniumTheme.emerald(scheme))
            } else {
                Button("前往开启", action: action)
                    .buttonStyle(TitaniumGlassButtonStyle())
                    .accessibilityLabel("授权" + name)
            }
        }
    }

    private var pairingCard: some View {
        TitaniumCard(padding: 20) {
            VStack(alignment: .leading, spacing: 14) {
                if let code = host.pendingApproval {
                    VStack(alignment: .leading, spacing: 4) {
                        Text("核对 6 位配对码")
                            .font(.system(size: 15.5, weight: .semibold))
                        Text("请确认手机上显示相同的 6 位数字，确认后将建立永久专属绑定。")
                            .font(.system(size: 12))
                            .foregroundStyle(.secondary)
                    }

                    HStack(spacing: 8) {
                        ForEach(Array(code.enumerated()), id: \.offset) { _, ch in
                            Text(String(ch))
                                .font(.system(size: 24, weight: .semibold, design: .monospaced))
                                .frame(maxWidth: .infinity)
                                .frame(height: 50)
                                .background(
                                    RoundedRectangle(cornerRadius: 12, style: .continuous)
                                        .fill(scheme == .dark ? Color.white.opacity(0.08) : Color.white.opacity(0.92))
                                )
                                .overlay(
                                    RoundedRectangle(cornerRadius: 12, style: .continuous)
                                        .strokeBorder(TitaniumTheme.accent(scheme).opacity(0.35), lineWidth: 0.9)
                                )
                        }
                    }
                    .textSelection(.enabled)
                    .padding(.vertical, 4)

                    HStack(spacing: 10) {
                        Button("拒绝", action: host.decline)
                            .buttonStyle(TitaniumGlassButtonStyle())
                        Button("确认配对", action: host.approve)
                            .buttonStyle(TitaniumPrimaryButtonStyle())
                    }
                } else if !host.invitation.isEmpty {
                    VStack(spacing: 14) {
                        HStack {
                            VStack(alignment: .leading, spacing: 2) {
                                Text(host.paired ? "扫码更新连接地址" : "扫描二维码配对")
                                    .font(.system(size: 15, weight: .semibold))
                                Text(host.paired ? "安卓设置 → 更新连接二维码 · 5 分钟内有效" : "打开手机端 PRemote 扫描 · 5 分钟内有效")
                                    .font(.system(size: 12))
                                    .foregroundStyle(.secondary)
                            }
                            Spacer()
                        }

                        if let image = qr(host.invitation) {
                            Image(decorative: image, scale: 1)
                                .interpolation(.none)
                                .resizable()
                                .frame(width: 236, height: 236)
                                .padding(14)
                                .background(
                                    RoundedRectangle(cornerRadius: 20, style: .continuous)
                                        .fill(Color.white)
                                )
                                .overlay(
                                    RoundedRectangle(cornerRadius: 20, style: .continuous)
                                        .strokeBorder(Color.black.opacity(0.06), lineWidth: 0.7)
                                )
                                .shadow(color: Color.black.opacity(scheme == .dark ? 0.35 : 0.08), radius: 14, x: 0, y: 5)
                                .accessibilityLabel("有效期五分钟的配对二维码")
                        }

                        HStack(spacing: 10) {
                            if !host.invitationContainsEnrollment {
                                Button {
                                    host.copyInvite()
                                    copied = true
                                    DispatchQueue.main.asyncAfter(deadline: .now() + 2) { copied = false }
                                } label: {
                                    Label(copied ? "已复制邀请码" : "复制邀请码", systemImage: copied ? "checkmark" : "doc.on.doc")
                                }
                                .buttonStyle(TitaniumGlassButtonStyle())
                            }
                            Button {
                                host.clearInvite()
                            } label: {
                                Label("关闭二维码", systemImage: "xmark")
                            }
                            .buttonStyle(TitaniumGlassButtonStyle())
                        }
                    }
                    .frame(maxWidth: .infinity)
                } else {
                    HStack(spacing: 12) {
                        iconBadge(systemName: "qrcode", tint: TitaniumTheme.accent(scheme))
                        VStack(alignment: .leading, spacing: 3) {
                            Text(host.paired ? "更新手机连接地址" : "配对你的手机")
                                .font(.system(size: 15.5, weight: .semibold))
                            Text(host.paired ? "打开安卓 PRemote 的「更新连接二维码」扫码。" : "生成一次性加密配对二维码，每台 Mac 仅绑定一部手机。")
                                .font(.system(size: 12))
                                .foregroundStyle(.secondary)
                                .fixedSize(horizontal: false, vertical: true)
                        }
                    }
                    if host.canMakeInvitation {
                        VStack(alignment: .leading, spacing: 8) {
                            SecureField("鸿蒙首次入网密钥", text: $phoneAuthKey)
                                .textFieldStyle(.roundedBorder)
                            Link("首次入网时生成一次性密钥", destination: URL(string: "https://login.tailscale.com/admin/settings/keys")!)
                                .font(.system(size: 12))
                            Text("鸿蒙已经加入内置私网时，可以留空。")
                                .font(.system(size: 12))
                                .foregroundStyle(.secondary)
                        }
                    }
                    Button(host.paired ? "生成连接二维码" : "生成配对二维码") {
                        host.makeInvitation(phoneAuthKey: phoneAuthKey)
                        if !host.invitation.isEmpty { phoneAuthKey = "" }
                    }
                    .buttonStyle(TitaniumPrimaryButtonStyle())
                    .disabled(!host.canMakeInvitation)
                }
            }
        }
    }

    // MARK: - Daily Minimal Hub (Paired)

    private var dailyHub: some View {
        VStack(alignment: .leading, spacing: 14) {
            TitaniumCard(padding: 22) {
                VStack(spacing: 18) {
                    deviceBridgeGraphic

                    VStack(spacing: 4) {
                        Text(heroTitle)
                            .font(.system(size: 17, weight: .semibold))
                            .tracking(-0.2)
                        Text(heroSubtitle)
                            .font(.system(size: 12.5))
                            .foregroundStyle(.secondary)
                            .multilineTextAlignment(.center)
                    }

                    HStack(spacing: 10) {
                        if host.paused {
                            Button { host.setPaused(false) } label: {
                                Label("恢复连接", systemImage: "play.fill")
                                    .frame(minWidth: 112)
                            }
                            .buttonStyle(TitaniumPrimaryButtonStyle())
                        } else {
                            Button { host.setPaused(true) } label: {
                                Label("暂停远控", systemImage: "pause.fill")
                                    .frame(minWidth: 112)
                            }
                            .buttonStyle(TitaniumGlassButtonStyle())
                        }
                    }
                }
                .frame(maxWidth: .infinity)
            }

            if !host.screen || !host.accessibility {
                permissionsCard
            }
        }
    }

    private var heroTitle: String {
        if host.online { return "手机已通过 Tailscale 私网连接" }
        if host.paused { return "远控已暂停" }
        if host.transportReady { return "在线待命" }
        return "正在连接 Tailscale 私网"
    }

    private var heroSubtitle: String {
        if host.online { return "正在安全共享本机 Codex 专用窗口" }
        if host.paused { return "手机当前无法访问此 Mac" }
        return host.status
    }

    private var deviceBridgeGraphic: some View {
        let tint: Color = host.online
            ? TitaniumTheme.emerald(scheme)
            : (host.paused ? Color.secondary : TitaniumTheme.accent(scheme))

        return HStack(spacing: 16) {
            deviceNode(symbol: "laptopcomputer", active: !host.paused, tint: tint)

            HStack(spacing: 5) {
                bridgeDot(active: host.online || host.transportReady, tint: tint)
                ZStack {
                    Circle()
                        .fill(tint.opacity(host.paused ? 0.10 : 0.16))
                        .frame(width: 28, height: 28)
                    Image(systemName: host.paused ? "pause" : "lock.fill")
                        .font(.system(size: 11, weight: .semibold))
                        .foregroundStyle(tint)
                }
                bridgeDot(active: host.online, tint: tint)
            }

            deviceNode(symbol: "iphone", active: host.online, tint: tint)
        }
        .padding(.top, 2)
    }

    private func deviceNode(symbol: String, active: Bool, tint: Color) -> some View {
        ZStack {
            RoundedRectangle(cornerRadius: 15, style: .continuous)
                .fill(scheme == .dark ? Color.white.opacity(0.07) : Color.white.opacity(0.92))
                .frame(width: 56, height: 56)
                .overlay(
                    RoundedRectangle(cornerRadius: 15, style: .continuous)
                        .strokeBorder(active ? tint.opacity(0.40) : TitaniumTheme.hairline(scheme), lineWidth: 1)
                )
                .shadow(color: active ? tint.opacity(0.14) : Color.black.opacity(0.04), radius: 10, x: 0, y: 3)

            Image(systemName: symbol)
                .font(.system(size: 22, weight: .regular))
                .foregroundStyle(active ? .primary : .secondary)
        }
    }

    private func bridgeDot(active: Bool, tint: Color) -> some View {
        HStack(spacing: 4) {
            ForEach(0..<3, id: \.self) { _ in
                Circle()
                    .fill(active ? tint.opacity(0.55) : Color.secondary.opacity(0.25))
                    .frame(width: 3.5, height: 3.5)
            }
        }
    }

    // MARK: - Footer

    private var footerBar: some View {
        HStack(spacing: 6) {
            Image(systemName: "lock.shield")
                .font(.system(size: 11))
                .foregroundStyle(.tertiary)
            Text(host.status)
                .font(.system(size: 11.5))
                .foregroundStyle(.secondary)
                .lineLimit(2)
            Spacer()
        }
        .padding(.horizontal, 4)
    }

    // MARK: - Settings Sheet (macOS System Settings Inset-Grouped Glass)

    private var settingsSheet: some View {
        ZStack {
            VisualEffectBackdrop(material: .popover, blendingMode: .withinWindow)
                .ignoresSafeArea()
            TitaniumTheme.canvasSheen(scheme)
                .ignoresSafeArea()

            VStack(spacing: 0) {
                HStack {
                    Text("设置")
                        .font(.system(size: 17, weight: .semibold))
                    Spacer()
                    Button("完成") { settings = false }
                        .buttonStyle(TitaniumPrimaryButtonStyle())
                        .keyboardShortcut(.defaultAction)
                }
                .padding(.horizontal, 22)
                .padding(.top, 20)
                .padding(.bottom, 14)

                ScrollView(.vertical, showsIndicators: false) {
                    VStack(alignment: .leading, spacing: 14) {
                        permissionsCard
                        unlockSettingsCard

                        TitaniumCard(padding: 16, radius: 16) {
                            VStack(alignment: .leading, spacing: 0) {
                                Text("后台运行")
                                    .font(.system(size: 13, weight: .semibold))
                                    .foregroundStyle(.secondary)
                                    .padding(.bottom, 10)

                                settingToggle(
                                    title: "登录时自动启动",
                                    subtitle: "登录 Mac 后自动在后台保持待命",
                                    isOn: Binding(get: { host.startsAtLogin }, set: host.setLogin)
                                )
                                Divider().overlay(TitaniumTheme.hairline(scheme)).padding(.vertical, 10)
                                settingToggle(
                                    title: "异常退出自动恢复",
                                    subtitle: "进程意外中断时由守护助手自动拉起",
                                    isOn: Binding(get: { host.watchdog }, set: host.setWatchdog)
                                )
                                Divider().overlay(TitaniumTheme.hairline(scheme)).padding(.vertical, 10)
                                settingToggle(
                                    title: "接电时防止系统睡眠",
                                    subtitle: "保持网络连接在线，不影响熄屏与锁屏",
                                    isOn: Binding(get: { host.preventIdleSleep }, set: host.setPreventIdleSleep)
                                )
                            }
                        }

                        TitaniumCard(padding: 16, radius: 16) {
                            VStack(alignment: .leading, spacing: 0) {
                                Text("设备与连接")
                                    .font(.system(size: 13, weight: .semibold))
                                    .foregroundStyle(.secondary)
                                    .padding(.bottom, 10)

                                settingActionRow(
                                    title: "显示 Tailscale 连接二维码",
                                    symbol: "qrcode",
                                    tint: TitaniumTheme.accent(scheme),
                                    destructive: false
                                ) { showPairing = true; settings = false }
                                .disabled(!host.canMakeInvitation)

                                Divider().overlay(TitaniumTheme.hairline(scheme)).padding(.vertical, 10)

                                settingActionRow(
                                    title: "解除手机配对…",
                                    symbol: "link.badge.minus",
                                    tint: TitaniumTheme.coral(scheme),
                                    destructive: true
                                ) { forget = true }
                            }
                        }
                    }
                    .padding(.horizontal, 22)
                    .padding(.bottom, 22)
                }
            }
        }
        .frame(width: 460, height: 540)
        .confirmationDialog("解除这部手机的配对？", isPresented: $forget, titleVisibility: .visible) {
            Button("确认解除", role: .destructive) { host.forget(); settings = false }
            Button("取消", role: .cancel) {}
        } message: {
            Text("解除后将清除本机配对记录，下次使用需重新扫码绑定。")
        }
    }

    private var unlockSettingsCard: some View {
        TitaniumCard(padding: 16, radius: 16) {
            VStack(alignment: .leading, spacing: 10) {
                Text("Mac 自动解锁")
                    .font(.system(size: 13, weight: .semibold))
                    .foregroundStyle(.secondary)
                if host.screenSharingConfigured {
                    Label("已保存本机屏幕共享凭据", systemImage: "checkmark.circle.fill")
                        .foregroundStyle(TitaniumTheme.emerald(scheme))
                    Button("关闭自动解锁", role: .destructive) {
                        Task {
                            do {
                                try await host.configureLockScreen(nil)
                                unlockSetupMessage = "已移除 PRemote 的本机屏幕共享凭据"
                            } catch { unlockSetupMessage = error.localizedDescription }
                        }
                    }
                } else {
                    Text("先在终端开启本机连接限制，再到系统设置开启屏幕共享，并单独设置一个 8 位 VNC 密码。")
                        .font(.caption)
                    Text("sudo /usr/bin/defaults write /Library/Preferences/com.apple.RemoteManagement VNCOnlyLocalConnections -bool true")
                        .font(.system(.caption, design: .monospaced))
                        .textSelection(.enabled)
                    Button("打开「共享」设置", action: host.openSharingSettings)
                    SecureField("屏幕共享的 8 位 VNC 密码", text: $sharingPassword)
                    Button(checkingUnlockSetup ? "正在核验…" : "核验并保存") {
                        checkingUnlockSetup = true
                        Task {
                            defer { checkingUnlockSetup = false }
                            do {
                                try await host.configureLockScreen(sharingPassword)
                                sharingPassword = ""
                                unlockSetupMessage = "核验通过。下一步在手机 PRemote 设置中保存 Mac 锁屏密码。"
                            } catch { unlockSetupMessage = error.localizedDescription }
                        }
                    }
                    .disabled(sharingPassword.isEmpty || checkingUnlockSetup)
                }
                if !unlockSetupMessage.isEmpty {
                    Text(unlockSetupMessage).font(.caption).foregroundStyle(.secondary)
                }
            }
        }
    }

    private func settingToggle(title: String, subtitle: String, isOn: Binding<Bool>) -> some View {
        HStack(alignment: .center, spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                Text(title)
                    .font(.system(size: 13.5, weight: .medium))
                Text(subtitle)
                    .font(.system(size: 11.5))
                    .foregroundStyle(.secondary)
            }
            Spacer(minLength: 8)
            Toggle("", isOn: isOn)
                .labelsHidden()
                .toggleStyle(.switch)
                .controlSize(.small)
                .tint(TitaniumTheme.accent(scheme))
                .accessibilityLabel(title)
        }
    }

    private func settingActionRow(title: String, symbol: String, tint: Color, destructive: Bool, action: @escaping () -> Void) -> some View {
        Button(action: action) {
            HStack(spacing: 11) {
                iconBadge(systemName: symbol, tint: tint, size: 28)
                Text(title)
                    .font(.system(size: 13.5, weight: .medium))
                    .foregroundStyle(destructive ? TitaniumTheme.coral(scheme) : .primary)
                Spacer()
                Image(systemName: "chevron.right")
                    .font(.system(size: 11.5, weight: .semibold))
                    .foregroundStyle(.tertiary)
            }
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
    }

    // MARK: - Helpers

    private func iconBadge(systemName: String, tint: Color, size: CGFloat = 36) -> some View {
        ZStack {
            RoundedRectangle(cornerRadius: size * 0.28, style: .continuous)
                .fill(tint.opacity(scheme == .dark ? 0.20 : 0.12))
                .frame(width: size, height: size)
            Image(systemName: systemName)
                .font(.system(size: size * 0.44, weight: .medium))
                .foregroundStyle(tint)
        }
    }

    private func qr(_ text: String) -> CGImage? {
        let filter = CIFilter.qrCodeGenerator()
        filter.correctionLevel = "M"
        filter.message = Data(text.utf8)
        guard let image = filter.outputImage else { return nil }
        let white = CIImage(color: .white).cropped(to: image.extent.insetBy(dx: -3, dy: -3))
        let framed = image.composited(over: white).transformed(by: CGAffineTransform(scaleX: 7, y: 7))
        return CIContext().createCGImage(framed, from: framed.extent)
    }
}
