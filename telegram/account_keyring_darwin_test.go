//go:build darwin && cgo

package main

import (
	"bytes"
	"crypto/rand"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"os"
	"testing"

	"github.com/zalando/go-keyring"
)

func TestDarwinKeychainRoundTrip(t *testing.T) {
	if os.Getenv("VISK_TEST_DARWIN_KEYCHAIN") != "1" {
		t.Skip("set VISK_TEST_DARWIN_KEYCHAIN=1 to test with a temporary entry in the login Keychain")
	}
	service, account := "org.oovets.Visk.tests", rand.Text()
	if _, err := readAccountSecret(service, account); !errors.Is(err, keyring.ErrNotFound) {
		t.Fatalf("expected an unused Keychain account, got %v", err)
	}
	t.Cleanup(func() {
		if err := keyring.Delete(service, account); err != nil && !errors.Is(err, keyring.ErrNotFound) {
			t.Errorf("remove test Keychain entry: %v", err)
		}
	})

	legacy := []byte(`{"name":"Test Åke"}`)
	large := bytes.Repeat([]byte("synthetic session data\x00\xff"), 512)
	for _, entry := range []struct {
		name   string
		stored []byte
		want   []byte
	}{
		{"base64 legacy value", []byte("go-keyring-base64:" + base64.StdEncoding.EncodeToString(legacy)), legacy},
		{"hex legacy value", []byte("go-keyring-encoded:" + hex.EncodeToString(legacy)), legacy},
		{"large native value", large, large},
		{"native update", []byte("new session"), []byte("new session")},
	} {
		t.Run(entry.name, func(t *testing.T) {
			if err := writeAccountSecret(service, account, entry.stored); err != nil {
				t.Fatal(err)
			}
			got, err := readAccountSecret(service, account)
			if err != nil {
				t.Fatal(err)
			}
			if !bytes.Equal(got, entry.want) {
				t.Fatal("Keychain returned different session data")
			}
		})
	}
}
