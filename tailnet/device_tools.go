package main

import (
	"encoding/binary"
	"io"
	"net/http"
	"time"
)

const (
	phoneScreen      = 4
	phoneTap         = 5
	phoneAPK         = 6
	phoneAPKInstall  = 7
	phoneAPKStatus   = 8
	phoneScreenLimit = 4 << 20
	phoneAPKLimit    = 256 << 20
)

func devicePayloadLimit(op byte) (int64, bool) {
	switch op {
	case phoneScreen, phoneAPKStatus:
		return 0, true
	case phoneTap, phoneAPKInstall:
		return 512, true
	case phoneAPK:
		return phoneAPKLimit, true
	default:
		return 0, false
	}
}

func diagnosticDeadline(op byte) time.Duration {
	switch op {
	case phoneAPK:
		return 7 * time.Minute
	case phoneAPKInstall:
		return 45 * time.Second
	case phoneScreen, phoneTap:
		return 12 * time.Second
	default:
		return 6 * time.Second
	}
}

func diagnosticResponseLimit(op byte) uint32 {
	if op == phoneScreen {
		return phoneScreenLimit
	}
	return diagnosticsLimit
}

func diagnosticPayloadSize(r io.Reader, limit int64) (int64, bool) {
	var size [4]byte
	if _, err := io.ReadFull(r, size[:]); err != nil {
		return 0, false
	}
	n := int64(binary.BigEndian.Uint32(size[:]))
	return n, n <= limit && (limit == 0 || n != 0)
}

func (h *adbHost) deviceTools(w http.ResponseWriter, r *http.Request) {
	var command [2]byte
	switch r.Method + " " + r.URL.Path {
	case "GET /phone/screen":
		command[0] = phoneScreen
	case "POST /phone/tap":
		command[0] = phoneTap
	case "POST /phone/apk":
		command[0] = phoneAPK
	case "POST /phone/install":
		command[0] = phoneAPKInstall
	case "GET /phone/apk":
		command[0] = phoneAPKStatus
	default:
		http.NotFound(w, r)
		return
	}
	limit, _ := devicePayloadLimit(command[0])
	if r.URL.RawQuery != "" || r.ContentLength < 0 || r.ContentLength > limit ||
		(limit > 0 && r.ContentLength == 0) {
		http.Error(w, "Invalid PRemote phone request body", http.StatusBadRequest)
		return
	}
	h.exchangeDiagnostic(w, r, command, true)
}
