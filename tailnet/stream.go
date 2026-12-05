package main

import (
	"context"
	"net"

	"github.com/coder/websocket"
)

const maxHostCommand = 32_768 + 24

// A native host consumes the same authenticated frames as the loopback clients.
// Its queues keep the UI and capture threads independent of network writes.
type hostStream struct {
	ctx    context.Context
	cancel context.CancelFunc
	sent   chan frame
	read   chan frame
}

func (n *node) openStream() bool {
	n.streamMu.Lock()
	defer n.streamMu.Unlock()
	if !n.config.NativeHost || n.ctx.Err() != nil || n.stream != nil {
		return false
	}
	ctx, cancel := context.WithCancel(n.ctx)
	n.stream = &hostStream{ctx: ctx, cancel: cancel, sent: make(chan frame, 16), read: make(chan frame, 16)}
	go n.stream.run(n.ready, n.incoming)
	return true
}

func (n *node) activeStream() *hostStream {
	n.streamMu.Lock()
	defer n.streamMu.Unlock()
	return n.stream
}

func (n *node) closeStream() {
	n.streamMu.Lock()
	defer n.streamMu.Unlock()
	if n.stream != nil {
		n.stream.cancel()
		n.stream = nil
	}
}

func (s *hostStream) run(ready <-chan struct{}, peers <-chan net.Conn) {
	defer s.cancel()
	select {
	case <-ready:
	case <-s.ctx.Done():
		return
	}
	var peer net.Conn
	select {
	case peer = <-peers:
	case <-s.ctx.Done():
		return
	}
	defer peer.Close()
	stop := context.AfterFunc(s.ctx, func() { peer.Close() })
	defer stop()
	if !s.deliver(frame{typeID: websocket.MessageText, data: []byte("{\"op\":\"peer\",\"online\":true}")}) {
		return
	}
	go func() {
		defer s.cancel()
		for {
			select {
			case f := <-s.sent:
				if writeFrame(peer, f) != nil {
					return
				}
			case <-s.ctx.Done():
				return
			}
		}
	}()
	for {
		f, err := readFrame(peer)
		if err != nil || (f.typeID == websocket.MessageBinary && len(f.data) > maxHostCommand) || !s.deliver(f) {
			return
		}
	}
}

func (s *hostStream) deliver(f frame) bool {
	select {
	case s.read <- f:
		return true
	case <-s.ctx.Done():
		return false
	}
}
