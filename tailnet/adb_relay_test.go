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
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"testing"
	"time"
)

func testADBGrant(t *testing.T, signer *ecdsa.PrivateKey) adbGrant {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	raw, err := key.PublicKey.Bytes()
	if err != nil {
		t.Fatal(err)
	}
	message := sha256.Sum256(append([]byte(adbAuthorization), raw...))
	proof, err := ecdsa.SignASN1(rand.Reader, signer, message[:])
	if err != nil {
		t.Fatal(err)
	}
	private, err := x509.MarshalPKCS8PrivateKey(key)
	if err != nil {
		t.Fatal(err)
	}
	config, err := json.Marshal(map[string][]byte{"privateKey": private, "authorization": proof})
	if err != nil {
		t.Fatal(err)
	}
	grant, err := decodeADBGrant(config)
	if err != nil {
		t.Fatal(err)
	}
	return grant
}

func TestADBRejectsUnpairedPhone(t *testing.T) {
	paired, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	stranger, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	grant := testADBGrant(t, stranger)
	first, second := net.Pipe()
	defer first.Close()
	defer second.Close()
	first.SetDeadline(time.Now().Add(2 * time.Second))
	second.SetDeadline(time.Now().Add(2 * time.Second))
	authenticated := make(chan error, 1)
	go func() {
		defer second.Close()
		authenticated <- verifyADBPhone(second, &paired.PublicKey)
	}()
	if grant.prove(first) == nil {
		t.Fatal("an unpaired phone proved a debug identity")
	}
	if err := <-authenticated; err == nil {
		t.Fatal("the Mac accepted an unpaired phone")
	}
}

func fakeADBHeader(command string, length uint32) []byte {
	header := make([]byte, 24)
	copy(header, command)
	binary.LittleEndian.PutUint32(header[12:16], length)
	binary.LittleEndian.PutUint32(header[20:24], ^binary.LittleEndian.Uint32(header[:4]))
	return header
}

func TestADBRefusesLegacyListener(t *testing.T) {
	adb, client := net.Pipe()
	defer client.Close()
	server, phone := net.Pipe()
	defer server.Close()
	rejected := make(chan bool, 1)
	go func() {
		defer adb.Close()
		defer phone.Close()
		rejected <- !negotiateWirelessADB(adb, phone)
	}()
	go func() {
		request := make([]byte, 30)
		io.ReadFull(server, request)
		server.Write(fakeADBHeader("AUTH", 0))
	}()
	if _, err := client.Write(append(fakeADBHeader("CNXN", 6), []byte("host::")...)); err != nil {
		t.Fatal(err)
	}
	if !<-rejected {
		t.Fatal("the relay must refuse a legacy non-TLS ADB listener")
	}
}

func checkADBThroughTailnet(t *testing.T, mac, phone *node) {
	t.Helper()
	if mac.adbHost == nil {
		t.Fatal("missing local Android ADB socket")
	}
	path := filepath.Join(mac.config.Directory, adbControlSocket)
	info, err := os.Stat(path)
	if err != nil || info.Mode().Perm() != 0600 {
		t.Fatalf("ADB socket must be owner only: %v", err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	transport := &http.Transport{DialContext: func(ctx context.Context, _, _ string) (net.Conn, error) {
		return (&net.Dialer{}).DialContext(ctx, "unix", path)
	}}
	defer transport.CloseIdleConnections()
	client := &http.Client{Transport: transport}
	request := func(method, endpoint string, status int) string {
		t.Helper()
		req, err := http.NewRequestWithContext(ctx, method, "http://localhost/"+endpoint, nil)
		if err != nil {
			t.Fatal(err)
		}
		response, err := client.Do(req)
		if err != nil {
			t.Fatal(err)
		}
		defer response.Body.Close()
		body, err := io.ReadAll(response.Body)
		if err != nil || response.StatusCode != status {
			t.Fatalf("unexpected %s result: %d %s %v", endpoint, response.StatusCode, body, err)
		}
		return string(bytes.TrimSpace(body))
	}

	request("POST", "connect", 409)
	identity, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	identityBytes, err := identity.PublicKey.Bytes()
	if err != nil || mac.adbHost.setPhone(identityBytes) != nil {
		t.Fatal("could not use paired phone identity")
	}
	device, err := net.ListenTCP("tcp4", &net.TCPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer device.Close()
	device.SetDeadline(time.Now().Add(20 * time.Second))
	if !phone.startADBPhone(testADBGrant(t, identity)) {
		t.Fatal("could not start phone debugging relay")
	}
	defer phone.stopADBPhone()
	pairing, err := net.ListenTCP("tcp4", &net.TCPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer pairing.Close()
	pairing.SetDeadline(time.Now().Add(20 * time.Second))
	phone.setADBPorts(pairing.Addr().(*net.TCPAddr).Port, device.Addr().(*net.TCPAddr).Port)
	waitReady := func() {
		t.Helper()
		for request("GET", "status", 200) != "ready" {
			if ctx.Err() != nil {
				t.Fatal("the authorized phone did not reach Mac through Tailnet")
			}
			time.Sleep(50 * time.Millisecond)
		}
	}
	waitReady()

	// The Mac receives a local address even though both Android listeners are
	// private to the phone side of the connection.
	pairDone := make(chan error, 1)
	go func() {
		conn, err := pairing.AcceptTCP()
		if err == nil {
			defer conn.Close()
			conn.SetDeadline(time.Now().Add(8 * time.Second))
			greeting := make([]byte, 4)
			if _, err = io.ReadFull(conn, greeting); err == nil {
				_, err = conn.Write(greeting)
			}
		}
		pairDone <- err
	}()
	pairAddress := request("POST", "pair", 200)
	pairClient, err := (&net.Dialer{}).DialContext(ctx, "tcp", pairAddress)
	if err != nil {
		t.Fatal(err)
	}
	defer pairClient.Close()
	pairClient.SetDeadline(time.Now().Add(8 * time.Second))
	if _, err := pairClient.Write([]byte("pair")); err != nil {
		t.Fatal(err)
	}
	pairReply := make([]byte, 4)
	if _, err := io.ReadFull(pairClient, pairReply); err != nil || string(pairReply) != "pair" {
		t.Fatalf("pairing did not pass through Tailnet: %v", err)
	}
	pairClient.Close()
	if err := <-pairDone; err != nil {
		t.Fatal(err)
	}
	waitReady()

	finished := make(chan error, 1)
	go func() {
		conn, err := device.AcceptTCP()
		if err != nil {
			finished <- err
			return
		}
		defer conn.Close()
		conn.SetDeadline(time.Now().Add(8 * time.Second))
		request := make([]byte, 30)
		if _, err := io.ReadFull(conn, request); err != nil || string(request[24:]) != "host::" {
			finished <- fmt.Errorf("invalid ADB hello: %v", err)
			return
		}
		if _, err := conn.Write(fakeADBHeader("STLS", 0)); err != nil {
			finished <- err
			return
		}
		payload := make([]byte, 4)
		if _, err := io.ReadFull(conn, payload); err != nil {
			finished <- err
			return
		}
		if _, err := conn.Write(payload); err != nil {
			finished <- err
			return
		}
		_, err = conn.Read(payload)
		finished <- err
	}()
	address := request("POST", "connect", 200)
	host, err := (&net.Dialer{}).DialContext(ctx, "tcp", address)
	if err != nil {
		t.Fatal(err)
	}
	defer host.Close()
	host.SetDeadline(time.Now().Add(8 * time.Second))
	if _, err := host.Write(append(fakeADBHeader("CNXN", 6), []byte("host::")...)); err != nil {
		t.Fatal(err)
	}
	if !readADBHeader(host, make([]byte, 24), "STLS") {
		t.Fatal("the local ADB client did not receive the Android TLS handshake")
	}
	if _, err := host.Write([]byte("data")); err != nil {
		t.Fatal(err)
	}
	reply := make([]byte, 4)
	if _, err := io.ReadFull(host, reply); err != nil || string(reply) != "data" {
		t.Fatalf("two-way debug transfer failed: %v", err)
	}
	request("POST", "connect", 409)
	if err := mac.adbHost.setPhone(nil); err != nil {
		t.Fatal(err)
	}
	if _, err := host.Read(reply); err != io.EOF {
		t.Fatalf("unpairing did not close the live connection: %v", err)
	}
	request("POST", "connect", 409)
	if err := <-finished; err != io.EOF {
		t.Fatalf("Android socket survived loss of the authorized session: %v", err)
	}
}
