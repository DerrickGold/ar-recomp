package builder

import (
	"context"
	"errors"
	"io"
	"net/http"
	"testing"
	"time"
)

func TestSessionReadyRunsAfterListeningAndCloseStopsServer(t *testing.T) {
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	err := Run(ctx, Options{ProjectRoot: t.TempDir(), Build: func(context.Context, string, io.Writer) (Result, error) { return Result{}, nil },
		Ready: func(url string) error {
			client := &http.Client{Timeout: time.Second, Transport: &http.Transport{Proxy: nil}}
			defer client.CloseIdleConnections()
			// Finish each response before starting the next request or shutting
			// down the server. The transport can reuse one loopback connection.
			check := func(endpoint string, response *http.Response) error {
				defer response.Body.Close()
				if response.StatusCode != http.StatusOK {
					t.Errorf("%s: %d", endpoint, response.StatusCode)
				}
				_, err := io.Copy(io.Discard, response.Body)
				return err
			}
			response, err := client.Get(url + "status")
			if err != nil {
				return err
			}
			if err := check("status", response); err != nil {
				return err
			}
			response, err = client.Post(url+"close", "application/json", nil)
			if err != nil {
				return err
			}
			return check("close", response)
		}})
	if err != nil {
		t.Fatal(err)
	}
}

func TestSessionReadyFailureAbortsStartup(t *testing.T) {
	want := errors.New("host startup failed")
	err := Run(context.Background(), Options{ProjectRoot: t.TempDir(), Build: func(context.Context, string, io.Writer) (Result, error) { return Result{}, nil }, Ready: func(string) error { return want }})
	if !errors.Is(err, want) {
		t.Fatal(err)
	}
}

func TestPlaySessionReturnsGameExitAfterWaiting(t *testing.T) {
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	done := make(chan error, 1)
	want := errors.New("game failed after launch")
	client := &http.Client{Timeout: time.Second, Transport: &http.Transport{Proxy: nil}}
	defer client.CloseIdleConnections()
	err := Run(ctx, Options{
		ProjectRoot: t.TempDir(),
		Build:       func(context.Context, string, io.Writer) (Result, error) { return Result{}, nil },
		Detect: func() InstallState {
			return InstallState{CanLaunch: true, Result: Result{BinaryPath: "test-game.exe"}}
		},
		LaunchSession: func(Result) (<-chan error, error) { return done, nil },
		Ready: func(address string) error {
			for _, action := range []struct {
				path string
				want int
			}{{"launch", 200}, {"launch", 409}, {"close", 409}} {
				resp, err := client.Post(address+action.path, "application/json", nil)
				if err != nil {
					return err
				}
				resp.Body.Close()
				if resp.StatusCode != action.want {
					t.Errorf("%s status = %d, want %d", action.path, resp.StatusCode, action.want)
				}
			}
			done <- want
			return nil
		},
	})
	if !errors.Is(err, want) {
		t.Fatalf("Builder returned %v, want %v", err, want)
	}
}
