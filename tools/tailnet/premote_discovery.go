package magicsock

import (
	"fmt"
	"strings"

	"tailscale.com/disco"
	"tailscale.com/tailcfg"
)

// Use official servers for discovery. If the tailnet only provides STUN,
// keep its probes and add an official server under one existing region ID.
func premoteDiscoveryMap(dm *tailcfg.DERPMap) *tailcfg.DERPMap {
	if dm == nil {
		return nil
	}
	filtered := *dm
	filtered.OmitDefaultRegions = true
	filtered.Regions = make(map[tailcfg.DERPRegionID]*tailcfg.DERPRegion)
	hasDiscovery := false
	for id, region := range dm.Regions {
		if region == nil {
			continue
		}
		candidate := *region
		candidate.Nodes = nil
		for _, node := range region.Nodes {
			if node == nil {
				continue
			}
			if premoteOfficialDERPHost(node.HostName) {
				discovery := *node
				discovery.STUNOnly = false
				discovery.DERPPort = 443
				discovery.CanPort80 = false
				discovery.InsecureForTests = false
				discovery.CertName = node.HostName
				candidate.Nodes = append(candidate.Nodes, &discovery)
				hasDiscovery = true
			} else if node.STUNOnly && node.STUNPort != -1 {
				candidate.Nodes = append(candidate.Nodes, node)
			}
		}
		if len(candidate.Nodes) > 0 {
			filtered.Regions[id] = &candidate
		}
	}

	regions := filtered.RegionIDs()
	if hasDiscovery || len(regions) == 0 {
		return &filtered
	}

	regionID := regions[0]
	region := *filtered.Regions[regionID]
	region.Avoid = false
	// A previous check without IPv6 makes netcheck retry only the first
	// node for IPv6. Keep a dual-stack STUN probe first in this region.
	region.Nodes = []*tailcfg.DERPNode{{
		Name: "premote-stun-tok", RegionID: regionID, HostName: "derp7e.tailscale.com",
		IPv4: "172.238.6.180", IPv6: "2600:3c18::2000:60ff:fe0f:6e83", STUNOnly: true,
	}}
	// Use the addresses published in Tailscale's default map, while still
	// authenticating each connection against its official TLS hostname.
	servers := []struct{ host, ipv4, ipv6 string }{
		{"derp20b.tailscale.com", "103.6.84.152", "2403:2500:8000:1::ef6"},
		{"derp20c.tailscale.com", "205.147.105.30", "2403:2500:8000:1::5fb"},
	}
	for i, server := range servers {
		region.Nodes = append(region.Nodes, &tailcfg.DERPNode{
			Name: fmt.Sprintf("premote-derp-%d", i), RegionID: regionID,
			HostName: server.host, CertName: server.host, DERPPort: 443,
			IPv4: server.ipv4, IPv6: server.ipv6,
		})
	}
	for _, id := range regions {
		for i, node := range filtered.Regions[id].Nodes {
			probe := *node
			probe.RegionID = regionID
			probe.Name = fmt.Sprintf("premote-stun-%d-%d", id, i)
			region.Nodes = append(region.Nodes, &probe)
		}
	}
	filtered.HomeParams = nil
	filtered.Regions = map[tailcfg.DERPRegionID]*tailcfg.DERPRegion{regionID: &region}
	return &filtered
}

func premoteOfficialDERPHost(host string) bool {
	name, ok := strings.CutSuffix(host, ".tailscale.com")
	if !ok {
		return false
	}
	suffix, ok := strings.CutPrefix(name, "derp")
	if !ok || len(suffix) == 0 || suffix[0] < '0' || suffix[0] > '9' {
		return false
	}
	return strings.IndexFunc(suffix, func(r rune) bool {
		return (r < '0' || r > '9') && (r < 'a' || r > 'z') && r != '-'
	}) == -1
}

// These encrypted messages negotiate the direct path. Relay allocation and
// WireGuard packets are rejected separately at the transport boundary.
func premoteDiscoveryMessage(message disco.Message) bool {
	switch message.(type) {
	case *disco.Ping, *disco.Pong, *disco.CallMeMaybe:
		return true
	default:
		return false
	}
}
