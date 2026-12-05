package main

import (
	"context"
	"encoding/json"
	"io"
	"net"
	"testing"
	"time"
)

func TestCellularDiagnosticsAcceptOnlyFixedQueries(t *testing.T) {
	for _, test := range []struct {
		kind, app string
		want      [2]byte
		ok        bool
	}{
		{"device", "", [2]byte{1, 0}, true},
		{"app", "premote", [2]byte{2, 1}, true},
		{"logs", "chatgpt", [2]byte{3, 6}, true},
		{"logs", "com.unknown", [2]byte{3, 0}, false},
		{"stop", "", [2]byte{}, false},
	} {
		command, ok := diagnosticRequest(test.kind, test.app)
		if command != test.want || ok != test.ok || validDiagnosticRequest(command) != test.ok {
			t.Fatalf("unexpected authorization for %s/%s: %v %v", test.kind, test.app, command, ok)
		}
	}
	if validDiagnosticRequest([2]byte{250, 0}) {
		t.Fatal("the phone's local stop operation must stay local")
	}
}

func TestCellularLocalServiceAuthentication(t *testing.T) {
	for _, trusted := range []bool{false, true} {
		name := "different key"
		if trusted {
			name = "authorized local service"
		}
		t.Run(name, func(t *testing.T) {
			listener, err := net.ListenTCP("tcp4", &net.TCPAddr{IP: net.IPv4(127, 0, 0, 1)})
			if err != nil {
				t.Fatal(err)
			}
			defer listener.Close()
			listener.SetDeadline(time.Now().Add(3 * time.Second))
			ep := diagnosticEndpoint{port: listener.Addr().(*net.TCPAddr).Port, key: [32]byte{9}}
			key := ep.key
			if !trusted {
				key[0]++
			}
			received := make(chan bool, 1)
			go func() {
				conn, err := listener.AcceptTCP()
				if err != nil {
					received <- false
					return
				}
				defer conn.Close()
				conn.SetDeadline(time.Now().Add(2 * time.Second))
				var client, server, proof [32]byte
				server[0] = 4
				_, err = io.ReadFull(conn, client[:])
				if err == nil {
					_, err = conn.Write(append(server[:], diagnosticMAC(key[:], "server", client[:], server[:])...))
				}
				var op [2]byte
				if err == nil {
					_, err = io.ReadFull(conn, proof[:])
				}
				if err == nil {
					_, err = io.ReadFull(conn, op[:])
				}
				if err != nil || op != [2]byte{1, 0} {
					received <- false
					return
				}
				received <- writeDiagnosticResult(conn, []byte(`{"model":"probe"}`)) == nil
			}()
			out, err := ep.call(context.Background(), [2]byte{1, 0})
			if trusted {
				if err != nil || !json.Valid(out) || !<-received {
					t.Fatalf("authorized diagnostic failed: %s %v", out, err)
				}
			} else if err == nil || <-received {
				t.Fatal("the untrusted local peer must not receive a query")
			}
		})
	}
}
