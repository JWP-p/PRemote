package phonecli

import (
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strings"
	"syscall"
	"time"

	"golang.org/x/sys/windows"
	"golang.org/x/sys/windows/registry"
)

const runKey = `Software\Microsoft\Windows\CurrentVersion\Run`
const runValue = "PRemoteUsbDiagnostics"

func applyHidden(cmd *exec.Cmd) { cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true} }

type watchConfig struct{ ADB, Serial string }

func (r *Runner) usbWatch(args []string) error {
	if len(args) == 0 {
		args = []string{"status"}
	}
	if len(args) != 1 {
		return errors.New("usage: usb-watch enable|status|disable")
	}
	path := filepath.Join(filepath.Dir(r.Directory), "usb-watch.json")
	switch args[0] {
	case "status":
		_, err := os.Stat(path)
		status := "disabled"
		if err == nil {
			status = "enabled"
		}
		fmt.Fprintln(r.Out, "PRemote automatic USB initialization: "+status)
		return nil
	case "disable":
		if err := os.Remove(path); err != nil && !os.IsNotExist(err) {
			return err
		}
		key, err := registry.OpenKey(registry.CURRENT_USER, runKey, registry.SET_VALUE)
		if err == nil {
			defer key.Close()
			if err := key.DeleteValue(runValue); err != nil && err != registry.ErrNotExist {
				return err
			}
		}
		fmt.Fprintln(r.Out, "PRemote automatic USB initialization: disabled")
		return nil
	case "enable":
		adb, err := findADB()
		if err != nil {
			return err
		}
		serial, err := output(adb, "-d", "get-serialno")
		if err != nil || !regexp.MustCompile(`^[A-Za-z0-9_-]{5,128}$`).MatchString(serial) {
			return errors.New("attach one authorized USB phone first")
		}
		state, err := r.request("GET", "/status", nil, 0, false)
		if err != nil || strings.TrimSpace(string(state)) == "unpaired" {
			return errors.New("pair the phone with PRemote first")
		}
		if err := r.bootstrap(adb, nil, "start"); err != nil {
			return err
		}
		data, _ := json.Marshal(watchConfig{ADB: adb, Serial: serial})
		if err := os.MkdirAll(filepath.Dir(path), 0700); err != nil {
			return err
		}
		if err := os.WriteFile(path+".tmp", data, 0600); err != nil {
			return err
		}
		if err := os.Rename(path+".tmp", path); err != nil {
			os.Remove(path + ".tmp")
			return err
		}
		exe, err := os.Executable()
		if err != nil {
			os.Remove(path)
			return err
		}
		key, _, err := registry.CreateKey(registry.CURRENT_USER, runKey, registry.SET_VALUE)
		if err != nil {
			os.Remove(path)
			return err
		}
		err = key.SetStringValue(runValue, syscall.EscapeArg(exe)+" usb-watch run")
		key.Close()
		if err != nil {
			os.Remove(path)
			return err
		}
		cmd := exec.Command(exe, "usb-watch", "run")
		cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true, CreationFlags: windows.CREATE_NEW_PROCESS_GROUP | windows.DETACHED_PROCESS}
		if err := cmd.Start(); err != nil {
			return err
		}
		cmd.Process.Release()
		fmt.Fprintln(r.Out, "PRemote will check this phone on authorized USB attachment and after Windows sign-in.")
		return nil
	case "run":
		user, err := windows.GetCurrentProcessToken().GetTokenUser()
		if err != nil {
			return err
		}
		digest := sha256.Sum256([]byte(user.User.Sid.String() + r.Directory))
		name, _ := windows.UTF16PtrFromString(fmt.Sprintf(`Local\PRemoteUsbWatch-%x`, digest[:16]))
		mutex, err := windows.CreateMutex(nil, false, name)
		if mutex != 0 {
			defer windows.CloseHandle(mutex)
		}
		if errors.Is(err, windows.ERROR_ALREADY_EXISTS) {
			return nil
		}
		if err != nil {
			return err
		}
		r.Out = io.Discard
		r.Err = io.Discard
		handled := ""
		next := time.Time{}
		for {
			raw, err := os.ReadFile(path)
			if err != nil {
				return nil
			}
			var config watchConfig
			if json.Unmarshal(raw, &config) != nil || !filepath.IsAbs(config.ADB) ||
				!regexp.MustCompile(`^[A-Za-z0-9_-]{5,128}$`).MatchString(config.Serial) {
				return errors.New("invalid USB watcher configuration")
			}
			devices, _ := output(config.ADB, "devices", "-l")
			transport := usbTransport(devices, config.Serial)
			if transport == "" {
				handled = ""
				next = time.Time{}
			}
			if transport != "" && transport != handled && time.Now().After(next) {
				selected := []string{"-t", transport}
				actual, err := output(config.ADB, "-t", transport, "get-serialno")
				if err == nil && actual == config.Serial {
					state, err := r.request("GET", "/status", nil, 0, false)
					if err == nil && strings.TrimSpace(string(state)) != "unpaired" &&
						r.bootstrap(config.ADB, selected, "start") == nil {
						handled = transport
					}
				}
				next = time.Now().Add(15 * time.Second)
			}
			time.Sleep(3 * time.Second)
		}
	default:
		return errors.New("usage: usb-watch enable|status|disable")
	}
}

func usbTransport(devices, serial string) string {
	for _, line := range strings.Split(devices, "\n") {
		fields := strings.Fields(line)
		if len(fields) < 3 || fields[0] != serial || fields[1] != "device" {
			continue
		}
		for _, field := range fields[2:] {
			if strings.HasPrefix(field, "transport_id:") {
				id := strings.TrimPrefix(field, "transport_id:")
				if regexp.MustCompile(`^[0-9]{1,10}$`).MatchString(id) {
					return id
				}
			}
		}
	}
	return ""
}
