package main

import (
	"context"
	"crypto/tls"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"net"
	"net/http"
	"net/netip"
	"os"
	"runtime"
	"sync"
	"sync/atomic"
	"time"

	"tailscale.com/client/local"
	"tailscale.com/envknob"
	"tailscale.com/net/netns"
	"tailscale.com/tsnet"
	"tailscale.com/types/logger"
)

const controlURL = "https://controlplane.tailscale.com"

type nodeStatus struct {
	Phase    string `json:"phase"`
	Address  string `json:"address,omitempty"`
	LoginURL string `json:"loginURL,omitempty"`
}

type node struct {
	config          configuration
	server          *tsnet.Server
	localHTTP       *http.Server
	port            int
	ctx             context.Context
	cancel          context.CancelFunc
	status          atomic.Pointer[nodeStatus]
	localActive     atomic.Bool
	localToken      string
	ready           chan struct{}
	incoming        chan net.Conn
	client          *local.Client
	streamMu        sync.Mutex
	stream          *hostStream
	adbHost         *adbHost
	adbMu           sync.Mutex
	adbPhone        *adbPhone
	stopDiagnostics context.CancelFunc
}

func init() {
	envknob.SetNoLogsNoSupport()
	if runtime.GOOS == "darwin" || runtime.GOOS == "ios" {
		// The embedded node has no system tunnel to route around. Let the OS
		// choose the interface for each direct UDP path.
		netns.SetDisableBindConnToInterface(logger.Discard, true)
	}
}

func newNode(config configuration, control string) (*node, error) {
	if err := config.validate(); err != nil {
		return nil, err
	}
	if err := os.MkdirAll(config.Directory, 0700); err != nil {
		return nil, err
	}
	name := "premote-phone"
	if config.host() {
		switch runtime.GOOS {
		case "windows":
			name = "premote-windows"
		default:
			name = "premote-mac"
		}
	} else if runtime.GOOS == "ios" {
		name = "premote-ios"
	}
	ctx, cancel := context.WithCancel(context.Background())
	n := &node{
		config: config,
		server: &tsnet.Server{
			Dir:        config.Directory,
			Hostname:   name,
			AuthKey:    config.AuthKey,
			ControlURL: control,
			UserLogf:   logger.Discard,
		},
		ctx:        ctx,
		cancel:     cancel,
		localToken: base64.StdEncoding.EncodeToString(config.LocalToken),
		ready:      make(chan struct{}),
		incoming:   make(chan net.Conn),
	}
	if runtime.GOOS == "darwin" || runtime.GOOS == "ios" {
		// PRemote runs in userspace. Use system routing for the control server.
		n.server.SystemDial = (&net.Dialer{}).DialContext
	}
	n.status.Store(&nodeStatus{Phase: "starting"})
	if !config.NativeHost {
		listener, err := net.Listen("tcp4", "127.0.0.1:0")
		if err != nil {
			cancel()
			return nil, err
		}
		n.port = listener.Addr().(*net.TCPAddr).Port
		n.localHTTP = &http.Server{Handler: http.HandlerFunc(n.localSession), ReadHeaderTimeout: 4 * time.Second}
		go n.localHTTP.Serve(listener)
	}
	if config.AndroidADB {
		host, err := startADBHost(ctx, config.Directory)
		if err != nil {
			if n.localHTTP != nil {
				n.localHTTP.Close()
			}
			cancel()
			return nil, err
		}
		n.adbHost = host
	}
	return n, nil
}

func (n *node) run(release func()) {
	defer release()
	defer n.server.Close()
	if n.localHTTP != nil {
		defer n.localHTTP.Close()
	}
	if n.adbHost != nil {
		defer n.adbHost.close()
	}
	defer n.stopADBPhone()
	defer n.stopPhoneDiagnostics()
	defer n.cancel()
	if err := n.join(); err != nil && n.ctx.Err() == nil {
		n.status.Store(&nodeStatus{Phase: "error"})
		// Keep the handle available long enough for the app to read the error.
		<-n.ctx.Done()
	}
}

func (n *node) join() error {
	client, err := n.server.LocalClient()
	if err != nil {
		return err
	}
	n.client = client
	ticker := time.NewTicker(600 * time.Millisecond)
	defer ticker.Stop()
	for {
		ctx, cancel := context.WithTimeout(n.ctx, 3*time.Second)
		status, err := client.StatusWithoutPeers(ctx)
		cancel()
		if err == nil {
			switch status.BackendState {
			case "NeedsLogin":
				n.status.Store(&nodeStatus{Phase: "login", LoginURL: status.AuthURL})
			case "NeedsMachineAuth":
				n.status.Store(&nodeStatus{Phase: "approval"})
			case "Running":
				for _, ip := range status.TailscaleIPs {
					if tailscaleIPv6.Contains(ip) {
						return n.serve(ip)
					}
				}
			}
		}
		select {
		case <-n.ctx.Done():
			return n.ctx.Err()
		case <-ticker.C:
		}
	}
}

func (n *node) serve(ip netip.Addr) error {
	address := netip.AddrPortFrom(ip, remotePort).String()
	if !n.config.host() {
		n.status.Store(&nodeStatus{Phase: "ready", Address: address})
		close(n.ready)
		<-n.ctx.Done()
		return n.ctx.Err()
	}
	credential, err := hostTLS(n.config.Seed)
	if err != nil {
		return err
	}
	if n.adbHost != nil {
		credential.NextProtos = append(credential.NextProtos, adbProtocol, diagnosticsProtocol)
	}
	listener, err := n.server.Listen("tcp", address)
	if err != nil {
		return err
	}
	defer listener.Close()
	stop := context.AfterFunc(n.ctx, func() { listener.Close() })
	defer stop()
	n.status.Store(&nodeStatus{Phase: "ready", Address: address})
	close(n.ready)
	limit := make(chan struct{}, 8)
	for {
		select {
		case limit <- struct{}{}:
		case <-n.ctx.Done():
			return n.ctx.Err()
		}
		peer, err := listener.Accept()
		if err != nil {
			return err
		}
		go func() {
			defer func() { <-limit }()
			n.acceptPeer(peer, credential)
		}()
	}
}

func (n *node) acceptPeer(conn net.Conn, credential *tls.Config) {
	ctx, cancel := context.WithTimeout(n.ctx, 5*time.Second)
	defer cancel()
	peer := tls.Server(conn, credential)
	if peer.HandshakeContext(ctx) != nil {
		peer.Close()
		return
	}
	application := peer.ConnectionState().NegotiatedProtocol
	if application == adbProtocol || application == diagnosticsProtocol {
		if n.adbHost == nil || !n.adbHost.accept(ctx, peer, n.config.PhoneToken, application) {
			peer.Close()
		}
		return
	}
	if authenticate(ctx, peer, n.config.PhoneToken, true) == nil {
		select {
		case n.incoming <- peer:
			return
		case <-ctx.Done():
		}
	}
	peer.Close()
}

func (n *node) connectPhone(parent context.Context) (net.Conn, error) {
	return n.connectPhoneProtocol(parent, protocol)
}

func (n *node) connectPhoneProtocol(parent context.Context, application string) (net.Conn, error) {
	ctx, cancel := context.WithTimeout(parent, 12*time.Second)
	defer cancel()
	address := netip.MustParseAddrPort(n.config.Address).Addr()
	status, err := n.client.Status(ctx)
	if err != nil {
		return nil, err
	}
	for _, peer := range status.Peer {
		for _, ip := range peer.TailscaleIPs {
			if ip == address {
				return n.dialKnownPeer(ctx, application)
			}
		}
	}
	return nil, errors.New("host is not visible in this private network")
}

func (n *node) dialKnownPeer(ctx context.Context, application string) (net.Conn, error) {
	conn, err := n.server.Dial(ctx, "tcp", n.config.Address)
	if err != nil {
		return nil, err
	}
	key, _ := hex.DecodeString(n.config.PeerKey)
	peer := tls.Client(conn, phoneTLSProtocol(key, application))
	if err := authenticateProtocol(ctx, peer, n.config.PhoneToken, false, application); err != nil {
		peer.Close()
		return nil, err
	}
	return peer, nil
}
