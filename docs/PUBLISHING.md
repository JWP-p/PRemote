# Publishing the source safely

Publish only this dedicated source directory. Do not initialize or push a repository from its former parent workspace, and do not upload a ZIP of the developer's entire working directory. This export has no inherited Git history.

## Review the source snapshot

```sh
python3 tools/check-public-source.py
bash tools/scan-secrets.sh
git status --short --ignored
git diff --cached --stat
git diff --cached
```

Before the initial `git init`, the Git commands above are not applicable; the Python and directory secret checks still work. After initializing/staging, repeat the checks and inspect exactly what will be committed. Never force-add signing files, local device state, diagnostic output or build products. An ignore file is a precaution, not a way to remove a previously tracked secret.

The current public scope is `macos/`, `windows/`, `android/`, `tailnet/`, their necessary `tools/`, tests, UI assets and public documentation. Old relay/server service files, the legacy Rust transport, the iOS target, signing material, existing installers and local runtime state are not included.

## Review commit metadata

Git commits can publish the author's name and email address. Select the name you intend to make public and your account's actual GitHub noreply address before committing. Use repository-local configuration or per-command settings; do not accidentally use a private institutional/personal email. Do not put the private email in a committed `.mailmap` as a supposed redaction.

The MIT license uses the project attribution `PRemote contributors`. Third-party notices remain under their respective licenses. Review any additional contributions and third-party assets before expanding the scope.

## GitHub configuration

- Choose the intended repository name, owner and visibility only after reviewing this snapshot.
- Enable private vulnerability reporting and available secret-scanning/push-protection features for the repository.
- Keep repository/organization secrets out of the source-check workflow. It requests read-only contents access and disables persistent checkout credentials.
- The workflow scans the checkout and full fetched Git history with redacted output. A failing check should be investigated before publishing a release.

The source preparation and local checks are separate from repository creation, publication and account settings.

## Binaries are a separate review

Earlier internal development installers are not included in this export and do not automatically acquire changes made during this source review. Build candidate release artifacts from the audited source, verify target architecture, signature, dependency notices and content, then scan them for personal identifiers and credentials before uploading them to a release. Keep the distributor's signing private key outside the repository.

If real credentials ever reached a remote repository, revoke/rotate them first and inspect history, releases, CI artifacts, forks and clones. GitHub's [sensitive-data removal documentation](https://docs.github.com/en/authentication/keeping-your-account-and-data-secure/removing-sensitive-data-from-a-repository) explains why deleting the current file alone is insufficient.
