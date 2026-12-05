import CryptoKit
import Foundation
import Security

struct TailnetProfile: Codable, Sendable {
    let group: String
    let macToken: String
    let phoneToken: String

    init() throws {
        group = UUID().uuidString.lowercased()
        macToken = try Data.random(32).b64
        phoneToken = try Data.random(32).b64
    }
}

struct VaultRecord: Codable, Sendable {
    let secretKey: Data
    let tailnet: TailnetProfile
    var phone: Data?
    var screenSharingPassword: String?

    var transportSeed: Data {
        HKDF<SHA256>.deriveKey(inputKeyMaterial: SymmetricKey(data: secretKey),
                              info: Data("PRemote direct endpoint/1/\(tailnet.group)".utf8),
                              outputByteCount: 32).withUnsafeBytes { Data($0) }
    }
}

enum Vault {
    private static let query: [String: Any] = [
        kSecClass as String: kSecClassGenericPassword,
        kSecAttrService as String: "app.premote.mac",
        kSecAttrAccount as String: "device-v2"
    ]

    static func load(allowInteraction: Bool) throws -> VaultRecord {
        if allowInteraction { return try readRecord() }
        // The existing device identity is in the macOS file-based login
        // keychain. Suppress its ACL dialog only during the startup lookup.
        var previous = DarwinBoolean(false)
        guard SecKeychainGetUserInteractionAllowed(&previous) == errSecSuccess,
              SecKeychainSetUserInteractionAllowed(false) == errSecSuccess else {
            throw RemoteError.keychain
        }
        defer { _ = SecKeychainSetUserInteractionAllowed(previous.boolValue) }
        return try readRecord()
    }

    private static func readRecord() throws -> VaultRecord {
        var request = query
        request[kSecReturnData as String] = true
        request[kSecMatchLimit as String] = kSecMatchLimitOne
        var result: CFTypeRef?
        let status = SecItemCopyMatching(request as CFDictionary, &result)
        if status == errSecItemNotFound {
            let record = try VaultRecord(secretKey: P256.Signing.PrivateKey().rawRepresentation,
                                         tailnet: TailnetProfile())
            var retired = query
            retired[kSecAttrAccount as String] = "device-v1"
            let removed = SecItemDelete(retired as CFDictionary)
            guard removed == errSecSuccess || removed == errSecItemNotFound else {
                throw RemoteError.keychain
            }
            try EmbeddedTailnet.resetEnrollment()
            try save(record)
            return record
        }
        guard status == errSecSuccess, let bytes = result as? Data else {
            throw RemoteError.keychain
        }
        return try JSONDecoder().decode(VaultRecord.self, from: bytes)
    }

    static func save(_ record: VaultRecord) throws {
        let data = try JSONEncoder().encode(record)
        var status = SecItemUpdate(query as CFDictionary, [kSecValueData: data] as CFDictionary)
        if status == errSecItemNotFound {
            var entry = query
            entry[kSecValueData as String] = data
            status = SecItemAdd(entry as CFDictionary, nil)
        }
        guard status == errSecSuccess else {
            throw RemoteError.unavailable("未能将凭据保存至 Mac 钥匙串")
        }
    }
}
