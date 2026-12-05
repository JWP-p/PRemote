package main

/*
#include <stdint.h>
*/
import "C"

import (
	"crypto/ed25519"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"path/filepath"
	"sync"
	"unsafe"
)

var registry = struct {
	sync.Mutex
	next        uint64
	active      map[uint64]*node
	directories map[string]bool
}{active: make(map[uint64]*node), directories: make(map[string]bool)}

func lookup(handle C.uint64_t) *node {
	registry.Lock()
	defer registry.Unlock()
	return registry.active[uint64(handle)]
}

//export premote_tailnet_start
func premote_tailnet_start(raw *C.char) C.uint64_t {
	if raw == nil {
		return 0
	}
	var config configuration
	if err := json.Unmarshal([]byte(C.GoString(raw)), &config); err != nil {
		return 0
	}
	config.Directory = filepath.Clean(config.Directory)
	registry.Lock()
	defer registry.Unlock()
	if registry.directories[config.Directory] {
		return 0
	}
	n, err := newNode(config, controlURL)
	if err != nil {
		return 0
	}
	registry.next++
	id := registry.next
	registry.active[id] = n
	registry.directories[config.Directory] = true
	go n.run(func() {
		registry.Lock()
		defer registry.Unlock()
		delete(registry.directories, config.Directory)
	})
	return C.uint64_t(id)
}

//export premote_tailnet_port
func premote_tailnet_port(handle C.uint64_t) C.int {
	if n := lookup(handle); n != nil {
		return C.int(n.port)
	}
	return 0
}

//export premote_tailnet_public_key
func premote_tailnet_public_key(seed *C.uint8_t, dst *C.char, size C.int) C.int {
	if seed == nil || dst == nil || size < 2*ed25519.PublicKeySize+1 {
		return 0
	}
	key := ed25519.NewKeyFromSeed(unsafe.Slice((*byte)(unsafe.Pointer(seed)), ed25519.SeedSize))
	output := unsafe.Slice((*byte)(unsafe.Pointer(dst)), int(size))
	count := hex.Encode(output, key[ed25519.SeedSize:])
	output[count] = 0
	return C.int(count)
}

//export premote_tailnet_status
func premote_tailnet_status(handle C.uint64_t, dst *C.char, size C.int) C.int {
	n := lookup(handle)
	if n == nil || dst == nil || size <= 0 {
		return 0
	}
	data, err := json.Marshal(n.status.Load())
	if err != nil || len(data) >= int(size) {
		return 0
	}
	buf := unsafe.Slice((*byte)(unsafe.Pointer(dst)), int(size))
	copy(buf, data)
	buf[len(data)] = 0
	return C.int(len(data))
}

//export premote_tailnet_stop
func premote_tailnet_stop(handle C.uint64_t) {
	registry.Lock()
	n := registry.active[uint64(handle)]
	delete(registry.active, uint64(handle))
	registry.Unlock()
	if n != nil {
		n.cancel()
	}
}

//export premote_tailnet_adb_host
func premote_tailnet_adb_host(handle C.uint64_t, identity *C.char) C.int {
	n := lookup(handle)
	if n == nil || n.adbHost == nil {
		return 0
	}
	var raw []byte
	if identity != nil {
		var err error
		raw, err = base64.StdEncoding.DecodeString(C.GoString(identity))
		if err != nil {
			return 0
		}
	}
	if n.adbHost.setPhone(raw) != nil {
		return 0
	}
	return 1
}

//export premote_tailnet_adb_start
func premote_tailnet_adb_start(handle C.uint64_t, authorization *C.char) C.int {
	n := lookup(handle)
	if n == nil || n.config.host() || authorization == nil {
		return 0
	}
	grant, err := decodeADBGrant([]byte(C.GoString(authorization)))
	if err != nil || !n.startADBPhone(grant) {
		return 0
	}
	return 1
}

//export premote_tailnet_adb_ports
func premote_tailnet_adb_ports(handle C.uint64_t, pair, connect C.int) {
	n := lookup(handle)
	if n != nil {
		n.setADBPorts(int(pair), int(connect))
	}
}

//export premote_tailnet_adb_stop
func premote_tailnet_adb_stop(handle C.uint64_t) {
	if n := lookup(handle); n != nil {
		n.stopADBPhone()
	}
}

//export premote_tailnet_cellular_start
func premote_tailnet_cellular_start(handle C.uint64_t, authorization *C.char, port C.int, secret *C.char) C.int {
	n := lookup(handle)
	if n == nil || n.config.host() || authorization == nil || adbPort(int(port)) == 0 || secret == nil {
		return 0
	}
	grant, err := decodeADBGrant([]byte(C.GoString(authorization)))
	if err != nil {
		return 0
	}
	key, err := base64.StdEncoding.DecodeString(C.GoString(secret))
	if err != nil || len(key) != 32 {
		return 0
	}
	endpoint := diagnosticEndpoint{port: int(port), key: [32]byte(key)}
	if !n.startPhoneDiagnostics(grant, endpoint) {
		return 0
	}
	return 1
}

//export premote_tailnet_cellular_stop
func premote_tailnet_cellular_stop(handle C.uint64_t) {
	if n := lookup(handle); n != nil {
		n.stopPhoneDiagnostics()
	}
}

func main() {}
