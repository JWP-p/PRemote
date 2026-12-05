package controlipc

import (
	"context"
	"crypto/sha256"
	"fmt"
	"net"
	"path/filepath"
	"strings"

	"github.com/tailscale/go-winio"
	"golang.org/x/sys/windows"
)

func pipeName(directory string) (string, string, error) {
	user, err := windows.GetCurrentProcessToken().GetTokenUser()
	if err != nil {
		return "", "", err
	}
	sid := user.User.Sid.String()
	path, err := filepath.Abs(directory)
	if err != nil {
		return "", "", err
	}
	digest := sha256.Sum256([]byte(sid + "\n" + strings.ToLower(filepath.Clean(path))))
	return fmt.Sprintf(`\\.\pipe\PRemote-PhoneTools-%x`, digest[:16]), sid, nil
}

func Listen(directory string) (net.Listener, error) {
	name, sid, err := pipeName(directory)
	if err != nil {
		return nil, err
	}
	// Explicitly deny network logons, then allow only this Windows account.
	// No TCP listener, credentials file, shared secret, or administrator rights.
	return winio.ListenPipe(name, &winio.PipeConfig{
		SecurityDescriptor: "D:P(D;;GA;;;NU)(A;;GA;;;" + sid + ")",
		InputBufferSize:    65536, OutputBufferSize: 65536,
	})
}

func Dial(ctx context.Context, directory string) (net.Conn, error) {
	name, _, err := pipeName(directory)
	if err != nil {
		return nil, err
	}
	return winio.DialPipeContext(ctx, name)
}
