//go:build !windows

package phonecli

import (
	"errors"
	"os/exec"
)

func applyHidden(*exec.Cmd) {}
func (r *Runner) usbWatch([]string) error {
	return errors.New("use the Mac premote-adb usb-watch command on this platform")
}
