package main

import (
	"fmt"
	"os"

	"app.premote/tailnet/internal/phonecli"
)

func main() {
	runner, err := phonecli.New()
	if err == nil {
		err = runner.Run(os.Args[1:])
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
