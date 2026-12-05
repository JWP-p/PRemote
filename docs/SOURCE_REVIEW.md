# Source-publication review — 2026-12-05

This review covers the prepared macOS, Windows x86-64 and Android ARM64 source export. It is a local source/privacy review with targeted security fixes and build checks, not an independent penetration test or a native Windows UI test. The review was performed locally before publication.

## Publication material removed or excluded

- Local Android signing private key/password files and all compiled/distribution artifacts were excluded rather than copied into the source snapshot.
- Old relay deployment/service files identifying a developer-operated server, the legacy transport, iOS target and unrelated parent-workspace configuration were excluded from this three-platform scope.
- Finder metadata was excluded. Eight EXIF chunks inside the macOS icon container were removed. Compressed PNG pixel data was preserved; the review does not claim those chunks contained a particular personal identifier or location.
- The snapshot has no inherited `.git` directory or commit history. Commit author/email privacy must be selected when initializing the published repository.
- The final source checks include source files and Git-index blobs, so an already-staged credential is still caught even after it is redacted in the working copy. A checksum-pinned, redacted Gitleaks scan and a read-only GitHub Actions workflow were added.

## Security fixes in the source candidate

### Exact Windows publisher identity

The previous publisher-name check accepted any trusted certificate display name containing `OpenAI`. The source candidate instead checks the actual signer from the successful Windows trust-validation state, then requires an exact approved publisher name. Lookalike, suffix and embedded-null cases are covered by a portable policy regression check. Native Windows capture/UI behavior still needs Intel/AMD hardware validation.

### Updated Android networking dependencies

The earlier build dependency baseline used OkHttp 3.14.9 and Okio 1.17.5, which match the affected version ranges in [CVE-2021-0341](https://osv.dev/vulnerability/GHSA-3cqm-mf7h-prrj) and [CVE-2023-3635](https://osv.dev/vulnerability/GHSA-w33c-445m-f8w7). A version match does not establish that those flaws were exploited or reachable through PRemote's local WebSocket transport. The source candidate upgrades to OkHttp 4.12.0 and Okio JVM 3.6.0 and pins the required Kotlin/annotation libraries as well.

`android/dependencies.json` records eight exact artifacts and SHA-256 values. Download/build checks reject changed, missing, extra or symlinked JARs. Java annotation processing is disabled because this application does not require it. All eight updated Maven coordinates returned no matched advisory in the OSV query performed for this review; that is a point-in-time database result.

The initial public source release is version 0.1 across macOS, Windows and Android (Android version code 30; macOS build 41). Earlier internal development binaries are not included; their private development labels are not public release versions.

## Checks performed

| Check | Result and scope |
| --- | --- |
| Gitleaks 8.30.1, local directory scan | No credential findings in the prepared source tree. No private-key values are written into this document. |
| Custom publication checks | No personal home paths, known developer identifiers, private signing/runtime files, legacy service files, compiled archives or retained image metadata in the source export. |
| Go vulnerability analysis | `govulncheck` 1.10.0, Go 1.27.4, symbol/source mode, official database: no findings on the host-platform shared Go build analyzed. It does not establish coverage of platform-specific Windows/Android paths or all dependency risks. |
| Android Maven advisory query | No matched advisories for the eight updated coordinates at query time. |
| Publication/dependency regression checks | Checks cover secret-value suppression, signing files, artifacts, symlinks, staged-secret/worktree-redaction cases and changed/extra/symlinked Java dependencies. |
| Existing shared protocol simulations | Authentication, saved-device reconnects, native-host phone tools, diagnostic operations and transport policies passed using synthetic/local peers. |
| macOS | Application built and ad-hoc signature verified; synthetic invitation, authentication, window/desktop/fullscreen/geometry checks passed. No app was installed or given live system permissions for these checks. |
| Windows x86-64 | Both executables cross-compiled; portable framing, recovery, pairing and publisher policies passed. No native Intel/AMD session or ARM Windows test was run. |
| Android ARM64 | Application rebuilt with pinned new dependencies, APK aligned and signature verified. No installation or live phone-control validation was performed for this review. |

The macOS build still emits deprecation warnings for older Keychain interaction APIs. This review did not migrate that runtime credential-store behavior.

## Runtime privacy decisions that remain important

- Optional macOS automatic unlock handles a real account password in the authenticated Mac process. It is not made anonymous or harmless by encryption. Its local-only Screen Sharing requirement and phone-side authentication must be understood before opting in.
- Authorized phone Accessibility/ADB tools can access private phone content or exercise Android shell capabilities. Diagnostics can remain authorized separately from the remote-view session. Revoke them explicitly when no longer needed.
- Tailscale account/control and connectivity metadata are necessary for the networking path. No claim of anonymous networking is made.
- Pairing QR codes and invitation strings remain credentials, and app-level expiry does not revoke an embedded enrollment key.
- Source openness and a clean secret scan do not prove absence of all vulnerabilities. Review binaries, signing identity, permission prompts and GitHub commit/release metadata separately before distribution.

See [PRIVACY.md](../PRIVACY.md), [SECURITY.md](../SECURITY.md) and [publishing instructions](PUBLISHING.md) for the corresponding boundaries and controls.
