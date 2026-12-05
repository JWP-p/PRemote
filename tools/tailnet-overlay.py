#!/usr/bin/env python3
"""Permit Tailscale address discovery while keeping remote traffic direct."""

import os
import shutil
import sys
from pathlib import Path

def replace_once(source, old, new):
    if source.count(old) != 1:
        raise SystemExit("The pinned Tailscale source changed. Review the direct-only build before updating it.")
    return source.replace(old, new)

source = Path(sys.argv[1]).resolve()
output = Path(sys.argv[2]).resolve()
shutil.copytree(source, output, copy_function=shutil.copyfile)
for directory, _, _ in os.walk(output):
    os.chmod(directory, 0o700)

derp_path = "wgengine/magicsock/derp.go"
derp = (source / derp_path).read_text(encoding="utf-8")
derp = replace_once(derp, '\t"tailscale.com/tstime/mono"\n', '')
derp = replace_once(derp, '\t"tailscale.com/derp/derphttp"\n',
                    '\t"tailscale.com/derp/derphttp"\n\t"tailscale.com/disco"\n')
derp = replace_once(derp, "\tif reflect.DeepEqual(dm, c.derpMap) {",
                    "\tdm = premoteDiscoveryMap(dm)\n\tif reflect.DeepEqual(dm, c.derpMap) {")
derp = replace_once(derp, "\t\tcase derp.ReceivedPacket:\n\t\t\tpkt = m",
                    "\t\tcase derp.ReceivedPacket:\n"
                    "\t\t\tif !disco.LooksLikeDiscoWrapper(m.Data) {\n\t\t\t\tcontinue\n\t\t\t}\n"
                    "\t\t\tpkt = m")
derp = replace_once(derp,
    '\tif c.onDERPRecv != nil && c.onDERPRecv(regionID, dm.src, b[:n]) {\n'
    '\t\treturn 0, nil\n'
    '\t}\n'
    '\n'
    '\tvar ok bool\n'
    '\tc.mu.Lock()\n'
    '\tep, ok = c.peerMap.endpointForNodeKey(dm.src)\n'
    '\tc.mu.Unlock()\n'
    '\tif !ok {\n'
    "\t\t// We don't know anything about this node key, nothing to\n"
    '\t\t// record or process.\n'
    '\t\treturn 0, nil\n'
    '\t}\n'
    '\n'
    '\tep.noteRecvActivity(srcAddr, mono.Now())\n'
    '\tif update := c.connCounter.Load(); update != nil {\n'
    '\t\tupdate(0, netip.AddrPortFrom(ep.nodeAddr, 0), srcAddr.ap, 1, dm.n, true)\n'
    '\t}\n'
    '\n'
    '\tc.metrics.inboundPacketsDERPTotal.Add(1)\n'
    '\tc.metrics.inboundBytesDERPTotal.Add(int64(n))\n'
    '\treturn n, ep',
    "\treturn 0, nil // Never deliver DERP data to WireGuard.")

socket_path = "wgengine/magicsock/magicsock.go"
socket = (source / socket_path).read_text(encoding="utf-8")
socket = replace_once(socket, '\t"tailscale.com/tailcfg/nodecap"\n', '')
socket = replace_once(socket, "relayClientEnabled := self.Valid() &&\n\t\t!self.HasCap(nodecap.DisableRelayClient) &&\n\t\t!self.HasCap(nodecap.OnlyTCP443)", "relayClientEnabled := false // PRemote permits only direct peers.")
socket = replace_once(socket, "\tregionID := tailcfg.DERPRegionID(addr.Port())\n\tch := c.derpWriteChanForRegion(regionID, pubKey)",
                      "\tif !isDisco || isGeneveEncap || !disco.LooksLikeDiscoWrapper(b) {\n"
                      "\t\treturn false, nil\n\t}\n"
                      "\tregionID := tailcfg.DERPRegionID(addr.Port())\n\tch := c.derpWriteChanForRegion(regionID, pubKey)")
socket = replace_once(socket, "\tisDERP := dst.ap.Addr() == tailcfg.DerpMagicIPAddr\n\tif _, isPong",
                      "\tisDERP := dst.ap.Addr() == tailcfg.DerpMagicIPAddr\n"
                      "\tif dst.vni.IsSet() || (isDERP && !premoteDiscoveryMessage(m)) {\n\t\treturn false, nil\n\t}\n"
                      "\tif _, isPong")
socket = replace_once(socket, "\tif isDERP {\n\t\tmetricRecvDiscoDERP.Add(1)",
                      "\tif isDERP && !premoteDiscoveryMessage(dm) {\n\t\treturn\n\t}\n"
                      "\tif isDERP {\n\t\tmetricRecvDiscoDERP.Add(1)")
socket = replace_once(socket, "func (c *Conn) sendUDPBatch(flow int, addr epAddr, buffs [][]byte, offset int) (sent bool, err error) {\n",
                      "func (c *Conn) sendUDPBatch(flow int, addr epAddr, buffs [][]byte, offset int) (sent bool, err error) {\n"
                      "\tif addr.vni.IsSet() {\n\t\treturn false, nil\n\t}\n")
socket = replace_once(socket, "\tpt, isGeneveEncap := packetLooksLike(b)\n\tsrc := epAddr{ap: ipp}",
                      "\tpt, isGeneveEncap := packetLooksLike(b)\n"
                      "\tif isGeneveEncap {\n\t\treturn false, false\n\t}\n\tsrc := epAddr{ap: ipp}")

node_path = "tsnet/tsnet.go"
node = (source / node_path).read_text(encoding="utf-8")
node = replace_once(node, "\ts.dialer.UseNetstackForIP = func(ip netip.Addr) bool {\n",
                    "\tpremotePrefix := netip.MustParsePrefix(\"fd7a:115c:a1e0::/48\")\n"
                    "\ts.dialer.UseNetstackForIP = func(ip netip.Addr) bool {\n"
                    "\t\tif premotePrefix.Contains(ip) { return true }\n")

backend_path = "ipn/ipnlocal/local.go"
backend = (source / backend_path).read_text(encoding="utf-8")
backend = replace_once(backend, "\t\tif st.NumLive > 0 || st.LiveDERPs > 0 {",
                       "\t\t// An authorized PRemote node can discover peers as soon as UDP is ready.\n"
                       "\t\tif st.NumLive > 0 || st.LiveDERPs > 0 || len(b.endpoints) > 0 {")

for path, modified in ((derp_path, derp), (socket_path, socket), (node_path, node), (backend_path, backend)):
    (output / path).write_text(modified, encoding="utf-8")

policy = Path(__file__).with_name("tailnet") / "premote_discovery.go"
shutil.copyfile(policy, output / "wgengine/magicsock/premote_discovery.go")
