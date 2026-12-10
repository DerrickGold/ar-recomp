package main

import (
	"errors"
	"flag"
	"fmt"
	"os"

	"github.com/DerrickGold/snesrecomp-go/internal/upd77c25"
)

// translateDsp1 writes the C translation of a player's DSP-1 firmware image.
// The output is derived from the image and belongs with the generated game
// code: built locally, never committed or shared.
func translateDsp1(args []string) error {
	flags := flag.NewFlagSet("dsp1", flag.ContinueOnError)
	firmware := flags.String("firmware", "", "8192-byte uPD77C25 image: 2048 program words, then 1024 data words")
	out := flags.String("out", "", "C file to write")
	layout := flags.String("layout", "detect", "byte order of the image's words: detect, little or big")
	nativeCommands := flags.Bool("native-commands", false, "specialize statically proven DSP-1 command phases")
	if err := flags.Parse(args); err != nil {
		return err
	}
	if *firmware == "" || *out == "" || flags.NArg() != 0 {
		return errors.New("dsp1 needs --firmware IMAGE and --out FILE.c")
	}
	image, err := os.ReadFile(*firmware)
	if err != nil {
		return err
	}
	var program *upd77c25.Program
	switch *layout {
	case "detect":
		var bigEndian bool
		if program, bigEndian, err = upd77c25.DecodeDetect(image); err == nil && bigEndian {
			*layout = "big"
		} else if err == nil {
			*layout = "little"
		}
	case "little", "big":
		program, err = upd77c25.Decode(image, *layout == "big")
	default:
		return fmt.Errorf("unknown --layout %q", *layout)
	}
	if err != nil {
		return err
	}
	source, summary := upd77c25.TranslateWithOptions(program, image, upd77c25.TranslateOptions{NativeCommands: *nativeCommands})
	if err := os.WriteFile(*out, []byte(source), 0o644); err != nil {
		return err
	}
	fmt.Fprintf(os.Stderr, "v2regen: dsp1: %s-endian image %s: %d reachable words, %d waits for the host, %d resume points; flags formed at %d of %d ALU words\n",
		*layout, summary.ImageSHA256[:12], summary.Reachable, summary.Waits, summary.Entries,
		summary.AluWords-summary.FlagsSkipped, summary.AluWords)
	if *nativeCommands {
		fmt.Fprintf(os.Stderr, "v2regen: dsp1: %d native command phases (other phases use the generic translation)\n", summary.NativePhases)
	}
	return nil
}
