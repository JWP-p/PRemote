package main

import (
	"bytes"
	"context"
	"crypto/ecdsa"
	"crypto/tls"
	"errors"
	"io"
	"net"
	"net/http"
	"sync"
	"time"

	"app.premote/tailnet/internal/controlipc"
)

const adbControlSocket = "android-adb.sock"

type adbLease struct {
	peer     net.Conn
	listener *net.TCPListener
	cancel   context.CancelFunc
}

type adbHost struct {
	ctx        context.Context
	http       *http.Server
	mu         sync.Mutex
	identity   []byte
	phone      *ecdsa.PublicKey
	waiting    net.Conn
	diagnostic net.Conn
	diagnosing net.Conn
	active     *adbLease
}

func startADBHost(ctx context.Context, directory string) (*adbHost, error) {
	listener, err := controlipc.Listen(directory)
	if err != nil {
		return nil, err
	}

	host := &adbHost{ctx: ctx}
	handler := http.NewServeMux()
	handler.HandleFunc("GET /status", func(w http.ResponseWriter, _ *http.Request) {
		io.WriteString(w, host.status()+"\n")
	})
	handler.HandleFunc("GET /cellular/status", host.diagnosticStatus)
	handler.HandleFunc("GET /cellular/{kind}", host.diagnosticHandler)
	handler.HandleFunc("GET /cellular/{kind}/{app}", host.diagnosticHandler)
	handler.HandleFunc("/phone/", host.deviceTools)
	handler.HandleFunc("POST /pair", host.openHandler(adbPair))
	handler.HandleFunc("POST /connect", host.openHandler(adbConnect))
	handler.HandleFunc("POST /disconnect", func(w http.ResponseWriter, _ *http.Request) {
		host.mu.Lock()
		host.closeLease(host.active)
		host.mu.Unlock()
		w.WriteHeader(http.StatusNoContent)
	})
	host.http = &http.Server{
		Handler: handler, ReadHeaderTimeout: 3 * time.Second, WriteTimeout: 10 * time.Second,
	}
	go host.http.Serve(listener)
	return host, nil
}

func (h *adbHost) close() {
	h.setPhone(nil)
	h.http.Close()
}

func (h *adbHost) setPhone(raw []byte) error {
	var phone *ecdsa.PublicKey
	if len(raw) != 0 {
		var err error
		phone, err = parseADBPublicKey(raw)
		if err != nil {
			return err
		}
	}
	h.mu.Lock()
	defer h.mu.Unlock()
	if bytes.Equal(raw, h.identity) {
		return nil
	}
	if h.waiting != nil {
		h.waiting.Close()
		h.waiting = nil
	}
	for _, peer := range []net.Conn{h.diagnostic, h.diagnosing} {
		if peer != nil {
			peer.Close()
		}
	}
	h.diagnostic, h.diagnosing = nil, nil
	h.closeLease(h.active)
	h.identity = bytes.Clone(raw)
	h.phone = phone
	return nil
}

func (h *adbHost) accept(ctx context.Context, peer *tls.Conn, token []byte, protocol string) bool {
	h.mu.Lock()
	phone := h.phone
	h.mu.Unlock()
	if phone == nil || authenticateProtocol(ctx, peer, token, true, protocol) != nil {
		return false
	}
	peer.SetDeadline(time.Now().Add(5 * time.Second))
	if verifyADBPhone(peer, phone) != nil {
		return false
	}
	peer.SetDeadline(time.Time{})
	h.mu.Lock()
	defer h.mu.Unlock()
	if h.phone != phone || h.ctx.Err() != nil {
		return false
	}
	waiting := &h.waiting
	if protocol == diagnosticsProtocol {
		waiting = &h.diagnostic
	}
	if *waiting != nil {
		(*waiting).Close()
	}
	*waiting = peer
	time.AfterFunc(adbStandby, func() {
		h.mu.Lock()
		defer h.mu.Unlock()
		if *waiting == peer {
			*waiting = nil
			peer.Close()
		}
	})
	return true
}

func (h *adbHost) status() string {
	h.mu.Lock()
	defer h.mu.Unlock()
	switch {
	case h.phone == nil:
		return "unpaired"
	case h.active != nil:
		return "in use"
	case h.waiting != nil:
		return "ready"
	default:
		return "waiting for Android wireless debugging"
	}
}

func (h *adbHost) openHandler(mode byte) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if r.URL.RawQuery != "" || r.ContentLength != 0 {
			http.Error(w, "Unexpected Android ADB request parameters", http.StatusBadRequest)
			return
		}
		address, err := h.open(mode)
		if err != nil {
			http.Error(w, err.Error(), http.StatusConflict)
			return
		}
		io.WriteString(w, address+"\n")
	}
}

// Protects the only active ADB connection with the same lock as pairing revocation.
func (h *adbHost) closeLease(lease *adbLease) {
	if lease == nil || h.active != lease {
		return
	}
	h.active = nil
	if lease.listener != nil {
		lease.listener.Close()
	}
	lease.peer.Close()
	lease.cancel()
}

func (h *adbHost) finish(lease *adbLease) {
	h.mu.Lock()
	h.closeLease(lease)
	h.mu.Unlock()
}

func (h *adbHost) open(mode byte) (string, error) {
	h.mu.Lock()
	if h.active != nil {
		h.mu.Unlock()
		return "", errors.New("Android ADB session already active")
	}
	if h.waiting == nil || h.ctx.Err() != nil {
		h.mu.Unlock()
		return "", errors.New("Android ADB is not ready. Enable wireless debugging and open PRemote on the paired phone.")
	}
	duration := 30 * time.Minute
	if mode == adbPair {
		duration = 2 * time.Minute
	}
	ctx, cancel := context.WithTimeout(h.ctx, duration)
	lease := &adbLease{peer: h.waiting, cancel: cancel}
	h.waiting = nil
	h.active = lease
	h.mu.Unlock()
	context.AfterFunc(ctx, func() { h.finish(lease) })

	address, err := h.startRelay(lease, mode)
	if err != nil {
		h.finish(lease)
	}
	return address, err
}

func (h *adbHost) startRelay(lease *adbLease, mode byte) (string, error) {
	peer := lease.peer
	peer.SetDeadline(time.Now().Add(6 * time.Second))
	if _, err := peer.Write([]byte{mode}); err != nil {
		return "", errors.New("Android ADB connection expired. Try again when it is ready.")
	}
	var reply [1]byte
	if _, err := io.ReadFull(peer, reply[:]); err != nil || reply[0] != 1 {
		if mode == adbPair {
			return "", errors.New("Open Pair device with pairing code in Android wireless debugging, then try again.")
		}
		return "", errors.New("Android did not provide a local wireless debugging connection.")
	}
	peer.SetDeadline(time.Time{})
	listener, err := net.ListenTCP("tcp4", &net.TCPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		return "", err
	}
	listener.SetDeadline(time.Now().Add(30 * time.Second))
	h.mu.Lock()
	if h.active != lease {
		h.mu.Unlock()
		listener.Close()
		return "", errors.New("Android ADB session revoked")
	}
	lease.listener = listener
	h.mu.Unlock()
	go func() {
		defer h.finish(lease)
		client, err := listener.AcceptTCP()
		listener.Close()
		if err == nil {
			bridgeADB(client, peer)
		}
	}()
	return listener.Addr().String(), nil
}
