package main

import (
	"context"
	"errors"
	"fmt"
	"io"
	"log"
	"os"
	"os/signal"
	"syscall"
)

func main() {
	log.SetOutput(io.Discard)
	ctx := context.Background()
	if len(os.Args) > 1 && os.Args[1] == "login" {
		var cancel context.CancelFunc
		ctx, cancel = signal.NotifyContext(ctx, os.Interrupt, syscall.SIGTERM)
		defer cancel()
	}
	if err := run(ctx, os.Args[1:]); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func run(ctx context.Context, args []string) error {
	switch {
	case len(args) == 1 && args[0] == "serve":
		backends, status := connectAccounts(ctx)
		defer backends.close()
		return serve(ctx, os.Stdin, os.Stdout, backends, status)
	case len(args) == 1 && args[0] == "login":
		return login(ctx, false)
	case len(args) == 2 && args[0] == "login" && args[1] == "--phone":
		return login(ctx, true)
	default:
		return errors.New("usage: visk-telegram serve | login [--phone]")
	}
}
