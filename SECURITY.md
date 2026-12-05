# Security policy

PRemote is remote-control software. Pair only devices controlled by people you trust. The paired recipient is authorized to receive the selected screen or data; transport encryption is not protection from a malicious paired recipient.

## Trust boundaries

- Network membership and PRemote device pairing are separate checks.
- First pairing requires a signed, expiring invitation, its proof, and approval after comparing a six-digit code on both devices. Saved device keys are checked on reconnection.
- TLS pins the host's invitation key rather than using public-CA hostname authentication for the private endpoint. `InsecureSkipVerify` is paired with an explicit pinned-key verification callback; removing that callback would be a security regression.
- PRemote control/video records authenticate and enforce their sequence. A short renewed session lease gates remote-view actions.
- Dedicated computer windows are identified using the official app signature and process/window identities. Windows publisher matching uses exact verified signer names, not a substring.
- Phone diagnostic and local management channels authenticate and limit operations separately. Powerful ADB and Accessibility permissions remain explicit user choices.
- OS administrators, a compromised OS/account, maliciously modified builds and a deliberately authorized malicious peer are outside the protection offered by these checks.

Review [PRIVACY.md](PRIVACY.md) for macOS automatic unlock, password processing and Android screen/ADB privileges. Do not deploy with broad networking grants merely because additional app authentication exists.

## Reporting a vulnerability

Use GitHub's **Report a vulnerability** feature when enabled on the published repository. If unavailable, ask the maintainer for a private reporting route without including exploit details or sensitive attachments in a public issue. A private report should contain affected versions, platform, expected/observed behavior and a minimal reproduction using synthetic keys and data.

Never post real keys, pairing QR codes, passwords, screenshots of private content, signing files or unredacted device state. If a real credential was exposed, revoke or rotate it before attempting to remove copies. Deleting a current file does not remove it from Git history or existing clones; see [GitHub's sensitive-data guidance](https://docs.github.com/en/authentication/keeping-your-account-and-data-secure/removing-sensitive-data-from-a-repository).

The source review and automated checks are not a formal independent audit or a promise of security. Windows UI and capture behavior remains unverified on native Intel/AMD hardware. Existing application binaries are not part of this source export; build and review release artifacts separately.
