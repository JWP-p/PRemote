import CryptoKit
import Foundation
import Security

enum RemoteError: LocalizedError {
    case invalid, authentication, unsupported, keychain, unavailable(String)
    var errorDescription: String? {
        switch self {
        case .invalid: return "连接配置格式无效"
        case .authentication: return "设备身份验证未通过"
        case .unsupported: return "当前设备不支持此操作"
        case .keychain: return "请授权 PRemote 访问钥匙串以读取本机凭据"
        case .unavailable(let message): return message
        }
    }
}

extension Data {
    static func random(_ count: Int) throws -> Data {
        var bytes = [UInt8](repeating: 0, count: count)
        guard SecRandomCopyBytes(kSecRandomDefault, count, &bytes) == errSecSuccess else {
            throw RemoteError.unavailable("系统未能生成安全密钥")
        }
        return Data(bytes)
    }

    var b64: String { base64EncodedString() }

    static func decoded(_ value: String, count: Int? = nil) throws -> Data {
        guard let bytes = Data(base64Encoded: value), bytes.b64 == value,
              count.map({ $0 == bytes.count }) != false else { throw RemoteError.invalid }
        return bytes
    }
}

struct Hello: Codable {
    enum VerificationFailure: String, Error {
        case unexpectedGreeting, phoneIdentityChanged, signatureInvalid, invitationMissing, invitationProofInvalid
    }

    var op = "hello"
    let id: String
    let ephemeral: String
    let nonce: String
    let signature: String
    let proof: String?

    func canonical(role: String, group: String, challenge: String) -> Data {
        Data(["PRemote/1", role, group, id, ephemeral, nonce, challenge].joined(separator: "/").utf8)
    }

    static func mac(identity: P256.Signing.PrivateKey, ephemeral: P256.KeyAgreement.PrivateKey,
                    group: String) throws -> Hello {
        let unsigned = try Hello(id: identity.publicKey.x963Representation.b64,
                                 ephemeral: ephemeral.publicKey.x963Representation.b64,
                                 nonce: Data.random(32).b64, signature: "", proof: nil)
        return try Hello(id: unsigned.id, ephemeral: unsigned.ephemeral, nonce: unsigned.nonce,
                         signature: identity.signature(for: unsigned.canonical(role: "mac", group: group, challenge: ""))
                            .derRepresentation.b64, proof: nil)
    }

    func validatePhone(group: String, challenge: String, known: Data?, invite: Data?) throws
        -> (publicKey: Data, needsApproval: Bool) {
        let publicKey = try Data.decoded(id, count: 65)
        _ = try Data.decoded(nonce, count: 32)
        _ = try Data.decoded(ephemeral, count: 65)
        guard op == "hello" else { throw VerificationFailure.unexpectedGreeting }
        let needsApproval = known.map { $0 != publicKey } ?? true
        let identity = try P256.Signing.PublicKey(x963Representation: publicKey)
        let body = canonical(role: "phone", group: group, challenge: challenge)
        let signed = try P256.Signing.ECDSASignature(derRepresentation: Data.decoded(signature))
        guard identity.isValidSignature(signed, for: body) else { throw VerificationFailure.signatureInvalid }
        if needsApproval {
            guard let proof, let invite else {
                throw known == nil ? VerificationFailure.invitationMissing : VerificationFailure.phoneIdentityChanged
            }
            guard HMAC<SHA256>.isValidAuthenticationCode(try Data.decoded(proof, count: 32),
                                                        authenticating: body, using: SymmetricKey(data: invite))
            else { throw VerificationFailure.invitationProofInvalid }
        }
        return (publicKey, needsApproval)
    }
}

final class Channel {
    private let writeKey: SymmetricKey
    private let readKey: SymmetricKey
    private var sent: UInt64 = 0
    private var received: UInt64 = 0

    init(mac: Hello, phone: Hello, group: String, ephemeral: P256.KeyAgreement.PrivateKey) throws {
        let other = try P256.KeyAgreement.PublicKey(x963Representation: Data.decoded(phone.ephemeral, count: 65))
        let secret = try ephemeral.sharedSecretFromKeyAgreement(with: other)
        let transcript = mac.canonical(role: "mac", group: group, challenge: "") +
            phone.canonical(role: "phone", group: group, challenge: mac.nonce)
        let salt = Data(SHA256.hash(data: transcript))
        writeKey = secret.hkdfDerivedSymmetricKey(using: SHA256.self, salt: salt, sharedInfo: Data("PRemote/1/mac".utf8), outputByteCount: 32)
        readKey = secret.hkdfDerivedSymmetricKey(using: SHA256.self, salt: salt, sharedInfo: Data("PRemote/1/phone".utf8), outputByteCount: 32)
    }

    func seal(_ record: Data) throws -> Data {
        guard sent < UInt64.max else { throw RemoteError.invalid }
        var number = (sent + 1).bigEndian
        let prefix = withUnsafeBytes(of: &number) { Data($0) }
        let nonce = try AES.GCM.Nonce(data: Data(repeating: 0, count: 4) + prefix)
        let box = try AES.GCM.seal(record, using: writeKey, nonce: nonce)
        sent += 1
        return prefix + box.ciphertext + box.tag
    }

    func open(_ record: Data) throws -> Data {
        guard record.count >= 25, record.count <= 1_048_576, received < UInt64.max else { throw RemoteError.invalid }
        let prefix = Data(record.prefix(8))
        let sequence = prefix.reduce(UInt64(0)) { ($0 << 8) | UInt64($1) }
        guard sequence == received + 1 else { throw RemoteError.authentication }
        let nonce = try AES.GCM.Nonce(data: Data(repeating: 0, count: 4) + prefix)
        let box = try AES.GCM.SealedBox(nonce: nonce, ciphertext: record.dropFirst(8).dropLast(16), tag: record.suffix(16))
        let opened = try AES.GCM.open(box, using: readKey)
        received = sequence
        return opened
    }
}

