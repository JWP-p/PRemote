package phonecli

import (
	"bytes"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

type transportFunc func(*http.Request) (*http.Response, error)

func (f transportFunc) RoundTrip(r *http.Request) (*http.Response, error) { return f(r) }
func response(status int, body string) *http.Response {
	return &http.Response{StatusCode: status, Body: io.NopCloser(strings.NewReader(body)), Header: make(http.Header)}
}

func TestNativePhoneToolsKeepBodiesBoundedAndReplayUploads(t *testing.T) {
	path := filepath.Join(t.TempDir(), "sample.apk")
	content := []byte{'P', 'K', 0, 1, 2, 3, 0xff}
	if err := os.WriteFile(path, content, 0600); err != nil {
		t.Fatal(err)
	}
	calls := 0
	runner := &Runner{Out: io.Discard, Client: &http.Client{Transport: transportFunc(func(r *http.Request) (*http.Response, error) {
		calls++
		if r.URL.Path != "/phone/apk" || r.Method != "POST" || r.ContentLength != int64(len(content)) {
			t.Fatal("APK request metadata changed")
		}
		body, err := io.ReadAll(r.Body)
		if err != nil || !bytes.Equal(body, content) {
			t.Fatal("APK replay was truncated or changed")
		}
		if calls == 1 {
			return response(409, "phone reconnecting"), nil
		}
		return response(200, `{"sha256":"synthetic"}`), nil
	})}}
	if err := runner.Run([]string{"phone", "send", path}); err != nil || calls != 2 {
		t.Fatalf("upload retry: %v (%d calls)", err, calls)
	}
}

func TestScreenshotCannotOverwriteAFile(t *testing.T) {
	path := filepath.Join(t.TempDir(), "existing.jpg")
	if err := os.WriteFile(path, []byte("keep"), 0600); err != nil {
		t.Fatal(err)
	}
	runner := &Runner{Out: io.Discard, Client: &http.Client{Transport: transportFunc(func(r *http.Request) (*http.Response, error) {
		if r.ContentLength != 0 || r.Body != nil {
			t.Fatal("a screenshot GET must not become a chunked request")
		}
		return response(200, `{"jpeg":"aW1hZ2U=","ticket":"synthetic"}`), nil
	})}}
	if err := runner.Run([]string{"phone", "screen", path}); err == nil {
		t.Fatal("overwrote screenshot output")
	}
	got, _ := os.ReadFile(path)
	if string(got) != "keep" {
		t.Fatal("existing file changed")
	}
}

func TestPhoneToolsRejectInvalidCommandsBeforeContactingHost(t *testing.T) {
	runner := &Runner{Out: io.Discard, Client: &http.Client{Transport: transportFunc(func(*http.Request) (*http.Response, error) { t.Fatal("invalid command reached host"); return nil, nil })}}
	for _, args := range [][]string{
		{"phone", "tap", "ticket", "-1", "0"},
		{"phone", "install", strings.Repeat("a", 64), "--unexpected"},
		{"phone", "cancel", strings.Repeat("a", 64), "--retry"},
		{"cellular", "logs", "../../secret"},
	} {
		if err := runner.Run(args); err == nil {
			t.Fatalf("accepted %v", args)
		}
	}
}
