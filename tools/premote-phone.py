#!/usr/bin/env python3
"""Use the phone tools on PRemote's local, paired control socket."""

import argparse
import base64
import binascii
import http.client
import json
import os
from pathlib import Path
import socket
import sys
import time

CONTROL = Path.home() / "Library/Application Support/PRemote/Tailnet/android-adb.sock"
MAX_APK = 256 * 1024 * 1024


class LocalHTTP(http.client.HTTPConnection):
    def connect(self):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(self.timeout)
        self.sock.connect(str(CONTROL))


def request(method, path, payload=None, length=0, timeout=15):
    conn = LocalHTTP("localhost", timeout=timeout)
    try:
        conn.request(method, path, body=payload, headers={"Content-Length": str(length)})
        reply = conn.getresponse()
        body = reply.read(4 * 1024 * 1024 + 1)
        if len(body) > 4 * 1024 * 1024:
            raise OSError("PRemote response exceeded its size limit")
        return reply.status, body
    finally:
        conn.close()


def tool(method, path, payload=None, length=0, timeout=15):
    end = time.monotonic() + 12
    while True:
        status, body = request(method, path, payload, length, timeout)
        if status == 200:
            value = json.loads(body)
            if not isinstance(value, dict):
                raise ValueError("Invalid phone response")
            return value
        if status != 409 or time.monotonic() >= end:
            raise OSError(body.decode(errors="replace").strip())
        if hasattr(payload, "seek"):
            payload.seek(0)
        time.sleep(1)


class Upload:
    def __init__(self, stream, length):
        self.stream = stream
        self.length = length
        self.remaining = length

    def read(self, size):
        data = self.stream.read(min(size, self.remaining))
        self.remaining -= len(data)
        if not data and self.remaining:
            raise OSError("APK changed during transfer")
        return data

    def seek(self, index):
        if index != 0:
            raise ValueError("Unexpected upload offset")
        self.stream.seek(0)
        self.remaining = self.length


def command(args):
    if args.action == "screen":
        reply = tool("GET", "/phone/screen")
        if "error" not in reply:
            content = base64.b64decode(reply.pop("jpeg"), validate=True)
            with args.file.open("xb") as output:
                output.write(content)
            reply["file"] = str(args.file)
        return reply
    if args.action == "tap":
        body = json.dumps({"ticket": args.ticket, "x": args.x, "y": args.y}).encode()
        return tool("POST", "/phone/tap", body, len(body))
    if args.action == "send":
        if not args.file.is_file():
            raise OSError("Choose a regular APK file")
        with args.file.open("rb") as stream:
            length = os.fstat(stream.fileno()).st_size
            if not 0 < length <= MAX_APK:
                raise OSError("APK must be between 1 byte and 256 MiB")
            return tool("POST", "/phone/apk", Upload(stream, length), length, 430)
    if args.action in ("install", "cancel"):
        payload = {"sha256": args.sha256}
        if args.action == "cancel":
            payload["cancel"] = True
        elif args.retry:
            payload["retry"] = True
        body = json.dumps(payload).encode()
        return tool("POST", "/phone/install", body, len(body), 50)
    return tool("GET", "/phone/apk")


def main():
    parser = argparse.ArgumentParser(prog="premote-adb phone")
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("screen").add_argument("file", type=Path)
    tap = commands.add_parser("tap")
    tap.add_argument("ticket")
    tap.add_argument("x", type=int)
    tap.add_argument("y", type=int)
    commands.add_parser("send").add_argument("file", type=Path)
    install = commands.add_parser("install")
    install.add_argument("sha256")
    install.add_argument("--retry", action="store_true", help="re-create a pending approval when its notification can't be reopened")
    commands.add_parser("cancel").add_argument("sha256")
    commands.add_parser("apk-status")
    try:
        value = command(parser.parse_args())
        print(json.dumps(value, ensure_ascii=False))
        return bool(value.get("error"))
    except (OSError, ValueError, KeyError, http.client.HTTPException, binascii.Error) as problem:
        print(str(problem), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
