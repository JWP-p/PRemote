package main

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/subtle"
	"crypto/tls"
	"crypto/x509"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"math/big"
	"net"
	"net/http"
	"net/netip"
	"path/filepath"
	"time"

	"github.com/coder/websocket"
)

const (
	remotePort = 47653
	maxText    = 4096
	maxBinary  = 1_048_576
	protocol   = "premote/tailnet/1"
)

var tailscaleIPv6 = netip.MustParsePrefix("fd7a:115c:a1e0::/48")

type configuration struct {
	Directory  string `json:"directory"`
	NativeHost bool   `json:"nativeHost,omitempty"`
	AndroidADB bool   `json:"androidADB,omitempty"`
	AuthKey    string `json:"authKey,omitempty"`
	Seed       []byte `json:"seed,omitempty"`
	LocalToken []byte `json:"localToken"`
	PhoneToken []byte `json:"phoneToken"`
	Address    string `json:"address,omitempty"`
	PeerKey    string `json:"peerKey,omitempty"`
}

func (c configuration) host() bool { return len(c.Seed) != 0 }

func (c configuration) validate() error {
	if !filepath.IsAbs(c.Directory) || len(c.PhoneToken) != 32 {
		return errors.New("invalid local configuration")
	}
	if (c.NativeHost && (!c.host() || len(c.LocalToken) != 0)) || (!c.NativeHost && len(c.LocalToken) != 32) {
		return errors.New("invalid local configuration")
	}
	if c.AndroidADB && !c.host() {
		return errors.New("invalid Android ADB host configuration")
	}
	if c.host() {
		if len(c.Seed) != ed25519.SeedSize || c.Address != "" || c.PeerKey != "" {
			return errors.New("invalid host configuration")
		}
		return nil
	}
	addr, err := netip.ParseAddrPort(c.Address)
	key, keyErr := hex.DecodeString(c.PeerKey)
	if err != nil || addr.Port() != remotePort || addr.Addr().Zone() != "" ||
		!tailscaleIPv6.Contains(addr.Addr()) || keyErr != nil || len(key) != ed25519.PublicKeySize {
		return errors.New("invalid private destination")
	}
	return nil
}

// The tailnet connection carries the existing PRemote frames. The separate
// pinned TLS identity and PRemote device signatures also authenticate the peer.
func hostTLS(seed []byte) (*tls.Config, error) {
	key := ed25519.NewKeyFromSeed(seed)
	cert := &x509.Certificate{
		SerialNumber: big.NewInt(1),
		NotBefore:    time.Now().Add(-time.Hour),
		NotAfter:     time.Now().AddDate(1, 0, 0),
		KeyUsage:     x509.KeyUsageDigitalSignature,
		ExtKeyUsage:  []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
	}
	der, err := x509.CreateCertificate(rand.Reader, cert, cert, key.Public(), key)
	if err != nil {
		return nil, err
	}
	return &tls.Config{
		MinVersion:             tls.VersionTLS13,
		NextProtos:             []string{protocol},
		SessionTicketsDisabled: true,
		Certificates:           []tls.Certificate{{Certificate: [][]byte{der}, PrivateKey: key}},
	}, nil
}

func phoneTLS(pinned []byte) *tls.Config {
	return phoneTLSProtocol(pinned, protocol)
}

func phoneTLSProtocol(pinned []byte, application string) *tls.Config {
	return &tls.Config{
		MinVersion: tls.VersionTLS13,
		NextProtos: []string{application},
		// The invitation pins an Ed25519 key rather than a public CA or hostname.
		InsecureSkipVerify: true,
		VerifyConnection: func(state tls.ConnectionState) error {
			if state.NegotiatedProtocol == application && len(state.PeerCertificates) == 1 {
				key, ok := state.PeerCertificates[0].PublicKey.(ed25519.PublicKey)
				if ok && subtle.ConstantTimeCompare(key, pinned) == 1 {
					return nil
				}
			}
			return errors.New("unexpected Mac transport identity")
		},
	}
}

func authenticate(ctx context.Context, conn *tls.Conn, token []byte, host bool) error {
	return authenticateProtocol(ctx, conn, token, host, protocol)
}

func authenticateProtocol(ctx context.Context, conn *tls.Conn, token []byte, host bool, application string) error {
	if err := conn.HandshakeContext(ctx); err != nil {
		return err
	}
	if conn.ConnectionState().NegotiatedProtocol != application {
		return errors.New("unexpected application protocol")
	}
	if deadline, ok := ctx.Deadline(); ok {
		if err := conn.SetDeadline(deadline); err != nil {
			return err
		}
		defer conn.SetDeadline(time.Time{})
	}
	if host {
		var supplied [32]byte
		if _, err := io.ReadFull(conn, supplied[:]); err != nil {
			return err
		}
		if subtle.ConstantTimeCompare(token, supplied[:]) != 1 {
			return errors.New("invalid phone token")
		}
		_, err := conn.Write([]byte{1})
		return err
	}
	if _, err := conn.Write(token); err != nil {
		return err
	}
	var accepted [1]byte
	if _, err := io.ReadFull(conn, accepted[:]); err != nil {
		return err
	}
	if accepted[0] != 1 {
		return errors.New("Mac rejected phone token")
	}
	return nil
}

type frame struct {
	typeID websocket.MessageType
	data   []byte
}

func validFrame(f frame) bool {
	if f.typeID == websocket.MessageBinary {
		return len(f.data) > 0 && len(f.data) <= maxBinary
	}
	if f.typeID != websocket.MessageText || len(f.data) == 0 || len(f.data) > maxText {
		return false
	}
	decoder := json.NewDecoder(bytes.NewReader(f.data))
	if start, err := decoder.Token(); err != nil || start != json.Delim('{') {
		return false
	}
	seenHello := false
	for decoder.More() {
		key, err := decoder.Token()
		if err != nil {
			return false
		}
		var value json.RawMessage
		if decoder.Decode(&value) != nil {
			return false
		}
		if key == "op" {
			var op string
			if seenHello || json.Unmarshal(value, &op) != nil || op != "hello" {
				return false
			}
			seenHello = true
		}
	}
	if end, err := decoder.Token(); err != nil || end != json.Delim('}') {
		return false
	}
	_, err := decoder.Token()
	return seenHello && errors.Is(err, io.EOF)
}

func writeFrame(conn net.Conn, f frame) error {
	var header [5]byte
	if f.typeID == websocket.MessageBinary {
		header[0] = 1
	}
	binary.BigEndian.PutUint32(header[1:], uint32(len(f.data)))
	if _, err := conn.Write(header[:]); err != nil {
		return err
	}
	_, err := conn.Write(f.data)
	return err
}

func readFrame(conn net.Conn) (frame, error) {
	var header [5]byte
	if _, err := io.ReadFull(conn, header[:]); err != nil {
		return frame{}, err
	}
	size := binary.BigEndian.Uint32(header[1:])
	kind, limit := websocket.MessageText, uint32(maxText)
	if header[0] == 1 {
		kind, limit = websocket.MessageBinary, maxBinary
	}
	if header[0] > 1 || size == 0 || size > limit {
		return frame{}, errors.New("invalid frame header")
	}
	f := frame{typeID: kind, data: make([]byte, size)}
	if _, err := io.ReadFull(conn, f.data); err != nil {
		return frame{}, err
	}
	if !validFrame(f) {
		return frame{}, errors.New("invalid peer frame")
	}
	return f, nil
}

func readLocal(ctx context.Context, cancel context.CancelFunc, socket *websocket.Conn) <-chan frame {
	messages := make(chan frame)
	go func() {
		defer cancel()
		defer close(messages)
		for {
			kind, data, err := socket.Read(ctx)
			if err != nil {
				return
			}
			f := frame{typeID: kind, data: data}
			if !validFrame(f) {
				return
			}
			select {
			case messages <- f:
			case <-ctx.Done():
				return
			}
		}
	}()
	return messages
}

func exchange(ctx context.Context, socket *websocket.Conn, peer net.Conn, messages <-chan frame) {
	defer peer.Close()
	go func() {
		defer peer.Close()
		for f := range messages {
			if writeFrame(peer, f) != nil {
				return
			}
		}
	}()
	for {
		f, err := readFrame(peer)
		if err != nil || socket.Write(ctx, f.typeID, f.data) != nil {
			return
		}
	}
}

func (n *node) localSession(w http.ResponseWriter, r *http.Request) {
	localToken := "Bearer " + n.localToken
	if r.URL.Path != "/premote" || r.URL.RawQuery != "" ||
		subtle.ConstantTimeCompare([]byte(r.Header.Get("Authorization")), []byte(localToken)) != 1 {
		http.Error(w, "Forbidden", http.StatusForbidden)
		return
	}
	if !n.localActive.CompareAndSwap(false, true) {
		http.Error(w, "Busy", http.StatusServiceUnavailable)
		return
	}
	defer n.localActive.Store(false)
	socket, err := websocket.Accept(w, r, &websocket.AcceptOptions{CompressionMode: websocket.CompressionDisabled})
	if err != nil {
		return
	}
	defer socket.CloseNow()
	socket.SetReadLimit(maxBinary)
	ctx, cancel := context.WithCancel(n.ctx)
	defer cancel()
	messages := readLocal(ctx, cancel, socket)
	select {
	case <-n.ready:
	case <-ctx.Done():
		return
	}
	var peer net.Conn
	if n.config.host() {
		if socket.Write(ctx, websocket.MessageText, []byte(`{"op":"peer","online":false}`)) != nil {
			return
		}
		select {
		case peer = <-n.incoming:
		case <-ctx.Done():
			return
		}
		if socket.Write(ctx, websocket.MessageText, []byte(`{"op":"peer","online":true}`)) != nil {
			peer.Close()
			return
		}
	} else {
		peer, err = n.connectPhone(ctx)
		if err != nil {
			return
		}
	}
	exchange(ctx, socket, peer, messages)
}
