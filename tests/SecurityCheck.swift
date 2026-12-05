import CryptoKit
import Foundation

@main
struct SecurityCheck {
    static func main() throws {
        let group = UUID().uuidString.lowercased()
        let desktop = P256.Signing.PrivateKey()
        let desktopEphemeral = P256.KeyAgreement.PrivateKey()
        let handset = P256.Signing.PrivateKey()
        let handsetEphemeral = P256.KeyAgreement.PrivateKey()
        let invite = try Data.random(32)
        let hello = try Hello.mac(identity: desktop, ephemeral: desktopEphemeral, group: group)
        let unsigned = try Hello(id: handset.publicKey.x963Representation.b64, ephemeral: handsetEphemeral.publicKey.x963Representation.b64,
                                 nonce: Data.random(32).b64, signature: "", proof: nil)
        let phoneTranscript = unsigned.canonical(role: "phone", group: group, challenge: hello.nonce)
        let response = try Hello(id: unsigned.id, ephemeral: unsigned.ephemeral, nonce: unsigned.nonce,
            signature: handset.signature(for: phoneTranscript).derRepresentation.b64,
            proof: Data(HMAC<SHA256>.authenticationCode(for: phoneTranscript, using: SymmetricKey(data: invite))).b64)
        let verified = try response.validatePhone(group: group, challenge: hello.nonce, known: nil, invite: invite)
        precondition(verified.publicKey == handset.publicKey.x963Representation && verified.needsApproval)
        let returned = try response.validatePhone(group: group, challenge: hello.nonce, known: verified.publicKey, invite: nil)
        precondition(returned.publicKey == verified.publicKey && !returned.needsApproval)
        precondition((try? response.validatePhone(group: group, challenge: hello.nonce, known: nil, invite: nil)) == nil)
        precondition((try? response.validatePhone(group: group, challenge: hello.nonce, known: desktop.publicKey.x963Representation, invite: nil)) == nil)
        let stale = try Data.random(32).b64
        precondition((try? response.validatePhone(group: group, challenge: stale, known: verified.publicKey, invite: nil)) == nil)

        let approval = PairingApproval(phone: verified.publicKey, macHello: hello, phoneHello: response, group: group)
        let transcript = hello.canonical(role: "mac", group: group, challenge: "") + phoneTranscript
        let digits = SHA256.hash(data: transcript).prefix(4).reduce(UInt32(0)) { ($0 << 8) | UInt32($1) }
        precondition(approval.phone == verified.publicKey && approval.code == String(format: "%06u", digits % 1_000_000))
        try checkInvitationAndStoredIdentity(identity: desktop, phone: verified.publicKey)

        let channel = try Channel(mac: hello, phone: response, group: group, ephemeral: desktopEphemeral)
        let secret = try handsetEphemeral.sharedSecretFromKeyAgreement(with: desktopEphemeral.publicKey)
        let salt = Data(SHA256.hash(data: hello.canonical(role: "mac", group: group, challenge: "") + phoneTranscript))
        let phoneWrite = secret.hkdfDerivedSymmetricKey(using: SHA256.self, salt: salt,
            sharedInfo: Data("PRemote/1/phone".utf8), outputByteCount: 32)
        let index = Data([0,0,0,0,0,0,0,1])
        let nonce = try AES.GCM.Nonce(data: Data(repeating: 0, count: 4) + index)
        let sample = Data([0]) + Data(#"{"type":"lease"}"#.utf8)
        let packet = try AES.GCM.seal(sample, using: phoneWrite, nonce: nonce)
        let wire = index + packet.ciphertext + packet.tag
        let opened = try channel.open(wire)
        precondition(opened == sample)
        precondition((try? channel.open(wire)) == nil)
        print("Signed invitation, pairing approval, saved identity and end-to-end authentication passed.")
    }

    private static func checkInvitationAndStoredIdentity(identity: P256.Signing.PrivateKey, phone: Data) throws {
        var record = try VaultRecord(secretKey: identity.rawRepresentation, tailnet: TailnetProfile())
        precondition(record.phone == nil)
        let address = "[fd7a:115c:a1e0::1]:47653"
        let now = Date()
        let invite = try PairingInvitation(address: address, credentials: record, identity: identity,
                                           enrollmentKey: "", now: now)
        precondition(!invite.containsEnrollmentKey && invite.expiresAt == now.addingTimeInterval(300))
        let prefix = "PRemote2:"
        precondition(invite.text.hasPrefix(prefix))
        let pieces = invite.text.dropFirst(prefix.count).split(separator: ".")
        precondition(pieces.count == 2)
        let payload = try Data.decoded(String(pieces[0]))
        let der = try Data.decoded(String(pieces[1]))
        let signature = try P256.Signing.ECDSASignature(derRepresentation: der)
        precondition(identity.publicKey.isValidSignature(signature, for: Data(prefix.utf8) + payload))
        let origin = try EmbeddedTailnet.hostAddress(seed: record.transportSeed)
        let invitation = try JSONSerialization.jsonObject(with: payload) as? [String: Any]
        precondition(invitation?["url"] as? String == origin + "@" + address)
        precondition(invitation?["group"] as? String == record.tailnet.group && invitation?["enrollmentKey"] == nil)

        record.phone = phone
        let restored = try JSONDecoder().decode(VaultRecord.self, from: JSONEncoder().encode(record))
        precondition(restored.phone == phone && restored.transportSeed == record.transportSeed)
    }
}
