package main

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/tls"
	"encoding/hex"
	"fmt"
	"net"
	"net/http"
	"net/http/httptest"
	"net/netip"
	"os"
	"sync/atomic"
	"testing"
	"time"

	"github.com/coder/websocket"
	"tailscale.com/net/netns"
	"tailscale.com/tailcfg"
	"tailscale.com/tstest/integration/testcontrol"
	"tailscale.com/types/logger"
)

func TestPinnedTransportAndPhoneToken(t *testing.T) {
	seed := bytes.Repeat([]byte{3}, 32)
	key := ed25519.NewKeyFromSeed(seed).Public().(ed25519.PublicKey)
	credential, err := hostTLS(seed)
	if err != nil {
		t.Fatal(err)
	}
	for _, c := range []struct {
		name     string
		key      ed25519.PublicKey
		token    []byte
		accepted bool
	}{
		{"both match", key, seed, true},
		{"wrong Mac key", ed25519.NewKeyFromSeed(make([]byte, 32)).Public().(ed25519.PublicKey), seed, false},
		{"wrong phone token", key, make([]byte, 32), false},
	} {
		t.Run(c.name, func(t *testing.T) {
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()
			host, phone := net.Pipe()
			defer phone.Close()
			server := make(chan error, 1)
			go func() {
				defer host.Close()
				server <- authenticate(ctx, tls.Server(host, credential), seed, true)
			}()
			result := authenticate(ctx, tls.Client(phone, phoneTLS(c.key)), c.token, false)
			if (result == nil) != c.accepted || (<-server == nil) != c.accepted {
				t.Fatal("both ends must accept exactly the pinned key and token")
			}
		})
	}
}

func TestEmbeddedPairReconnectsWithoutEnrollingAgain(t *testing.T) {
	t.Run("loopback host", func(t *testing.T) { testEmbeddedPairReconnect(t, false) })
	t.Run("native host", func(t *testing.T) { testEmbeddedPairReconnect(t, true) })
}

func testEmbeddedPairReconnect(t *testing.T, nativeHost bool) {
	netns.SetEnabled(false)
	t.Cleanup(func() { netns.SetEnabled(true) })
	var relayRequests atomic.Int32
	relay := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		relayRequests.Add(1)
		http.Error(w, "No relay traffic permitted", http.StatusForbidden)
	}))
	t.Cleanup(relay.Close)
	control := &testcontrol.Server{
		Logf:             logger.Discard,
		AllNodesSameUser: true,
		PeerRelayGrants:  true,
		MagicDNSDomain:   "premote-test.ts.net",
		DERPMap: &tailcfg.DERPMap{OmitDefaultRegions: true, Regions: map[tailcfg.DERPRegionID]*tailcfg.DERPRegion{
			900: {RegionID: 900, RegionCode: "disabled", Nodes: []*tailcfg.DERPNode{{
				Name: "candidate", RegionID: 900, HostName: "localhost", IPv4: "127.0.0.1", IPv6: "none", STUNPort: -1,
				DERPPort: relay.Listener.Addr().(*net.TCPAddr).Port, InsecureForTests: true,
			}}},
		}},
	}
	control.HTTPTestServer = httptest.NewUnstartedServer(control)
	control.HTTPTestServer.Start()
	t.Cleanup(control.HTTPTestServer.Close)
	start := func(config configuration) (*node, func()) {
		t.Helper()
		n, err := newNode(config, control.HTTPTestServer.URL)
		if err != nil {
			t.Fatal(err)
		}
		done := make(chan struct{})
		go n.run(func() { close(done) })
		stop := func() { n.cancel(); <-done }
		t.Cleanup(stop)
		select {
		case <-n.ready:
			return n, stop
		case <-time.After(18 * time.Second):
			t.Fatalf("embedded node did not join: %s", n.status.Load().Phase)
			return nil, nil
		}
	}

	connect := func(ctx context.Context, node *node) *websocket.Conn {
		t.Helper()
		socket, _, err := websocket.Dial(ctx, fmt.Sprintf("ws://127.0.0.1:%d/premote", node.port), &websocket.DialOptions{
			HTTPHeader: http.Header{"Authorization": {"Bearer " + node.localToken}},
		})
		if err != nil {
			t.Fatal(err)
		}
		socket.SetReadLimit(maxBinary)
		return socket
	}
	checkSession := func(mac, phone *node) {
		t.Helper()
		ctx, cancel := context.WithTimeout(context.Background(), 18*time.Second)
		defer cancel()
		var readHost func(context.Context) (websocket.MessageType, []byte, error)
		var writeHost func(context.Context, websocket.MessageType, []byte) error
		if nativeHost {
			if mac.port != 0 || !mac.openStream() {
				t.Fatal("native host must have only its private listener")
			}
			defer mac.closeStream()
			stream := mac.activeStream()
			readHost = func(ctx context.Context) (websocket.MessageType, []byte, error) {
				select {
				case f := <-stream.read:
					return f.typeID, f.data, nil
				case <-ctx.Done():
					return 0, nil, ctx.Err()
				}
			}
			writeHost = func(ctx context.Context, kind websocket.MessageType, body []byte) error {
				select {
				case stream.sent <- frame{typeID: kind, data: body}:
					return nil
				case <-ctx.Done():
					return ctx.Err()
				}
			}
		} else {
			mc := connect(ctx, mac)
			defer mc.CloseNow()
			readHost, writeHost = mc.Read, mc.Write
			if _, data, err := readHost(ctx); err != nil || !bytes.Contains(data, []byte(`"online":false`)) {
				t.Fatalf("host waiting state: %v", err)
			}
		}
		pc := connect(ctx, phone)
		defer pc.CloseNow()
		if _, data, err := readHost(ctx); err != nil || !bytes.Contains(data, []byte(`"online":true`)) {
			t.Fatalf("host did not authenticate phone: %v", err)
		}
		picture := bytes.Repeat([]byte{0x42}, 150_000)
		if err := writeHost(ctx, websocket.MessageBinary, picture); err != nil {
			t.Fatal(err)
		}
		if op, got, err := pc.Read(ctx); err != nil || op != websocket.MessageBinary || !bytes.Equal(got, picture) {
			t.Fatalf("could not receive picture frame over the embedded tailnet: %v", err)
		}
		greeting := []byte(`{"op":"hello","nonce":"test"}`)
		if err := pc.Write(ctx, websocket.MessageText, greeting); err != nil {
			t.Fatal(err)
		}
		if op, got, err := readHost(ctx); err != nil || op != websocket.MessageText || !bytes.Equal(got, greeting) {
			t.Fatalf("could not receive phone identity frame over the embedded tailnet: %v", err)
		}
		address := netip.MustParseAddrPort(mac.status.Load().Address).Addr()
		state, err := phone.client.Status(ctx)
		if err != nil {
			t.Fatal(err)
		}
		for _, peer := range state.Peer {
			for _, ip := range peer.TailscaleIPs {
				if ip == address && peer.CurAddr != "" && peer.PeerRelay == "" {
					return
				}
			}
		}
		t.Fatal("the session must use an active direct route")
	}

	seed, token := bytes.Repeat([]byte{6}, 32), bytes.Repeat([]byte{8}, 32)
	macConfig := configuration{Directory: t.TempDir(), Seed: seed, LocalToken: seed, PhoneToken: token}
	// Both the WebSocket host and Windows' native stream host expose phone
	// tools. Keep the Unix test control path within Darwin's sun_path limit.
	short, err := os.MkdirTemp("/tmp", "premote-adb-test.")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.RemoveAll(short) })
	macConfig.Directory = short
	macConfig.AndroidADB = true
	if nativeHost {
		macConfig.NativeHost = true
		macConfig.LocalToken = nil
	}
	mac, stopMac := start(macConfig)
	macAddress := mac.status.Load().Address
	phoneConfig := configuration{Directory: t.TempDir(), Address: macAddress, LocalToken: token, PhoneToken: token,
		PeerKey: hex.EncodeToString(ed25519.NewKeyFromSeed(seed).Public().(ed25519.PublicKey))}
	phone, stopPhone := start(phoneConfig)
	phoneAddress := phone.status.Load().Address
	checkSession(mac, phone)
	stopPhone()
	stopMac()
	mac, _ = start(macConfig)
	phone, _ = start(phoneConfig)
	if mac.status.Load().Address != macAddress || phone.status.Load().Address != phoneAddress {
		t.Fatal("the saved private network identities changed after restarting")
	}
	checkSession(mac, phone)
	if macConfig.AndroidADB {
		checkADBThroughTailnet(t, mac, phone)
		checkSession(mac, phone)
	}
	if n := relayRequests.Load(); n != 0 {
		t.Fatalf("attempted to use a data relay %d times", n)
	}
}
