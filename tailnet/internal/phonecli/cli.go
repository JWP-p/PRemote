// Package phonecli provides the native companion to the Windows host. It uses
// the same authenticated phone tools protocol as the Mac command-line tools.
package phonecli

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"runtime"
	"strconv"
	"strings"
	"time"

	"app.premote/tailnet/internal/controlipc"
)

type Runner struct {
	Directory string
	Client    *http.Client
	In        io.Reader
	Out, Err  io.Writer
}

func New() (*Runner, error) {
	var directory string
	if runtime.GOOS == "windows" {
		root := os.Getenv("LOCALAPPDATA")
		if root == "" {
			return nil, errors.New("Windows local application data is unavailable")
		}
		directory = filepath.Join(root, "PRemote", "Tailnet")
	} else {
		root, err := os.UserHomeDir()
		if err != nil {
			return nil, err
		}
		directory = filepath.Join(root, "Library", "Application Support", "PRemote", "Tailnet")
	}
	return &Runner{Directory: directory, Client: controlipc.Client(directory), In: os.Stdin, Out: os.Stdout, Err: os.Stderr}, nil
}

func (r *Runner) request(method, path string, data io.ReadSeeker, length int64, retry bool) ([]byte, error) {
	end := time.Now().Add(12 * time.Second)
	for {
		if data != nil {
			if _, err := data.Seek(0, io.SeekStart); err != nil {
				return nil, err
			}
		}
		var reader io.Reader
		if data != nil && length > 0 {
			reader = io.LimitReader(data, length)
		}
		timeout := 15 * time.Second
		if path == "/phone/apk" && method == "POST" {
			timeout = 430 * time.Second
		}
		if path == "/phone/install" {
			timeout = 50 * time.Second
		}
		ctx, cancel := context.WithTimeout(context.Background(), timeout)
		req, err := http.NewRequestWithContext(ctx, method, "http://premote.local"+path, reader)
		if err != nil {
			cancel()
			return nil, err
		}
		req.ContentLength = length
		if data != nil {
			req.Header.Set("Content-Type", "application/octet-stream")
		}
		response, err := r.Client.Do(req)
		if err != nil {
			cancel()
			return nil, errors.New("PRemote phone tools are unavailable; start PRemote under this Windows account")
		}
		body, err := io.ReadAll(io.LimitReader(response.Body, (4<<20)+1))
		response.Body.Close()
		cancel()
		if err != nil {
			return nil, err
		}
		if len(body) > 4<<20 {
			return nil, errors.New("phone response exceeded its size limit")
		}
		if response.StatusCode == http.StatusOK || response.StatusCode == http.StatusNoContent {
			return body, nil
		}
		if response.StatusCode != http.StatusConflict || !retry || time.Now().After(end) {
			return nil, fmt.Errorf("PRemote: %s", strings.TrimSpace(string(body)))
		}
		time.Sleep(time.Second)
	}
}

func (r *Runner) tool(method, path string, payload any) (map[string]json.RawMessage, error) {
	var body []byte
	var err error
	if payload != nil {
		body, err = json.Marshal(payload)
		if err != nil {
			return nil, err
		}
	}
	reply, err := r.request(method, path, bytes.NewReader(body), int64(len(body)), true)
	if err != nil {
		return nil, err
	}
	return decode(reply)
}

func decode(body []byte) (map[string]json.RawMessage, error) {
	var value map[string]json.RawMessage
	if err := json.Unmarshal(body, &value); err != nil || value == nil {
		return nil, errors.New("invalid PRemote phone response")
	}
	if failure, ok := value["error"]; ok {
		return nil, fmt.Errorf("phone: %s", failure)
	}
	return value, nil
}

func (r *Runner) printJSON(value any) error { return json.NewEncoder(r.Out).Encode(value) }

func (r *Runner) Run(args []string) error {
	if len(args) == 0 {
		args = []string{"status"}
	}
	switch args[0] {
	case "help", "--help", "-h":
		fmt.Fprintln(r.Out, "PRemote-Tools status|pair|connect|disconnect|cellular|phone|usb-watch\nphone: screen FILE | tap TICKET X Y | send APK | install SHA256 [--retry] | cancel SHA256 | apk-status\ncellular: start|stop|status|device|app NAME|logs NAME\nusb-watch: enable|status|disable")
		return nil
	case "status", "disconnect":
		if len(args) != 1 {
			return errors.New("unexpected arguments")
		}
		method := "GET"
		if args[0] == "disconnect" {
			method = "POST"
		}
		body, err := r.request(method, "/"+args[0], nil, 0, false)
		if err == nil && len(body) > 0 {
			fmt.Fprintln(r.Out, strings.TrimSpace(string(body)))
		}
		return err
	case "pair", "connect":
		if len(args) != 1 {
			return errors.New("unexpected arguments")
		}
		adb, err := findADB()
		if err != nil {
			return err
		}
		body, err := r.request("POST", "/"+args[0], nil, 0, false)
		if err != nil {
			return err
		}
		address := strings.TrimSpace(string(body))
		if !regexp.MustCompile(`^127\.0\.0\.1:[0-9]{1,5}$`).MatchString(address) {
			return errors.New("invalid local ADB address")
		}
		cmd := exec.Command(adb, args[0], address)
		cmd.Stdin = r.In
		cmd.Stdout = r.Err
		cmd.Stderr = r.Err
		if err := cmd.Run(); err != nil {
			return errors.New("Android ADB did not complete; check the phone's wireless debugging authorization")
		}
		if args[0] == "connect" {
			state, err := output(adb, "-s", address, "get-state")
			if err != nil || state != "device" {
				return errors.New("complete Android wireless ADB pairing first")
			}
			fmt.Fprintln(r.Out, address)
		}
		return nil
	case "phone":
		return r.phone(args[1:])
	case "cellular":
		return r.cellular(args[1:])
	case "usb-watch":
		return r.usbWatch(args[1:])
	default:
		return errors.New("unknown command; use PRemote-Tools --help")
	}
}

func (r *Runner) phone(args []string) error {
	if len(args) == 0 {
		return errors.New("choose screen, tap, send, install, cancel, or apk-status")
	}
	var value map[string]json.RawMessage
	var err error
	switch args[0] {
	case "screen":
		if len(args) != 2 {
			return errors.New("usage: phone screen FILE")
		}
		value, err = r.tool("GET", "/phone/screen", nil)
		if err != nil {
			return err
		}
		var encoded string
		if json.Unmarshal(value["jpeg"], &encoded) != nil {
			return errors.New("phone did not return a screenshot")
		}
		data, err := base64.StdEncoding.Strict().DecodeString(encoded)
		if err != nil || len(data) == 0 || len(data) > 4<<20 {
			return errors.New("invalid phone screenshot")
		}
		f, err := os.OpenFile(args[1], os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
		if err != nil {
			return err
		}
		_, err = f.Write(data)
		closeErr := f.Close()
		if err != nil {
			os.Remove(args[1])
			return err
		}
		if closeErr != nil {
			os.Remove(args[1])
			return closeErr
		}
		delete(value, "jpeg")
		value["file"], _ = json.Marshal(args[1])
	case "tap":
		if len(args) != 4 {
			return errors.New("usage: phone tap TICKET X Y")
		}
		x, xerr := strconv.Atoi(args[2])
		y, yerr := strconv.Atoi(args[3])
		if xerr != nil || yerr != nil || x < 0 || y < 0 || x > 16384 || y > 16384 {
			return errors.New("invalid screenshot coordinates")
		}
		value, err = r.tool("POST", "/phone/tap", map[string]any{"ticket": args[1], "x": x, "y": y})
	case "send":
		if len(args) != 2 {
			return errors.New("usage: phone send FILE.apk")
		}
		f, openErr := os.Open(args[1])
		if openErr != nil {
			return openErr
		}
		defer f.Close()
		info, statErr := f.Stat()
		if statErr != nil || !info.Mode().IsRegular() || info.Size() <= 0 || info.Size() > 256<<20 {
			return errors.New("APK must be a regular file between 1 byte and 256 MiB")
		}
		var body []byte
		body, err = r.request("POST", "/phone/apk", f, info.Size(), true)
		if err == nil {
			value, err = decode(body)
		}
	case "install", "cancel":
		if len(args) < 2 || len(args) > 3 || !regexp.MustCompile(`^[a-fA-F0-9]{64}$`).MatchString(args[1]) ||
			(len(args) == 3 && (args[0] != "install" || args[2] != "--retry")) {
			return errors.New("usage: phone install SHA256 [--retry] | phone cancel SHA256")
		}
		body := map[string]any{"sha256": strings.ToLower(args[1])}
		if args[0] == "cancel" {
			body["cancel"] = true
		}
		if len(args) == 3 {
			body["retry"] = true
		}
		value, err = r.tool("POST", "/phone/install", body)
	case "apk-status":
		if len(args) != 1 {
			return errors.New("unexpected arguments")
		}
		value, err = r.tool("GET", "/phone/apk", nil)
	default:
		return errors.New("unknown phone command")
	}
	if err != nil {
		return err
	}
	return r.printJSON(value)
}

var apps = map[string]bool{"premote": true, "play-services": true, "play-store": true, "youtube": true, "x": true, "chatgpt": true, "google-framework": true}

func (r *Runner) cellular(args []string) error {
	if len(args) == 0 {
		args = []string{"status"}
	}
	action := args[0]
	if (action == "start" || action == "stop") && len(args) == 1 {
		adb, err := findADB()
		if err != nil {
			return err
		}
		return r.bootstrap(adb, nil, action)
	}
	path := "/cellular/" + action
	if (action == "app" || action == "logs") && len(args) == 2 && apps[args[1]] {
		path += "/" + args[1]
	} else if len(args) != 1 || (action != "status" && action != "device") {
		return errors.New("usage: cellular start|stop|status|device|app NAME|logs NAME")
	}
	body, err := r.request("GET", path, nil, 0, false)
	if err == nil {
		fmt.Fprintln(r.Out, strings.TrimSpace(string(body)))
	}
	return err
}

func findADB() (string, error) {
	if path := os.Getenv("PREMOTE_ADB"); path != "" {
		path, err := filepath.Abs(path)
		if err != nil {
			return "", err
		}
		if info, err := os.Stat(path); err == nil && info.Mode().IsRegular() {
			return path, nil
		}
		return "", errors.New("PREMOTE_ADB must point to adb.exe")
	}
	if path, err := exec.LookPath("adb"); err == nil {
		return path, nil
	}
	name := "adb"
	if runtime.GOOS == "windows" {
		name += ".exe"
	}
	for _, root := range []string{os.Getenv("ANDROID_HOME"), os.Getenv("ANDROID_SDK_ROOT"), filepath.Join(os.Getenv("LOCALAPPDATA"), "Android", "Sdk")} {
		if root == "" {
			continue
		}
		path := filepath.Join(root, "platform-tools", name)
		if info, err := os.Stat(path); err == nil && info.Mode().IsRegular() {
			return path, nil
		}
	}
	return "", errors.New("install Android Platform Tools or set PREMOTE_ADB to adb.exe")
}

func output(exe string, args ...string) (string, error) {
	ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, exe, args...)
	applyHidden(cmd)
	body, err := cmd.Output()
	return strings.TrimSpace(string(body)), err
}

func (r *Runner) bootstrap(adb string, selected []string, action string) error {
	transport := selected
	if len(transport) == 0 {
		transport = []string{"-d"}
	}
	call := func(args ...string) (string, error) {
		return output(adb, append(append([]string{}, transport...), args...)...)
	}
	state, err := call("get-state")
	if err != nil || state != "device" {
		return errors.New("attach the authorized USB phone first")
	}
	// adb -d selects USB on Windows as well as Unix. Windows USB transports
	// need not expose the Unix-style get-devpath string used by the Mac tool.
	if len(selected) != 0 {
		usbSerial, err := output(adb, "-d", "get-serialno")
		selectedSerial, selectedErr := call("get-serialno")
		if err != nil || selectedErr != nil || usbSerial == "" || usbSerial != selectedSerial {
			return errors.New("attach the selected authorized USB phone as the only USB device")
		}
	}
	method := "enable"
	if action == "stop" {
		method = "stop"
	}
	result, err := call("shell", "-T", "content call --uri content://app.premote.android.diagnostics --method "+method)
	if err != nil {
		return errors.New("could not contact PRemote diagnostics over USB")
	}
	if action == "stop" {
		if !strings.Contains(result, "stopped=true") {
			return errors.New("the phone did not confirm stopping diagnostics")
		}
	} else {
		if !strings.Contains(result, "enabled=true") {
			return errors.New("install the current Android PRemote and pair this computer first")
		}
		if !strings.Contains(result, "running=true") {
			if _, err := call("shell", "-T", "am start -W --user 0 --activity-single-top -n app.premote.android/.MainActivity"); err != nil {
				return errors.New("open PRemote once on the paired phone")
			}
		}
	}
	fmt.Fprintln(r.Out, "PRemote background diagnostics: "+map[bool]string{true: "enabled", false: "stopped"}[action == "start"])
	return nil
}
