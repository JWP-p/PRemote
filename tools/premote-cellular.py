#!/usr/bin/env python3
"""Bootstrap the diagnostics in the already installed PRemote APK over USB."""

import re
import shlex
import subprocess
import sys
import time
import uuid

PROVIDER = "content://app.premote.android.diagnostics"
APK_PATH = re.compile(r"package:(/data/app/[A-Za-z0-9_./~+=-]+/base\.apk)")
PACKAGE = "app.premote.android"
ENTRY = PACKAGE + ".BuiltinDiagnostics"
EMBEDDED_VERSION = 25


class SetupError(RuntimeError):
    pass


def run(adb, *arguments, data=None, timeout=12):
    try:
        result = subprocess.run([*adb, *arguments], input=data, text=True,
                                capture_output=True, timeout=timeout, check=False)
    except (OSError, subprocess.TimeoutExpired) as problem:
        raise SetupError("USB setup could not complete") from problem
    if result.returncode:
        raise SetupError("Authorized USB ADB is required")
    return result.stdout.strip()


def shell(adb, *arguments):
    return run(adb, "shell", "-T", shlex.join(arguments))


def provider(adb, method, *arguments):
    return shell(adb, "content", "call", "--uri", PROVIDER, "--method", method, *arguments)


def show_premote(adb):
    shell(adb, "am", "start", "-W", "--user", "0", "--activity-single-top",
          "-n", PACKAGE + "/.MainActivity")


def start(adb):
    installed = shell(adb, "pm", "path", "--user", "0", PACKAGE)
    path = next((match[1] for line in installed.splitlines() if (match := APK_PATH.fullmatch(line))), None)
    if path is None or shell(adb, "id", "-u") != "2000":
        raise SetupError("Install PRemote and use its authorized USB shell first")
    packages = shell(adb, "cmd", "package", "list", "packages", "--user", "0", "--show-versioncode", PACKAGE)
    version = re.search(r"^package:" + re.escape(PACKAGE) + r"\s+versionCode:(\d+)\s*$", packages, re.MULTILINE)
    if version and int(version[1]) >= EMBEDDED_VERSION:
        enabled = provider(adb, "enable")
        if "enabled=true" not in enabled:
            raise SetupError("PRemote could not enable diagnostics for its paired Mac")
        if "running=true" not in enabled:
            show_premote(adb)
        print("PRemote background diagnostics enabled for the paired Mac.")
        return
    identifier = uuid.uuid4().hex
    prepared = provider(adb, "prepare", "--arg", identifier)
    key = re.search(r"\bbootstrapKey=([A-Za-z0-9+/]{43}=)", prepared)
    if key is None:
        raise SetupError("PRemote did not grant a local diagnostic setup token")
    directory = "/data/local/tmp/premote-cellular." + identifier
    quoted = shlex.quote(directory)
    encoded_apk = shlex.quote(path)
    # The setup key is transferred on stdin and is removed by the phone service.
    command = (
        f"umask 077; mkdir {quoted} && cat > {quoted}/key && "
        f"(CLASSPATH={encoded_apk} /system/bin/setsid /system/bin/app_process /system/bin "
        f"--nice-name=premote-cellular {ENTRY} {identifier} </dev/null >{quoted}/trace 2>&1 &)"
    )
    try:
        run(adb, "shell", "-T", command, data=key[1] + "\n")
        for _ in range(30):
            state = run(adb, "shell", "-T",
                        f"if [ -s {quoted}/ready ]; then cat {quoted}/ready; fi")
            if re.fullmatch(r"\d{1,5}", state) and 1024 <= int(state) <= 65535 and state != "5555":
                break
            time.sleep(.2)
        else:
            raise SetupError("The PRemote APK diagnostic process did not start")
        response = provider(adb, "activate", "--arg", identifier, "--extra", f"port:i:{state}")
        if "active=true" not in response:
            raise SetupError("PRemote could not recognize its own local diagnostic process")
        show_premote(adb)
    finally:
        try:
            run(adb, "shell", "-T", f"rm -f {quoted}/key {quoted}/ready {quoted}/trace; rmdir {quoted}")
        except SetupError:
            pass
    print("PRemote cellular diagnostics started. The embedded Tail connection can now be used.")


def main():
    if len(sys.argv) not in (3, 6) or sys.argv[1] not in {"start", "stop"}:
        raise SystemExit("Usage: premote-cellular.py start|stop /path/to/adb [--transport ID SERIAL]")
    action, adb_path = sys.argv[1:3]
    adb = (adb_path, "-d")
    if len(sys.argv) == 6:
        if sys.argv[3] != "--transport" or not re.fullmatch(r"[0-9]{1,10}", sys.argv[4]):
            raise SetupError("Invalid USB transport")
        adb = (adb_path, "-t", sys.argv[4])
        if run(adb, "get-serialno") != sys.argv[5]:
            raise SetupError("The attached handset changed")
    if run(adb, "get-state") != "device" or not run(adb, "get-devpath").startswith("usb:"):
        raise SetupError("Connect the authorized USB device once")
    if action == "start":
        start(adb)
    else:
        if "stopped=true" not in provider(adb, "stop"):
            raise SetupError("The phone did not confirm stopping PRemote diagnostics")
        print("PRemote cellular diagnostics stopped.")


if __name__ == "__main__":
    try:
        main()
    except SetupError as problem:
        print(str(problem), file=sys.stderr)
        sys.exit(1)
