package main

/*
#include <stdint.h>
*/
import "C"

import (
	"unsafe"

	"github.com/coder/websocket"
)

//export premote_tailnet_open_stream
func premote_tailnet_open_stream(handle C.uint64_t) C.int {
	if n := lookup(handle); n != nil && n.openStream() {
		return 1
	}
	return 0
}

//export premote_tailnet_close_stream
func premote_tailnet_close_stream(handle C.uint64_t) {
	if n := lookup(handle); n != nil {
		n.closeStream()
	}
}

func streamFor(handle C.uint64_t) *hostStream {
	if n := lookup(handle); n != nil {
		if stream := n.activeStream(); stream != nil && stream.ctx.Err() == nil {
			return stream
		}
	}
	return nil
}

//export premote_tailnet_stream_queued
func premote_tailnet_stream_queued(handle C.uint64_t) C.int {
	if stream := streamFor(handle); stream != nil {
		return C.int(len(stream.sent))
	}
	return -1
}

//export premote_tailnet_stream_send
func premote_tailnet_stream_send(handle C.uint64_t, binary C.int, src *C.uint8_t, size C.int) C.int {
	stream := streamFor(handle)
	if stream == nil || src == nil || size <= 0 || size > maxBinary {
		return 0
	}
	kind := websocket.MessageText
	if binary != 0 {
		kind = websocket.MessageBinary
	}
	f := frame{typeID: kind, data: C.GoBytes(unsafe.Pointer(src), size)}
	if !validFrame(f) {
		stream.cancel()
		return 0
	}
	select {
	case stream.sent <- f:
		return 1
	default:
		// Never skip an encrypted sequence number when the peer falls behind.
		stream.cancel()
		return 0
	}
}

//export premote_tailnet_stream_next
func premote_tailnet_stream_next(handle C.uint64_t, dst *C.uint8_t, size C.int, binary *C.int) C.int {
	stream := streamFor(handle)
	if stream == nil || dst == nil || binary == nil || size <= 0 {
		return -1
	}
	select {
	case f := <-stream.read:
		if len(f.data) > int(size) {
			stream.cancel()
			return -1
		}
		*binary = 0
		if f.typeID == websocket.MessageBinary {
			*binary = 1
		}
		copy(unsafe.Slice((*byte)(unsafe.Pointer(dst)), int(size)), f.data)
		return C.int(len(f.data))
	default:
		return 0
	}
}
