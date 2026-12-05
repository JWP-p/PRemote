import CryptoKit
import Foundation

struct PairingInvitation {
    let text: String
    let secret: Data
    let expiresAt: Date
    let containsEnrollmentKey: Bool

    init(address: String, credentials: VaultRecord, identity: P256.Signing.PrivateKey,
         enrollmentKey: String, now: Date = Date()) throws {
        let key = enrollmentKey.trimmingCharacters(in: .whitespacesAndNewlines)
        if !key.isEmpty && key.range(of: #"^tskey-auth-[A-Za-z0-9_-]{12,220}$"#, options: .regularExpression) == nil {
            throw RemoteError.unavailable("请输入 Tailscale 的一次性入网密钥")
        }
        let endpoint = try EmbeddedTailnet.hostAddress(seed: credentials.transportSeed)
        secret = try Data.random(32)
        expiresAt = now.addingTimeInterval(300)
        containsEnrollmentKey = !key.isEmpty
        let payload = try JSONEncoder().encode(InvitationPayload(
            url: endpoint + "@" + address, group: credentials.tailnet.group, phoneToken: credentials.tailnet.phoneToken,
            macIdentity: identity.publicKey.x963Representation.b64, secret: secret.b64,
            expires: Int64(expiresAt.timeIntervalSince1970), enrollmentKey: key.isEmpty ? nil : key
        ))
        let signature = try identity.signature(for: Data("PRemote2:".utf8) + payload).derRepresentation
        text = "PRemote2:" + payload.b64 + "." + signature.b64
    }

    var validSecret: Data? { expiresAt > Date() ? secret : nil }

    private struct InvitationPayload: Encodable {
        let url: String
        let group: String
        let phoneToken: String
        let macIdentity: String
        let secret: String
        let expires: Int64
        let enrollmentKey: String?
    }
}

struct PairingApproval {
    let phone: Data
    let code: String

    init(phone: Data, macHello: Hello, phoneHello: Hello, group: String) {
        self.phone = phone
        let transcript = macHello.canonical(role: "mac", group: group, challenge: "") +
            phoneHello.canonical(role: "phone", group: group, challenge: macHello.nonce)
        let number = SHA256.hash(data: transcript).prefix(4).reduce(UInt32(0)) { ($0 << 8) | UInt32($1) } % 1_000_000
        code = String(format: "%06u", number)
    }
}
