package main

import (
	"bytes"
	"context"
	"encoding/binary"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"testing"
)

func TestPhoneToolPayloadLimits(t *testing.T) {
	for _, tc := range []struct {
		op    byte
		size  uint32
		valid bool
	}{
		{phoneScreen, 0, true},
		{phoneScreen, 1, false},
		{phoneTap, 0, false},
		{phoneTap, 512, true},
		{phoneTap, 513, false},
		{phoneAPK, phoneAPKLimit, true},
		{phoneAPK, phoneAPKLimit + 1, false},
	} {
		limit, known := devicePayloadLimit(tc.op)
		var header [4]byte
		binary.BigEndian.PutUint32(header[:], tc.size)
		size, valid := diagnosticPayloadSize(bytes.NewReader(header[:]), limit)
		if !known || valid != tc.valid || size != int64(tc.size) {
			t.Fatalf("operation %d, size %d: got %d, %t", tc.op, tc.size, size, valid)
		}
	}
}

func TestPhoneToolRejectsUnexpectedRequestsBeforePeerAccess(t *testing.T) {
	host := &adbHost{}
	for _, tc := range []struct {
		method, path, body string
		want               int
	}{
		{"GET", "/phone/screen?q=1", "", http.StatusBadRequest},
		{"POST", "/phone/tap", "", http.StatusBadRequest},
		{"GET", "/phone/screen", "text", http.StatusBadRequest},
		{"GET", "/phone/not-a-tool", "", http.StatusNotFound},
	} {
		res := httptest.NewRecorder()
		host.deviceTools(res, httptest.NewRequest(tc.method, tc.path, bytes.NewBufferString(tc.body)))
		if res.Code != tc.want {
			t.Fatalf("%s %s: got %d, want %d", tc.method, tc.path, res.Code, tc.want)
		}
	}
}

func TestPhoneToolFileTransferUsesBoundedFrame(t *testing.T) {
	host, telephone := net.Pipe()
	defer telephone.Close()
	route := &adbHost{ctx: context.Background(), diagnostic: host}
	apk := []byte{0x50, 0x4b, 3, 4, 1, 2, 3, 4}
	received := make(chan []byte, 1)
	go func() {
		defer close(received)
		defer telephone.Close()
		var op [2]byte
		if _, err := io.ReadFull(telephone, op[:]); err != nil || op != [2]byte{phoneAPK, 0} {
			return
		}
		n, valid := diagnosticPayloadSize(telephone, phoneAPKLimit)
		if !valid || n != int64(len(apk)) {
			return
		}
		payload := make([]byte, n)
		if _, err := io.ReadFull(telephone, payload); err != nil {
			return
		}
		received <- payload
		_ = writeDiagnosticResult(telephone, []byte(`{"status":"staged"}`))
	}()
	result := httptest.NewRecorder()
	route.deviceTools(result, httptest.NewRequest("POST", "/phone/apk", bytes.NewReader(apk)))
	if result.Code != http.StatusOK || !bytes.Equal(<-received, apk) {
		t.Fatalf("transfer failed: %d %q", result.Code, result.Body.String())
	}
}
