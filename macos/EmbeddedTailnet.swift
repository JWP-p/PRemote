import CryptoKit
import Foundation

@_silgen_name("premote_tailnet_start")
private func tailnetStart(_ config: UnsafePointer<CChar>) -> UInt64
@_silgen_name("premote_tailnet_port")
private func tailnetPort(_ handle: UInt64) -> Int32
@_silgen_name("premote_tailnet_status")
private func tailnetStatus(_ handle: UInt64, _ buffer: UnsafeMutablePointer<CChar>, _ capacity: Int32) -> Int32
@_silgen_name("premote_tailnet_stop")
private func tailnetStop(_ handle: UInt64)
@_silgen_name("premote_tailnet_adb_host")
private func tailnetAuthorizeAndroid(_ handle: UInt64, _ identity: UnsafePointer<CChar>?) -> Int32

final class EmbeddedTailnet {
    struct Status: Decodable {
        let phase: String
        let address: String?
        let loginURL: URL?
    }

    private struct Configuration: Encodable {
        let directory: String
        let seed: Data
        let localToken: Data
        let phoneToken: Data
        let androidADB = true
    }

    private let handle: UInt64
    private let port: Int32

    private static func stateDirectory() throws -> URL {
        let root = try FileManager.default.url(for: .applicationSupportDirectory, in: .userDomainMask,
                                               appropriateFor: nil, create: true)
        return root.appendingPathComponent("PRemote/Tailnet", isDirectory: true)
    }

    static func resetEnrollment() throws {
        let directory = try stateDirectory()
        do { try FileManager.default.removeItem(at: directory) }
        catch let error as CocoaError where error.code == .fileNoSuchFile { return }
    }

    init(seed: Data, localToken: String, phoneToken: String) throws {
        let config = try Configuration(directory: Self.stateDirectory().path, seed: seed,
                                       localToken: Data.decoded(localToken, count: 32),
                                       phoneToken: Data.decoded(phoneToken, count: 32))
        let encoded = String(decoding: try JSONEncoder().encode(config), as: UTF8.self)
        let id = encoded.withCString { tailnetStart($0) }
        guard id != 0 else { throw RemoteError.unavailable("内置 Tailscale 正在准备，请稍候") }
        let bound = tailnetPort(id)
        guard bound > 0 else {
            tailnetStop(id)
            throw RemoteError.unavailable("内置 Tailscale 未能启动")
        }
        handle = id
        port = bound
    }

    deinit { tailnetStop(handle) }

    func authorizeAndroidDebugging(_ phone: Data?) {
        if let phone {
            _ = phone.base64EncodedString().withCString { tailnetAuthorizeAndroid(handle, $0) }
        } else {
            _ = tailnetAuthorizeAndroid(handle, nil)
        }
    }

    func status() -> Status? {
        var buffer = [CChar](repeating: 0, count: 4096)
        let length = buffer.withUnsafeMutableBufferPointer { values in
            tailnetStatus(handle, values.baseAddress!, Int32(values.count))
        }
        guard length > 0 else { return nil }
        let data = buffer.withUnsafeBytes { Data($0.prefix(Int(length))) }
        return try? JSONDecoder().decode(Status.self, from: data)
    }

    static func hostAddress(seed: Data) throws -> String {
        let key = try Curve25519.Signing.PrivateKey(rawRepresentation: seed).publicKey.rawRepresentation
        return "premote-tailnet:" + key.map { String(format: "%02x", $0) }.joined()
    }

    static let session: URLSession = {
        let configuration = URLSessionConfiguration.ephemeral
        configuration.connectionProxyDictionary = [:]
        return URLSession(configuration: configuration)
    }()

    func request(token: String) -> URLRequest {
        var request = URLRequest(url: URL(string: "ws://127.0.0.1:\(port)/premote")!)
        request.setValue("Bearer " + token, forHTTPHeaderField: "Authorization")
        return request
    }
}
