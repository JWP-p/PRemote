package main

/*
#include <stdint.h>
*/
import "C"

import "tailscale.com/net/netmon"

//export premote_tailnet_android_network_changed
func premote_tailnet_android_network_changed(handle C.uint64_t, name *C.char) {
	n := lookup(handle)
	if n == nil || n.ctx.Err() != nil || name == nil {
		return
	}
	netmon.UpdateLastKnownDefaultRouteInterface(C.GoString(name))
	// Before joining, the monitor can read the interface during initialization.
	// After joining, notify it immediately so the UDP sockets can rebind.
	select {
	case <-n.ready:
		if monitor, ok := n.server.Sys().NetMon.GetOK(); ok {
			monitor.InjectEvent()
		}
	default:
	}
}
