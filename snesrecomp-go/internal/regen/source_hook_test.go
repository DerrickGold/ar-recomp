package regen

import (
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/config"
)

func TestSourceHookChangesEntryObligation(t *testing.T) {
	cfg := &config.Config{
		HLEFunctionsIf: map[uint16]config.HLEFunctionIf{
			0x8123: {Function: "Hook", Predicate: "Admit"},
		},
	}
	if got := entryHLEObligations(cfg, 0x8123); len(got) != 1 || got[0] != "hle_func_if:Hook:Admit" {
		t.Fatal(got)
	}
	hook := cfg.HLEFunctionsIf[0x8123]
	hook.SourceAware = true
	cfg.HLEFunctionsIf[0x8123] = hook
	if got := entryHLEObligations(cfg, 0x8123); len(got) != 1 || got[0] != "hle_func_if:Hook:Admit:source" {
		t.Fatal(got)
	}
}
