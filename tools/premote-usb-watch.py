#!/usr/bin/env python3
"""Initialize the selected PRemote handset on a new authorized USB attachment."""

from pathlib import Path
import os
import plistlib
from tempfile import NamedTemporaryFile
import re
import subprocess
import sys
import time


def invoke(*args, timeout=7):
    return subprocess.run(args, text=True, capture_output=True, timeout=timeout)


def attachment(adb, serial):
    reply = invoke(adb, "devices", "-l")
    if reply.returncode:
        return None
    for row in reply.stdout.splitlines()[1:]:
        fields = row.split()
        if fields[:2] != [serial, "device"]:
            continue
        transport = next((value for value in fields[2:] if value.startswith("transport_id:")), "")
        if transport and any(value.startswith("usb:") for value in fields[2:]):
            return transport.split(":", 1)[1]
    return None


def watch(adb, serial, cli, setup):
    handled = None
    next_attempt = 0
    while True:
        try:
            present = attachment(adb, serial)
            if present is None:
                handled = None
                next_attempt = 0
            elif present != handled and time.monotonic() >= next_attempt:
                status = invoke(cli, "status", timeout=13)
                if status.returncode == 0 and status.stdout.strip() != "unpaired":
                    result = invoke(sys.executable, setup, "start", adb, "--transport", present, serial, timeout=27)
                    if result.returncode == 0:
                        print("Authorized USB handset checked.", flush=True)
                        handled = present
                    else:
                        print("Authorized USB initialization deferred.", flush=True)
                next_attempt = time.monotonic() + 15
        except (OSError, subprocess.TimeoutExpired):
            next_attempt = time.monotonic() + 15
        time.sleep(3)


LABEL = "app.premote.mac.usb-diagnostics"


def manage(action, args):
    domain = "gui/" + str(os.getuid())
    service = domain + "/" + LABEL
    plist = Path.home() / "Library/LaunchAgents" / (LABEL + ".plist")
    if action == "status":
        loaded = invoke("/bin/launchctl", "print", service).returncode == 0
        print("PRemote automatic USB initialization: " + ("enabled" if loaded else "disabled"))
        return
    if action == "disable":
        invoke("/bin/launchctl", "bootout", service)
        plist.unlink(missing_ok=True)
        return
    adb, cli, setup = args
    current = invoke(adb, "-d", "get-state")
    path = invoke(adb, "-d", "get-devpath")
    identifier = invoke(adb, "-d", "get-serialno")
    serial = identifier.stdout.strip()
    if (current.stdout.strip() != "device" or not path.stdout.strip().startswith("usb:")
        or not re.fullmatch(r"[A-Za-z0-9_-]{5,128}", serial)):
        raise SystemExit("Attach the authorized USB handset first")
    if invoke(cli, "status", timeout=13).stdout.strip() in ("", "unpaired"):
        raise SystemExit("Pair the handset in PRemote first")
    folder = Path.home() / "Library/Application Support/PRemote"
    config = {
        "Label": LABEL,
        "ProgramArguments": [sys.executable, str(Path(__file__).resolve()), adb, serial, cli, setup],
        "RunAtLoad": True,
        "KeepAlive": True,
        "ThrottleInterval": 8,
        "StandardOutPath": str(folder / "usb-diagnostics.log"),
        "StandardErrorPath": str(folder / "usb-diagnostics.log"),
    }
    plist.parent.mkdir(exist_ok=True)
    with NamedTemporaryFile(dir=plist.parent, delete=False) as output:
        plistlib.dump(config, output)
        provisional = Path(output.name)
    try:
        invoke("/bin/launchctl", "bootout", service)
        provisional.replace(plist)
        result = invoke("/bin/launchctl", "bootstrap", domain, str(plist))
        if result.returncode:
            plist.unlink(missing_ok=True)
            raise OSError("Could not start the PRemote USB job: " + result.stderr.strip())
    finally:
        provisional.unlink(missing_ok=True)
    print("PRemote will check the selected handset on authorized USB attachment.")


if __name__ == "__main__":
    action = sys.argv[1] if len(sys.argv) > 1 else ""
    if (action == "enable" and len(sys.argv) == 5) or (action in ("status", "disable") and len(sys.argv) == 2):
        manage(action, sys.argv[2:])
    elif len(sys.argv) == 5 and re.fullmatch(r"[A-Za-z0-9_-]{5,128}", sys.argv[2]):
        if not all(Path(path).is_absolute() for path in (sys.argv[1], sys.argv[3], sys.argv[4])):
            raise SystemExit("Use absolute PRemote tool paths")
        watch(*sys.argv[1:])
    else:
        raise SystemExit("Usage: premote-adb usb-watch [enable|status|disable]")
