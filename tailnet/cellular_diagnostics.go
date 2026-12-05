package main

import (
	"context"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"encoding/json"
	"errors"
	"io"
	"net"
	"net/http"
	"strconv"
	"time"
)

const (
	diagnosticsProtocol = "premote/cellular-diagnostics/1"
	diagnosticsLimit    = 8192
)

var diagnosticApps = map[string]byte{
	"premote": 1, "play-services": 2, "play-store": 3, "youtube": 4,
	"x": 5, "chatgpt": 6, "google-framework": 7,
}

func diagnosticRequest(kind, app string) ([2]byte, bool) {
	switch kind {
	case "device":
		return [2]byte{1, 0}, app == ""
	case "app":
		code := diagnosticApps[app]
		return [2]byte{2, code}, code != 0
	case "logs":
		code := diagnosticApps[app]
		return [2]byte{3, code}, code != 0
	default:
		return [2]byte{}, false
	}
}

func validDiagnosticRequest(command [2]byte) bool {
	return command == [2]byte{1, 0} ||
		((command[0] == 2 || command[0] == 3) && command[1] >= 1 && command[1] <= 7)
}

func readDiagnosticResult(conn net.Conn) ([]byte, error) {
	return readBoundedDiagnostic(conn, diagnosticsLimit)
}

func readBoundedDiagnostic(conn net.Conn, limit uint32) ([]byte, error) {
	var size [4]byte
	if _, err := io.ReadFull(conn, size[:]); err != nil {
		return nil, err
	}
	length := binary.BigEndian.Uint32(size[:])
	if length == 0 || length > limit {
		return nil, errors.New("invalid phone diagnostic response size")
	}
	out := make([]byte, length)
	if _, err := io.ReadFull(conn, out); err != nil {
		return nil, err
	}
	if !json.Valid(out) {
		return nil, errors.New("invalid phone diagnostic response")
	}
	return out, nil
}

func writeDiagnosticResult(conn net.Conn, data []byte) error {
	var size [4]byte
	binary.BigEndian.PutUint32(size[:], uint32(len(data)))
	if _, err := conn.Write(size[:]); err != nil {
		return err
	}
	_, err := conn.Write(data)
	return err
}

func diagnosticMAC(key []byte, role string, client, server []byte) []byte {
	mac := hmac.New(sha256.New, key)
	mac.Write([]byte("premote-cellular-v1/" + role))
	mac.Write(client)
	mac.Write(server)
	return mac.Sum(nil)
}

type diagnosticEndpoint struct {
	port int
	key  [32]byte
}

func (e diagnosticEndpoint) call(ctx context.Context, op [2]byte) ([]byte, error) {
	return e.exchange(ctx, op, nil, 0)
}

func (e diagnosticEndpoint) exchange(ctx context.Context, op [2]byte, payload io.Reader, length int64) ([]byte, error) {
	dialer := net.Dialer{Timeout: 600 * time.Millisecond}
	conn, err := dialer.DialContext(ctx, "tcp4", net.JoinHostPort("127.0.0.1", strconv.Itoa(e.port)))
	if err != nil {
		return nil, err
	}
	defer conn.Close()
	stop := context.AfterFunc(ctx, func() { conn.Close() })
	defer stop()
	conn.SetDeadline(time.Now().Add(diagnosticDeadline(op[0])))
	var hello [32]byte
	if _, err := rand.Read(hello[:]); err != nil {
		return nil, err
	}
	if _, err := conn.Write(hello[:]); err != nil {
		return nil, err
	}
	var proof [64]byte
	if _, err := io.ReadFull(conn, proof[:]); err != nil {
		return nil, err
	}
	if !hmac.Equal(proof[32:], diagnosticMAC(e.key[:], "server", hello[:], proof[:32])) {
		return nil, errors.New("unexpected local diagnostic identity")
	}
	client := diagnosticMAC(e.key[:], "client", hello[:], proof[:32])
	if _, err := conn.Write(append(client, op[:]...)); err != nil {
		return nil, err
	}
	if payload != nil {
		var size [4]byte
		binary.BigEndian.PutUint32(size[:], uint32(length))
		if _, err := conn.Write(size[:]); err != nil {
			return nil, err
		}
		if _, err := io.CopyN(conn, payload, length); err != nil {
			return nil, err
		}
	}
	return readBoundedDiagnostic(conn, diagnosticResponseLimit(op[0]))
}

func (h *adbHost) diagnosticStatus(w http.ResponseWriter, _ *http.Request) {
	h.mu.Lock()
	defer h.mu.Unlock()
	switch {
	case h.phone == nil:
		io.WriteString(w, "unpaired\n")
	case h.diagnosing != nil:
		io.WriteString(w, "in use\n")
	case h.diagnostic != nil:
		io.WriteString(w, "ready\n")
	default:
		io.WriteString(w, "waiting for PRemote cellular diagnostics\n")
	}
}

func (h *adbHost) diagnosticHandler(w http.ResponseWriter, r *http.Request) {
	op, ok := diagnosticRequest(r.PathValue("kind"), r.PathValue("app"))
	if !ok || r.URL.RawQuery != "" || r.ContentLength != 0 {
		http.Error(w, "Unknown PRemote diagnostic", http.StatusBadRequest)
		return
	}
	h.exchangeDiagnostic(w, r, op, false)
}

func (h *adbHost) exchangeDiagnostic(w http.ResponseWriter, r *http.Request, op [2]byte, tool bool) {
	h.mu.Lock()
	if h.diagnostic == nil || h.diagnosing != nil || h.ctx.Err() != nil {
		h.mu.Unlock()
		http.Error(w, "PRemote cellular diagnostics are awaiting the paired phone", http.StatusConflict)
		return
	}
	peer := h.diagnostic
	h.diagnostic = nil
	h.diagnosing = peer
	h.mu.Unlock()
	defer func() {
		peer.Close()
		h.mu.Lock()
		if h.diagnosing == peer {
			h.diagnosing = nil
		}
		h.mu.Unlock()
	}()
	stop := context.AfterFunc(r.Context(), func() { peer.Close() })
	defer stop()
	deadline := time.Now().Add(diagnosticDeadline(op[0]))
	peer.SetDeadline(deadline)
	if tool {
		_ = http.NewResponseController(w).SetWriteDeadline(deadline)
	}
	if _, err := peer.Write(op[:]); err != nil {
		http.Error(w, "Phone diagnostic disconnected", http.StatusBadGateway)
		return
	}
	if tool {
		var size [4]byte
		binary.BigEndian.PutUint32(size[:], uint32(r.ContentLength))
		if _, err := peer.Write(size[:]); err != nil {
			http.Error(w, "Phone tool disconnected", http.StatusBadGateway)
			return
		}
		if _, err := io.CopyN(peer, r.Body, r.ContentLength); err != nil {
			http.Error(w, "Phone upload interrupted", http.StatusBadGateway)
			return
		}
	}
	body, err := readBoundedDiagnostic(peer, diagnosticResponseLimit(op[0]))
	if err != nil {
		http.Error(w, "Phone diagnostic unavailable", http.StatusBadGateway)
		return
	}
	w.Header().Set("Content-Type", "application/json")
	w.Write(body)
}

func (n *node) startPhoneDiagnostics(grant adbGrant, endpoint diagnosticEndpoint) bool {
	n.adbMu.Lock()
	defer n.adbMu.Unlock()
	if n.stopDiagnostics != nil || n.ctx.Err() != nil {
		return false
	}
	ctx, cancel := context.WithCancel(n.ctx)
	n.stopDiagnostics = cancel
	go n.runPhoneDiagnostics(ctx, grant, endpoint)
	return true
}

func (n *node) stopPhoneDiagnostics() {
	n.adbMu.Lock()
	defer n.adbMu.Unlock()
	if n.stopDiagnostics != nil {
		n.stopDiagnostics()
		n.stopDiagnostics = nil
	}
}

func (n *node) runPhoneDiagnostics(ctx context.Context, grant adbGrant, endpoint diagnosticEndpoint) {
	select {
	case <-n.ready:
	case <-ctx.Done():
		return
	}
	for ctx.Err() == nil {
		if _, err := endpoint.call(ctx, [2]byte{}); err == nil {
			peer, err := n.connectPhoneProtocol(ctx, diagnosticsProtocol)
			if err == nil {
				n.servePhoneDiagnostic(ctx, peer, grant, endpoint)
				peer.Close()
			}
		}
		timer := time.NewTimer(time.Second)
		select {
		case <-timer.C:
		case <-ctx.Done():
		}
		timer.Stop()
	}
}

func (n *node) servePhoneDiagnostic(ctx context.Context, peer net.Conn, grant adbGrant, endpoint diagnosticEndpoint) {
	stop := context.AfterFunc(ctx, func() { peer.Close() })
	defer stop()
	peer.SetDeadline(time.Now().Add(5 * time.Second))
	if grant.prove(peer) != nil {
		return
	}
	peer.SetReadDeadline(time.Now().Add(adbStandby + 5*time.Second))
	var command [2]byte
	if _, err := io.ReadFull(peer, command[:]); err != nil {
		return
	}
	peer.SetDeadline(time.Now().Add(diagnosticDeadline(command[0])))
	var payload io.Reader
	var length int64
	if !validDiagnosticRequest(command) {
		limit, supported := devicePayloadLimit(command[0])
		if !supported || command[1] != 0 {
			return
		}
		var valid bool
		length, valid = diagnosticPayloadSize(peer, limit)
		if !valid {
			return
		}
		payload = peer
	}
	body, err := endpoint.exchange(ctx, command, payload, length)
	if err != nil {
		return
	}
	writeDiagnosticResult(peer, body)
}
