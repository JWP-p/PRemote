// Package controlipc is a current-user-only local transport for phone tools.
package controlipc

import (
	"context"
	"net"
	"net/http"
	"time"
)

func Client(directory string) *http.Client {
	return &http.Client{Transport: &http.Transport{
		Proxy:             nil,
		DialContext:       func(ctx context.Context, _, _ string) (net.Conn, error) { return Dial(ctx, directory) },
		DisableKeepAlives: true,
	}, Timeout: 450 * time.Second}
}
