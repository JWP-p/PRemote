# Privacy and data handling

## Source publication and local data

This source tree does not include users' accounts, real enrollment keys, pairing records, screen-sharing passwords, Android signing keys, private server deployment configuration or existing compiled applications. App identities and session credentials are generated on each user's devices. A generic app identifier or the public signing identity used to recognize official Codex is not a user credential and remains in the code for authentication.

Private runtime data belongs in the operating system's application-data and credential stores. It must not be copied into this repository or attached to public issues. `.gitignore` cannot protect a file that was already committed or deliberately force-added; the source and secret checks provide additional checks.

## Network recipients

- PRemote uses the configured user's Tailscale account and the Tailscale control service for authorization, device discovery and coordination. This exposes necessary account/device public keys, node addresses, connectivity information and public-network metadata to the networking service.
- The pinned networking source is patched to disable DERP data forwarding. STUN and discovery traffic remain necessary. Direct-connection failures can therefore reduce availability on restricted networks.
- Application payloads use the underlying encrypted Tailscale path and separate PRemote pinned TLS/device authentication. Video and control messages have application-layer authenticated encryption. Encryption protects transport; the authenticated recipient can see the data it is authorized to receive.
- The application contains no project-operated analytics, advertising or crash-upload endpoint. The embedded network library disables its remote logging facility and discards its user/debug log output. This does not disable normal Tailscale account/control metadata processing or the host operating system's own diagnostics.

## Computer capture and input

macOS uses ScreenCaptureKit, Accessibility and code-signing checks. Windows uses Windows Graphics Capture, UI Automation, process/window identity checks and Authenticode validation. Capture targets a dedicated Codex window. Screen recording and input permissions are sensitive and must be granted by the device owner.

Pairing identity, window identifiers, geometry and hashed window titles can be stored to recover the same window. Hashing a predictable title does not make it anonymous. Local operational logs can include connection timing, process/window identifiers, geometry and success/failure codes. The project does not intentionally log QR codes, enrollment keys, input text, screenshots or passwords.

## Credentials and pairing invitations

- macOS stores its device identity, paired-phone public key and optional screen-sharing password in the user's Keychain.
- Windows protects its identity and pairing vault with the current user's DPAPI. Network enrollment state is kept under that user's local application-data directory.
- Android stores private key material in Android KeyStore and encrypts stored pairing data. Application backup is disabled. This does not protect against a fully compromised operating system or another program already acting with the user's privileges.
- Tailscale enrollment/identity state is stored in each application's data directory. Public source does not contain these per-device records.
- QR invitations contain a transport credential, pairing proof, public identity and possibly a real Tailscale enrollment key. Never share a QR, invitation string or a screenshot of it publicly. App-level invitation expiry and Tailscale key expiry are different; revoke an exposed enrollment key separately.

Signing certificates contain public identity information. A certificate can be included in a signed application, but its private signing key and password must never be committed. Build signing configuration is supplied through environment variables and external local files.

## Optional macOS automatic unlock

This feature is off until explicitly configured. It has a wider privacy impact than viewing an already unlocked desktop:

1. The user configures macOS Screen Sharing with an eight-character VNC password and restricts that system service to local connections. PRemote stores that screen-sharing password in the Mac Keychain. PRemote does not configure the operating-system service automatically.
2. If the phone owner separately saves the Mac account password, Android encrypts it with an authentication-gated KeyStore key. A recent phone biometric/device-credential authorization is required before the password can be used.
3. For a short-lived, authenticated unlock request, the phone sends that account password through the encrypted PRemote session to the paired Mac. The Mac necessarily handles the plaintext in memory and submits it to the locally connected, verified Apple Screen Sharing process.
4. The Mac checks that the session remains authorized and the current user remains locked, expires the request, and limits retry frequency. The account password is not written to the Mac vault by this feature, but immutable strings and memory managed by the runtimes do not provide a guarantee of immediate memory erasure.

Only enable this on trusted devices and verify the system service's local-only exposure. A configuration flag is not a substitute for a network exposure check. Remove the saved phone password and Mac screen-sharing setup to stop using the feature. Source publication does not publish a user's stored passwords, but this runtime password flow must be understood before enabling it.

Windows does not implement this password flow: it can request display wake and resumes after the computer is locally unlocked. It neither stores nor submits a Windows sign-in password.

## Optional Android tools

These are separate capabilities with separate authorizations:

| Capability | Data / access | Authorization and limits |
| --- | --- | --- |
| Wireless ADB | A temporary tunnel to the phone's system wireless ADB service | The phone must enable wireless debugging and authorize the ADB host. An authorized ADB session has the Android shell's capabilities, which are broader than PRemote's diagnostic queries. |
| Background diagnostics | Device model/API, selected installed-app/version information, crash counts and selected fault markers | Enabled through an authorized USB shell for the paired computer; the phone shows an ongoing service notification and can stop it. It may remain enabled across phone restarts and need not require the remote-view UI to stay open. |
| Screenshots and taps | The current phone display, which can contain private content from other apps or notifications | Requires the phone owner's Accessibility permission and paired diagnostic channel. Screen access is denied while locked and in selected system-sensitive apps. Tap tickets expire after 30 seconds, are single-use and become invalid after window changes. This is not a guarantee that all sensitive content will be detected. |
| APK transfer and installation | A selected APK is staged in the phone's private app storage | The transfer is bound to the paired computer. The phone must allow PRemote to request package installation, and Android's system confirmation still applies. |
| USB auto-check | A selected USB device identifier and local ADB/tool paths on the computer | Explicitly enabled under the current user; can be disabled separately. These local records must not be published. |

The diagnostic `logs` command returns predefined fault markers and counts, not full application log text. Local ADB itself is a more powerful system interface: do not authorize an untrusted computer merely to enable diagnostics.

Phone tools reach a private Unix socket on macOS or a current-user-restricted named pipe on Windows. The phone's internal loopback diagnostic endpoint also authenticates requests. These local controls are not public HTTP management endpoints.

## Revocation and reports

Disconnecting the remote-view session stops its capture/input. Background phone tools can remain authorized separately; use their stop notification, diagnostic stop command, unpair action or system permission settings to revoke them. Revoke a stolen enrollment key or device from the networking account as well.

Do not upload application-data folders, Keychain/KeyStore exports, signing files, QR codes, account passwords, screenshots or raw device logs with bug reports. Follow [SECURITY.md](SECURITY.md) for a private report.
