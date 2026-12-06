package main

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"os"
	"strconv"
	"strings"

	"github.com/charmbracelet/x/term"
	"github.com/oovets/imessage-tui/config"
	"github.com/oovets/imessage-tui/provider/telegram"
	"github.com/oovets/imessage-tui/termqr"
)

func login(ctx context.Context, byPhone bool) error {
	if !term.IsTerminal(os.Stdin.Fd()) {
		return errors.New("run visk-telegram login in a terminal")
	}
	prompt := terminal{reader: bufio.NewReader(os.Stdin)}
	credentials, err := loginCredentials(prompt)
	if err != nil {
		return err
	}
	result, err := telegram.Login(ctx, credentials, byPhone, prompt)
	if err != nil {
		return errors.New("Telegram login failed. Check the API credentials and login code, then try again")
	}
	if err := saveAccount(config.TelegramAccount{
		ID:      result.Account.ID,
		Name:    result.Account.Name,
		APIID:   credentials.APIID,
		APIHash: credentials.APIHash,
		Session: result.Session,
	}); err != nil {
		return fmt.Errorf("Telegram session could not be saved in the desktop keyring: %w", err)
	}
	fmt.Println("Telegram connected. Reopen Visk's connection settings and enable Telegram.")
	return nil
}

func loginCredentials(prompt terminal) (telegram.Credentials, error) {
	if id, hash, ok := config.TelegramAPICredentials(); ok {
		return telegram.Credentials{APIID: id, APIHash: hash}, nil
	}
	if account, err := savedAccount(); err == nil && account.APIID > 0 && account.APIHash != "" {
		return telegram.Credentials{APIID: account.APIID, APIHash: account.APIHash}, nil
	}
	if accounts, err := config.LoadTelegramAccounts(); err == nil {
		for _, account := range accounts {
			if account.APIID > 0 && account.APIHash != "" {
				return telegram.Credentials{APIID: account.APIID, APIHash: account.APIHash}, nil
			}
		}
	}

	fmt.Println("Get the API ID and hash at https://my.telegram.org under API development tools.")
	idText, err := prompt.ask("API ID: ")
	if err != nil {
		return telegram.Credentials{}, err
	}
	id, err := strconv.Atoi(idText)
	if err != nil || id <= 0 {
		return telegram.Credentials{}, errors.New("enter a numeric Telegram API ID")
	}
	hash, err := prompt.secret("API hash: ")
	if err != nil {
		return telegram.Credentials{}, err
	}
	if hash == "" {
		return telegram.Credentials{}, errors.New("enter the Telegram API hash")
	}
	return telegram.Credentials{APIID: id, APIHash: hash}, nil
}

type terminal struct {
	reader *bufio.Reader
}

func (t terminal) ask(prompt string) (string, error) {
	fmt.Print(prompt)
	line, err := t.reader.ReadString('\n')
	return strings.TrimSpace(line), err
}

func (t terminal) secret(prompt string) (string, error) {
	fmt.Print(prompt)
	value, err := term.ReadPassword(os.Stdin.Fd())
	fmt.Println()
	return strings.TrimSpace(string(value)), err
}

func (t terminal) ShowQR(url string) error {
	qr, err := termqr.Render(url)
	if err != nil {
		return err
	}
	fmt.Print("\x1b[H\x1b[2J", qr)
	fmt.Println("\nIn Telegram on your phone, open Settings → Devices → Link Desktop Device and scan this code.")
	return nil
}

func (t terminal) Phone() (string, error) {
	return t.ask("Phone number with country code: ")
}

func (t terminal) Code() (string, error) {
	return t.secret("Code from Telegram: ")
}

func (t terminal) Password() (string, error) {
	return t.secret("Two-step verification password: ")
}
