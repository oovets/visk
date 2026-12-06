package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"sync"

	"github.com/oovets/imessage-tui/config"
	"github.com/oovets/imessage-tui/provider"
	"github.com/oovets/imessage-tui/provider/telegram"
	"github.com/zalando/go-keyring"
	"golang.org/x/sys/unix"
)

const (
	keyringService = "visk"
	keyringAccount = "telegram.account"
)

func savedAccount() (config.TelegramAccount, error) {
	var account config.TelegramAccount
	value, err := keyring.Get(keyringService, keyringAccount)
	if err != nil {
		return account, err
	}
	err = json.Unmarshal([]byte(value), &account)
	return account, err
}

func saveAccount(account config.TelegramAccount) error {
	return withAccountLock(func() error { return setAccount(account) })
}

func setAccount(account config.TelegramAccount) error {
	value, err := json.Marshal(account)
	if err != nil {
		return err
	}
	return keyring.Set(keyringService, keyringAccount, string(value))
}

// Login and the running bridge are separate processes. Guard the keyring
// read/compare/write so a session update cannot replace a fresh login.
func withAccountLock(change func() error) error {
	directory, err := os.UserCacheDir()
	if err != nil {
		return err
	}
	directory = filepath.Join(directory, "visk")
	if err := os.MkdirAll(directory, 0700); err != nil {
		return err
	}
	file, err := os.OpenFile(filepath.Join(directory, "telegram.lock"), os.O_CREATE|os.O_RDWR|unix.O_NOFOLLOW, 0600)
	if err != nil {
		return err
	}
	defer file.Close()
	if err := unix.Flock(int(file.Fd()), unix.LOCK_EX); err != nil {
		return err
	}
	return change()
}

// Keep imported sessions in memory. A still-open imessage-tui may be using the
// same account, and Visk must never replace its stored session or API keys.
type accountSession struct {
	mu      sync.Mutex
	account config.TelegramAccount
	shared  bool
}

func (s *accountSession) LoadSession(context.Context) ([]byte, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]byte(nil), s.account.Session...), nil
}

func (s *accountSession) StoreSession(_ context.Context, data []byte) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	updated := s.account
	updated.Session = append([]byte(nil), data...)
	if s.shared {
		s.account = updated
		return nil
	}

	// Login can replace this account while the helper is active. Only update
	// the stored session if it is still the session the helper opened.
	err := withAccountLock(func() error {
		current, err := savedAccount()
		if errors.Is(err, keyring.ErrNotFound) {
			return nil
		}
		if err != nil {
			return err
		}
		if current.ID != s.account.ID || !bytes.Equal(current.Session, s.account.Session) {
			return nil
		}
		return setAccount(updated)
	})
	if err == nil {
		s.account = updated
	}
	return err
}

type backend struct {
	provider.Provider
	provider.AttachmentStore
	stream provider.Stream
	close  func()
}

type backends struct {
	byAccount map[string]backend
	ordered   []backend
}

func (b backends) close() {
	for _, connection := range b.ordered {
		connection.close()
	}
}

func connectAccounts(ctx context.Context) (backends, string) {
	native, err := savedAccount()
	var accounts []config.TelegramAccount
	shared := false
	switch {
	case err == nil:
		accounts = []config.TelegramAccount{native}
	case errors.Is(err, keyring.ErrNotFound):
		accounts, err = config.LoadTelegramAccounts()
		if err != nil {
			return backends{}, "unavailable"
		}
		shared = true
	default:
		return backends{}, "unavailable"
	}
	if len(accounts) == 0 {
		return backends{}, "needs_login"
	}

	type result struct {
		connection *telegram.Provider
		err        error
	}
	results := make([]result, len(accounts))
	var ready sync.WaitGroup
	for index, account := range accounts {
		ready.Go(func() {
			conn, err := telegram.New(
				telegram.Account{ID: account.ID, Name: account.Name},
				telegram.Credentials{APIID: account.APIID, APIHash: account.APIHash},
				&accountSession{account: account, shared: shared},
				config.ErrTelegramSessionNotFound,
			)
			results[index] = result{conn, err}
		})
	}
	ready.Wait()

	connected := backends{byAccount: make(map[string]backend)}
	status := "needs_login"
	for index, account := range accounts {
		conn, err := results[index].connection, results[index].err
		if err != nil {
			if !errors.Is(err, telegram.ErrNotAuthorized) {
				status = "unavailable"
			}
			continue
		}
		if ctx.Err() != nil {
			conn.Close()
			continue
		}
		connection := backend{conn, conn, telegram.NewStream(conn), conn.Close}
		connected.byAccount[account.ID] = connection
		connected.ordered = append(connected.ordered, connection)
	}
	if len(connected.ordered) > 0 {
		status = ""
	}
	return connected, status
}
