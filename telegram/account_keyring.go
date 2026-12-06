//go:build !darwin || !cgo

package main

import "github.com/zalando/go-keyring"

func readAccountSecret(service, account string) ([]byte, error) {
	value, err := keyring.Get(service, account)
	return []byte(value), err
}

func writeAccountSecret(service, account string, value []byte) error {
	return keyring.Set(service, account, string(value))
}
