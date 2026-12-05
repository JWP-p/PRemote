package main

import (
	"bytes"
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/x509"
	"encoding/binary"
	"encoding/json"
	"errors"
	"io"
	"net"
	"strconv"
	"sync"
	"sync/atomic"
	"time"
)

const (
	adbProtocol      = "premote/adb/1"
	adbAuthorization = "PRemote/Android ADB/1/authorization\x00"
	adbPair          = 1
	adbConnect       = 2
	adbStandby       = time.Minute
)

type adbGrant struct {
	key   *ecdsa.PrivateKey
	proof []byte
}

func decodeADBGrant(raw []byte) (adbGrant, error) {
	var request struct {
		PrivateKey    []byte `json:"privateKey"`
		Authorization []byte `json:"authorization"`
	}
	if len(raw) > 1024 || json.Unmarshal(raw, &request) != nil || len(request.Authorization) < 8 || len(request.Authorization) > 72 {
		return adbGrant{}, errors.New("invalid Android ADB authorization")
	}
	key, err := x509.ParsePKCS8PrivateKey(request.PrivateKey)
	private, ok := key.(*ecdsa.PrivateKey)
	if err != nil || !ok || private.Curve != elliptic.P256() {
		return adbGrant{}, errors.New("invalid Android ADB ephemeral key")
	}
	return adbGrant{key: private, proof: request.Authorization}, nil
}

func parseADBPublicKey(raw []byte) (*ecdsa.PublicKey, error) {
	return ecdsa.ParseUncompressedPublicKey(elliptic.P256(), raw)
}

func writeADBSignature(conn net.Conn, signature []byte) error {
	_, err := conn.Write(append([]byte{byte(len(signature))}, signature...))
	return err
}

func readADBSignature(conn net.Conn) ([]byte, error) {
	var length [1]byte
	if _, err := io.ReadFull(conn, length[:]); err != nil {
		return nil, err
	}
	if length[0] < 8 || length[0] > 72 {
		return nil, errors.New("invalid Android ADB signature length")
	}
	signature := make([]byte, length[0])
	_, err := io.ReadFull(conn, signature)
	return signature, err
}

func verifyADBPhone(conn net.Conn, phone *ecdsa.PublicKey) error {
	var challenge [32]byte
	if _, err := rand.Read(challenge[:]); err != nil {
		return err
	}
	if _, err := conn.Write(challenge[:]); err != nil {
		return err
	}
	var raw [65]byte
	if _, err := io.ReadFull(conn, raw[:]); err != nil {
		return err
	}
	ephemeral, err := parseADBPublicKey(raw[:])
	if err != nil {
		return err
	}
	proof, err := readADBSignature(conn)
	digest := sha256.Sum256(append([]byte(adbAuthorization), raw[:]...))
	if err != nil || !ecdsa.VerifyASN1(phone, digest[:], proof) {
		return errors.New("Android ADB device is not the paired phone")
	}
	signature, err := readADBSignature(conn)
	digest = sha256.Sum256(challenge[:])
	if err != nil || !ecdsa.VerifyASN1(ephemeral, digest[:], signature) {
		return errors.New("invalid Android ADB challenge signature")
	}
	_, err = conn.Write([]byte{1})
	return err
}

func (grant adbGrant) prove(conn net.Conn) error {
	var challenge [32]byte
	if _, err := io.ReadFull(conn, challenge[:]); err != nil {
		return err
	}
	digest := sha256.Sum256(challenge[:])
	signature, err := ecdsa.SignASN1(rand.Reader, grant.key, digest[:])
	if err != nil {
		return err
	}
	raw, err := grant.key.PublicKey.Bytes()
	if err != nil {
		return err
	}
	if _, err := conn.Write(raw); err != nil {
		return err
	}
	if err := writeADBSignature(conn, grant.proof); err != nil {
		return err
	}
	if err := writeADBSignature(conn, signature); err != nil {
		return err
	}
	var response [1]byte
	if _, err := io.ReadFull(conn, response[:]); err != nil {
		return err
	}
	if response[0] != 1 {
		return errors.New("Android ADB authorization declined")
	}
	return nil
}

type adbPhone struct {
	ctx    context.Context
	cancel context.CancelFunc
	grant  adbGrant
	ports  atomic.Uint32
	wake   chan struct{}
	mu     sync.Mutex
	peer   net.Conn
}

func (p *adbPhone) updatePorts(pair, connect int) {
	p.ports.Store(uint32(pair)<<16 | uint32(connect))
	if pair == 0 && connect == 0 {
		p.mu.Lock()
		if p.peer != nil {
			p.peer.Close()
		}
		p.mu.Unlock()
	}
	select {
	case p.wake <- struct{}{}:
	default:
	}
}

func (p *adbPhone) stop() {
	p.cancel()
	p.updatePorts(0, 0)
}

func (p *adbPhone) run(n *node) {
	select {
	case <-n.ready:
	case <-p.ctx.Done():
		return
	}
	for p.ctx.Err() == nil {
		if p.ports.Load() == 0 {
			select {
			case <-p.wake:
			case <-p.ctx.Done():
			}
			continue
		}
		peer, err := n.connectPhoneProtocol(p.ctx, adbProtocol)
		if err == nil {
			p.mu.Lock()
			use := p.ports.Load() != 0 && p.ctx.Err() == nil
			if use {
				p.peer = peer
			}
			p.mu.Unlock()
			if use {
				p.serve(peer)
			}
			peer.Close()
			p.mu.Lock()
			p.peer = nil
			p.mu.Unlock()
		}
		timer := time.NewTimer(2 * time.Second)
		select {
		case <-timer.C:
		case <-p.ctx.Done():
		}
		timer.Stop()
	}
}

func (p *adbPhone) serve(peer net.Conn) {
	peer.SetDeadline(time.Now().Add(5 * time.Second))
	if p.grant.prove(peer) != nil {
		return
	}
	peer.SetDeadline(time.Now().Add(adbStandby + 5*time.Second))
	var command [1]byte
	if _, err := io.ReadFull(peer, command[:]); err != nil {
		return
	}
	ports := p.ports.Load()
	var port uint16
	switch command[0] {
	case adbConnect:
		port = uint16(ports)
	case adbPair:
		port = uint16(ports >> 16)
	default:
		return
	}
	if port == 0 {
		peer.Write([]byte{0})
		return
	}
	ctx, cancel := context.WithTimeout(p.ctx, 4*time.Second)
	defer cancel()
	dialer := net.Dialer{}
	local, err := dialer.DialContext(ctx, "tcp", net.JoinHostPort("127.0.0.1", strconv.Itoa(int(port))))
	if err != nil {
		local, err = dialer.DialContext(ctx, "tcp", net.JoinHostPort("::1", strconv.Itoa(int(port))))
	}
	if err != nil {
		peer.Write([]byte{0})
		return
	}
	defer local.Close()
	if _, err := peer.Write([]byte{1}); err != nil {
		return
	}
	if command[0] == adbConnect && !negotiateWirelessADB(peer, local) {
		return
	}
	peer.SetDeadline(time.Time{})
	local.SetDeadline(time.Time{})
	bridgeADB(peer, local)
}

// Confirm the official ADB Wi-Fi upgrade before proxying any commands.
func negotiateWirelessADB(mac, device net.Conn) bool {
	mac.SetDeadline(time.Now().Add(30 * time.Second))
	var header [24]byte
	if !readADBHeader(mac, header[:], "CNXN") {
		return false
	}
	size := binary.LittleEndian.Uint32(header[12:16])
	if size < 6 || size > 4096 {
		return false
	}
	banner := make([]byte, size)
	if _, err := io.ReadFull(mac, banner); err != nil || !bytes.HasPrefix(banner, []byte("host::")) {
		return false
	}
	device.SetDeadline(time.Now().Add(5 * time.Second))
	if _, err := device.Write(append(header[:], banner...)); err != nil {
		return false
	}
	if !readADBHeader(device, header[:], "STLS") || binary.LittleEndian.Uint32(header[12:16]) != 0 {
		return false
	}
	_, err := mac.Write(header[:])
	return err == nil
}

func readADBHeader(conn net.Conn, header []byte, command string) bool {
	_, err := io.ReadFull(conn, header)
	return err == nil && string(header[:4]) == command &&
		binary.LittleEndian.Uint32(header[20:24]) == ^binary.LittleEndian.Uint32(header[:4])
}

func bridgeADB(first, second net.Conn) {
	finished := make(chan struct{})
	go func() {
		defer close(finished)
		_, _ = io.Copy(first, second)
		first.Close()
		second.Close()
	}()
	_, _ = io.Copy(second, first)
	second.Close()
	first.Close()
	<-finished
}

func (n *node) startADBPhone(grant adbGrant) bool {
	n.adbMu.Lock()
	defer n.adbMu.Unlock()
	if n.adbPhone != nil || n.ctx.Err() != nil {
		return false
	}
	ctx, cancel := context.WithCancel(n.ctx)
	phone := &adbPhone{ctx: ctx, cancel: cancel, grant: grant, wake: make(chan struct{}, 1)}
	n.adbPhone = phone
	go phone.run(n)
	return true
}

func (n *node) setADBPorts(pair, connect int) {
	n.adbMu.Lock()
	defer n.adbMu.Unlock()
	if n.adbPhone != nil {
		n.adbPhone.updatePorts(adbPort(pair), adbPort(connect))
	}
}

func adbPort(port int) int {
	if port < 1024 || port > 65535 || port == 5555 {
		return 0
	}
	return port
}

func (n *node) stopADBPhone() {
	n.adbMu.Lock()
	defer n.adbMu.Unlock()
	if n.adbPhone != nil {
		n.adbPhone.stop()
		n.adbPhone = nil
	}
}
