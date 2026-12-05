import CommonCrypto
import Darwin
import Foundation
import Security

// This client uses only the local Apple Screen Sharing service. It never
// requests a framebuffer and cannot forward arbitrary input.
enum LockScreen {
    private static let daemon = "/System/Library/CoreServices/RemoteManagement/screensharingd.bundle/Contents/MacOS/screensharingd"
    private static let returnKey: UInt32 = 0xff0d

    static var localSharingRestricted: Bool {
        let url = URL(fileURLWithPath: "/Library/Preferences/com.apple.RemoteManagement.plist")
        guard let data = try? Data(contentsOf: url),
              let flags = (try? PropertyListSerialization.propertyList(from: data, options: [], format: nil)) as? [String: Any]
        else { return false }
        return flags["VNCOnlyLocalConnections"] as? Bool == true
    }

    static func validSharingPassword(_ value: String) -> Bool {
        value.utf8.count == 8 && value.utf8.allSatisfy { (33...126).contains($0) }
    }

    static func validAccountPassword(_ value: String) -> Bool {
        !value.isEmpty && value.utf8.count <= 128 && value.utf8.allSatisfy { (32...126).contains($0) }
    }

    static func submit(accountPassword: String, sharingPassword: String,
                       allowed: @escaping @MainActor () -> Bool) async throws {
        guard validAccountPassword(accountPassword), validSharingPassword(sharingPassword),
              localSharingRestricted, await allowed() else { throw RemoteError.authentication }
        let fd = try authenticatedConnection(sharingPassword)
        defer { Darwin.close(fd) }
        try Task.checkCancellation()
        guard await allowed() else { throw RemoteError.authentication }
        try key(fd, returnKey)
        // Let loginwindow expose and focus its password field after waking.
        try await Task.sleep(for: .milliseconds(650))
        for character in accountPassword.utf8 {
            try Task.checkCancellation()
            guard await allowed() else { throw RemoteError.authentication }
            try key(fd, UInt32(character))
        }
        try Task.checkCancellation()
        guard await allowed() else { throw RemoteError.authentication }
        try key(fd, returnKey)
        // Avoid dropping input queued to the system service in the same tick.
        try await Task.sleep(for: .milliseconds(900))
    }

    static func verifySharing(_ password: String) async throws {
        guard validSharingPassword(password), localSharingRestricted else { throw RemoteError.authentication }
        let fd = try authenticatedConnection(password)
        Darwin.close(fd)
    }

    private static func authenticatedConnection(_ sharingPassword: String) throws -> Int32 {
        let fd = Darwin.socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { throw RemoteError.unavailable("无法连接本机屏幕共享") }
        var verified = false
        defer { if !verified { Darwin.close(fd) } }

        var timeout = timeval(tv_sec: 2, tv_usec: 0)
        var noPipe: Int32 = 1
        guard setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, socklen_t(MemoryLayout<timeval>.size)) == 0,
              setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, socklen_t(MemoryLayout<timeval>.size)) == 0,
              setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &noPipe, socklen_t(MemoryLayout<Int32>.size)) == 0
        else { throw RemoteError.unavailable("无法配置本机屏幕共享连接") }
        var address = sockaddr_in()
        address.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        address.sin_family = sa_family_t(AF_INET)
        address.sin_port = UInt16(5900).bigEndian
        address.sin_addr.s_addr = inet_addr("127.0.0.1")
        let connected = withUnsafePointer(to: &address) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        guard connected == 0 else { throw RemoteError.unavailable("Mac 未开启本机屏幕共享") }

        let greeting = try read(fd, count: 12)
        guard greeting == Data("RFB 003.889\n".utf8) || greeting == Data("RFB 003.008\n".utf8),
              isApplePeer(fd)
        else { throw RemoteError.unavailable("无法确认本机 Apple 屏幕共享服务") }
        try write(fd, Data("RFB 003.008\n".utf8))
        let count = Int(try read(fd, count: 1)[0])
        guard count > 0, try read(fd, count: count).contains(2) else {
            throw RemoteError.unavailable("Mac 屏幕共享尚未配置独立的 VNC 密码")
        }
        try write(fd, Data([2]))
        var response = try challengeResponse(try read(fd, count: 16), password: sharingPassword)
        defer { response.resetBytes(in: 0..<response.count) }
        try write(fd, response)
        guard try read(fd, count: 4) == Data(repeating: 0, count: 4) else {
            throw RemoteError.unavailable("本机屏幕共享拒绝连接，请检查 VNC 密码")
        }
        try write(fd, Data([1]))
        let info = try read(fd, count: 24)
        let nameSize = info.suffix(4).reduce(0) { ($0 << 8) | Int($1) }
        guard nameSize <= 4096 else { throw RemoteError.invalid }
        if nameSize > 0 { _ = try read(fd, count: nameSize) }

        verified = true
        return fd
    }

    private static func isApplePeer(_ fd: Int32) -> Bool {
        var local = sockaddr_in()
        var length = socklen_t(MemoryLayout<sockaddr_in>.size)
        let success = withUnsafeMutablePointer(to: &local) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { getsockname(fd, $0, &length) }
        }
        guard success == 0 else { return false }
        let endpoint = "127.0.0.1.\(UInt16(bigEndian: local.sin_port))"
        let process = Process()
        let pipe = Pipe()
        process.executableURL = URL(fileURLWithPath: "/usr/sbin/netstat")
        process.arguments = ["-anv", "-p", "tcp"]
        process.standardOutput = pipe
        process.standardError = FileHandle.nullDevice
        do { try process.run() } catch { return false }
        let rows = String(decoding: pipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
        process.waitUntilExit()
        guard process.terminationStatus == 0 else { return false }
        for row in rows.split(separator: "\n") {
            let columns = row.split(whereSeparator: { $0.isWhitespace })
            guard columns.count > 10, columns[0] == "tcp4", columns[3] == "127.0.0.1.5900",
                  columns[4] == endpoint, columns[5] == "ESTABLISHED",
                  let field = columns[10].split(separator: ":").last, let pid = pid_t(field), pid > 1
            else { continue }
            var running: SecCode?
            guard SecCodeCopyGuestWithAttributes(nil, [kSecGuestAttributePid as String: pid] as CFDictionary,
                                                 [], &running) == errSecSuccess, let running
            else { return false }
            var requirement: SecRequirement?
            guard SecRequirementCreateWithString("anchor apple" as CFString, [], &requirement) == errSecSuccess,
                  SecCodeCheckValidity(running, [], requirement) == errSecSuccess
            else { return false }
            var code: SecStaticCode?
            var path: CFURL?
            guard SecCodeCopyStaticCode(running, [], &code) == errSecSuccess, let code,
                  SecCodeCopyPath(code, [], &path) == errSecSuccess, let url = path as URL?
            else { return false }
            return url.path == daemon || url.path == URL(fileURLWithPath: daemon)
                .deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent().path
        }
        return false
    }

    static func challengeResponse(_ challenge: Data, password: String) throws -> Data {
        guard challenge.count == 16, validSharingPassword(password) else { throw RemoteError.invalid }
        var key = password.utf8.map { byte in
            (0..<8).reduce(UInt8(0)) { ($0 << 1) | ((byte >> $1) & 1) }
        }
        defer { _ = key.withUnsafeMutableBytes { $0.initializeMemory(as: UInt8.self, repeating: 0) } }
        var result = Data(count: 16)
        var written = 0
        let setup = result.withUnsafeMutableBytes { output in
            key.withUnsafeBytes { keyBytes in
                challenge.withUnsafeBytes { input in
                    CCCrypt(CCOperation(kCCEncrypt), CCAlgorithm(kCCAlgorithmDES), CCOptions(kCCOptionECBMode),
                            keyBytes.baseAddress, keyBytes.count, nil, input.baseAddress, input.count,
                            output.baseAddress, output.count, &written)
                }
            }
        }
        guard setup == kCCSuccess, written == 16 else { throw RemoteError.invalid }
        return result
    }

    private static func key(_ fd: Int32, _ key: UInt32) throws {
        let bytes = withUnsafeBytes(of: key.bigEndian) { Data($0) }
        var press = Data([4, 1, 0, 0])
        press.append(bytes)
        var release = press
        release[1] = 0
        press.append(release)
        try write(fd, press)
    }

    private static func read(_ fd: Int32, count: Int) throws -> Data {
        var data = Data(count: count)
        try data.withUnsafeMutableBytes { bytes in
            var offset = 0
            while offset < count {
                try Task.checkCancellation()
                let n = recv(fd, bytes.baseAddress!.advanced(by: offset), count - offset, 0)
                if n < 0 && errno == EINTR { continue }
                guard n > 0 else { throw RemoteError.unavailable("本机屏幕共享连接中断") }
                offset += n
            }
        }
        return data
    }

    private static func write(_ fd: Int32, _ data: Data) throws {
        try data.withUnsafeBytes { bytes in
            var offset = 0
            while offset < bytes.count {
                try Task.checkCancellation()
                let n = send(fd, bytes.baseAddress!.advanced(by: offset), bytes.count - offset, 0)
                if n < 0 && errno == EINTR { continue }
                guard n > 0 else { throw RemoteError.unavailable("无法向本机屏幕共享提交输入") }
                offset += n
            }
        }
    }
}
