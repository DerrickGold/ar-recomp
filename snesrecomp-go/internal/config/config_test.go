package config

import (
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestLoadRepresentativeConfig(t *testing.T) {
	path := filepath.Join(t.TempDir(), "bank01.cfg")
	text := `
bank = 1
auto_vectors
cop_dispatch GameCop
func Foo 8123 end:8234 entry_mx:0,1 exit_mx:1,0 tail_call:9000 entry_s_offset:-2
name 018999 NamedTarget
indirect_dispatch B8C0 26 idx:A tables:B8D0 transfer:call ret:B8C2 sep:20
rts_dispatch 9000 9010 9020
hle_func 8123 HostFoo
hle_func_if 8234 HostConditional HostConditionalEnabled
force_variant_at 018155 0 1
exit_mx_at 018888 1 0
data_region 01 A000 A100
exclude_range B000 B100
`
	if err := os.WriteFile(path, []byte(text), 0o600); err != nil {
		t.Fatal(err)
	}
	cfg, err := Load(path)
	if err != nil {
		t.Fatal(err)
	}
	if cfg.Bank != 1 || len(cfg.Entries) != 2 {
		t.Fatalf("bank/entries mismatch: bank=%d entries=%d", cfg.Bank, len(cfg.Entries))
	}
	entry := cfg.Entries[0]
	if cfg.CopDispatch != "GameCop" {
		t.Fatalf("COP adapter not retained: %#v", cfg.CopDispatch)
	}
	if entry.Name != "Foo" || entry.Start != 0x8123 || entry.End == nil || *entry.End != 0x8234 || entry.EntryMX != (MX{M: 0, X: 1}) {
		t.Fatalf("entry mismatch: %#v", entry)
	}
	if len(cfg.IndirectDispatch) != 1 || cfg.IndirectDispatch[0].IndexReg != "A" || cfg.IndirectDispatch[0].SEPMask != 0x20 || cfg.IndirectDispatch[0].Transfer != IndirectTransferCall {
		t.Fatalf("indirect dispatch mismatch: %#v", cfg.IndirectDispatch)
	}
	if len(cfg.RTSDispatch) != 1 || len(cfg.RTSDispatch[0].Targets) != 2 {
		t.Fatalf("RTS dispatch mismatch: %#v", cfg.RTSDispatch)
	}
	conditional := cfg.HLEFunctionsIf[0x8234]
	if conditional.Function != "HostConditional" || conditional.Predicate != "HostConditionalEnabled" {
		t.Fatalf("conditional HLE mismatch: %#v", conditional)
	}
}

func TestCopDispatchRejectsInvalidDeclarations(t *testing.T) {
	for _, declaration := range []string{
		"cop_dispatch", "cop_dispatch invalid-name", "cop_dispatch A B",
		"cop_dispatch A\ncop_dispatch B",
	} {
		path := filepath.Join(t.TempDir(), "bank00.cfg")
		if err := os.WriteFile(path, []byte("bank = 00\n"+declaration+"\n"), 0o600); err != nil {
			t.Fatal(err)
		}
		if _, err := Load(path); err == nil {
			t.Fatalf("accepted invalid declaration %q", declaration)
		}
	}
}

func TestIndirectDispatchRejectsContradictoryTransferAndReturn(t *testing.T) {
	path := filepath.Join(t.TempDir(), "bank00.cfg")
	if err := os.WriteFile(path, []byte("bank = 00\nindirect_dispatch 8498 19 idx:X tables:849B transfer:tail ret:849B\n"), 0o600); err != nil {
		t.Fatal(err)
	}
	_, err := Load(path)
	if err == nil || !strings.Contains(err.Error(), "transfer:tail cannot have ret:<pc>") {
		t.Fatalf("Load error = %v, want contradictory transfer/return diagnostic", err)
	}
}

func TestConditionalHLESourceQualifier(t *testing.T) {
	for _, tc := range []struct {
		name, suffix    string
		source, invalid bool
	}{
		{"ordinary", "", false, false},
		{"compiled source", " source", true, false},
		{"unknown qualifier", " live", false, true},
		{"duplicate qualifier", " source source", false, true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			path := filepath.Join(t.TempDir(), "bank00.cfg")
			if err := os.WriteFile(path, []byte("bank = 00\nhle_func_if 8123 Hook Admit"+tc.suffix+"\n"), 0600); err != nil {
				t.Fatal(err)
			}
			cfg, err := Load(path)
			if tc.invalid {
				if err == nil {
					t.Fatal("accepted malformed qualifier")
				}
				return
			}
			if err != nil {
				t.Fatal(err)
			}
			if cfg.HLEFunctionsIf[0x8123].SourceAware != tc.source {
				t.Fatal(cfg.HLEFunctionsIf)
			}
			data, err := json.Marshal(cfg)
			if err != nil {
				t.Fatal(err)
			}
			if strings.Contains(string(data), `"source_aware"`) != tc.source {
				t.Fatal(string(data))
			}
			var round Config
			if err := json.Unmarshal(data, &round); err != nil {
				t.Fatal(err)
			}
			if round.HLEFunctionsIf[0x8123] != cfg.HLEFunctionsIf[0x8123] {
				t.Fatal("lost source mode in JSON round trip")
			}
		})
	}
}

// family=<name> is valid only as the last field after source, once, with a
// lower-case C-like name; every other spelling names its line.
func TestConditionalHLEFamilyQualifier(t *testing.T) {
	for _, tc := range []struct {
		name, suffix, family string
		invalid              bool
	}{
		{"family after source", " source family=game_random", "game_random", false},
		{"digits and underscore", " source family=f2_x", "f2_x", false},
		{"family without source", " family=game_random", "", true},
		{"family before source", " family=game_random source", "", true},
		{"repeated family", " source family=a family=a", "", true},
		{"empty name", " source family=", "", true},
		{"upper-case name", " source family=GameRandom", "", true},
		{"leading digit", " source family=2random", "", true},
		{"leading underscore", " source family=_random", "", true},
		{"hyphen", " source family=game-random", "", true},
		{"other key", " source group=game_random", "", true},
		{"bare family", " source family", "", true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			path := filepath.Join(t.TempDir(), "bank00.cfg")
			if err := os.WriteFile(path, []byte("bank = 00\nhle_func_if 8123 Hook Admit"+tc.suffix+"\n"), 0600); err != nil {
				t.Fatal(err)
			}
			cfg, err := Load(path)
			if tc.invalid {
				if err == nil {
					t.Fatalf("accepted %q: %#v", tc.suffix, cfg.HLEFunctionsIf)
				}
				if !strings.Contains(err.Error(), path+":2:") {
					t.Fatalf("error does not name the line: %v", err)
				}
				return
			}
			if err != nil {
				t.Fatal(err)
			}
			got := cfg.HLEFunctionsIf[0x8123]
			want := HLEFunctionIf{Function: "Hook", Predicate: "Admit", SourceAware: true, Family: tc.family}
			if got != want {
				t.Fatalf("got %#v, want %#v", got, want)
			}
			data, err := json.Marshal(cfg)
			if err != nil {
				t.Fatal(err)
			}
			if !strings.Contains(string(data), `"family":"`+tc.family+`"`) {
				t.Fatal(string(data))
			}
			var round Config
			if err := json.Unmarshal(data, &round); err != nil {
				t.Fatal(err)
			}
			if round.HLEFunctionsIf[0x8123] != got {
				t.Fatal("lost family in JSON round trip")
			}
		})
	}
	if got := NativeFamilyMacro("game_random"); got != "SNESRECOMP_NATIVE_FAMILY_GAME_RANDOM" {
		t.Fatal(got)
	}
}

// A cfg without families marshals exactly as before the qualifier existed.
func TestConditionalHLEWithoutFamilyKeepsJSON(t *testing.T) {
	path := filepath.Join(t.TempDir(), "bank00.cfg")
	if err := os.WriteFile(path, []byte("bank = 00\nhle_func_if 8123 Hook Admit source\nhle_func_if 8200 Plain Gate\n"), 0600); err != nil {
		t.Fatal(err)
	}
	cfg, err := Load(path)
	if err != nil {
		t.Fatal(err)
	}
	data, err := json.Marshal(cfg.HLEFunctionsIf)
	if err != nil {
		t.Fatal(err)
	}
	want := `{"33059":{"function":"Hook","predicate":"Admit","source_aware":true},"33280":{"function":"Plain","predicate":"Gate"}}`
	if string(data) != want {
		t.Fatalf("JSON changed:\n got %s\nwant %s", data, want)
	}
}

func TestConditionalHLEStandaloneEntryQualifier(t *testing.T) {
	const declaration = "func Suffix 8123 end:8130 entry_mx:0,1 exit_mx:1,0 tail_call:9000 entry_s_offset:-2\n"
	const hook = "hle_func_if 8123 Hook Admit source entry=standalone\n"
	load := func(t *testing.T, text string) (*Config, error) {
		t.Helper()
		path := filepath.Join(t.TempDir(), "bank00.cfg")
		if err := os.WriteFile(path, []byte("bank = 00\n"+text), 0600); err != nil {
			t.Fatal(err)
		}
		return Load(path)
	}
	for _, tc := range []struct{ name, text string }{
		{"func before", declaration + hook},
		{"func after", hook + declaration},
	} {
		t.Run(tc.name, func(t *testing.T) {
			cfg, err := load(t, tc.text)
			if err != nil {
				t.Fatal(err)
			}
			want := HLEFunctionIf{Function: "Hook", Predicate: "Admit", SourceAware: true, StandaloneEntry: true}
			if cfg.HLEFunctionsIf[0x8123] != want || len(cfg.Entries) != 1 {
				t.Fatal("standalone hook changed authored declarations", cfg)
			}
			entry := cfg.Entries[0]
			if entry.Name != "Suffix" || entry.Start != 0x8123 || entry.End == nil || *entry.End != 0x8130 ||
				entry.EntryMX != (MX{M: 0, X: 1}) || entry.ExitMX == nil || *entry.ExitMX != (MX{M: 1, X: 0}) ||
				entry.TailCallPC == nil || *entry.TailCallPC != 0x9000 || entry.EntrySOffset != -2 {
				t.Fatalf("lost explicit func options: %+v", entry)
			}
			data, err := json.Marshal(want)
			if err != nil {
				t.Fatal(err)
			}
			if string(data) != `{"function":"Hook","predicate":"Admit","source_aware":true,"standalone_entry":true}` {
				t.Fatal(string(data))
			}
			var round HLEFunctionIf
			if err := json.Unmarshal(data, &round); err != nil || round != want {
				t.Fatal("lost standalone entry JSON round trip", round, err)
			}
			if _, intercepted := HLEEntryPoints(cfg)[0x8123]; intercepted {
				t.Fatal("standalone guard is a hard interception")
			}
		})
	}
	for _, suffix := range []string{
		"entry=standalone", "entry=standalone source", "source entry", "source entry=", "source entry=inline",
		"source entry=Standalone", "source source entry=standalone", "source entry=standalone entry=standalone",
		"source family=test entry=standalone", "source entry=standalone family=test",
	} {
		t.Run(suffix, func(t *testing.T) {
			if _, err := load(t, declaration+"hle_func_if 8123 Hook Admit "+suffix+"\n"); err == nil {
				t.Fatal("accepted malformed standalone qualifier")
			}
		})
	}
	for _, tc := range []struct{ name, text string }{
		{"missing func", hook},
		{"name only", "name 008123 Named\n" + hook},
		{"different func", "func Other 8124\n" + hook},
		{"repeated func", declaration + declaration + hook},
		{"conflicting func", declaration + "func Other 8123 entry_mx:1,0\n" + hook},
		{"repeated hook", declaration + hook + hook},
		{"default then standalone", declaration + "hle_func_if 8123 Other When\n" + hook},
		{"standalone then default", declaration + hook + "hle_func_if 8123 Other When\n"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			if _, err := load(t, tc.text); err == nil || !strings.Contains(err.Error(), ".cfg:") {
				t.Fatalf("expected line-specific standalone declaration error, got %v", err)
			}
		})
	}
	for _, replacement := range []string{"hle_func 8123 Other\n", "hle_spc_upload 8123 short\n", "hle_dispatch 8123 Other\n"} {
		for _, before := range []bool{false, true} {
			t.Run(strings.TrimSpace(replacement)+map[bool]string{false: " after", true: " before"}[before], func(t *testing.T) {
				text := declaration + hook + replacement
				if before {
					text = replacement + hook + declaration
				}
				if _, err := load(t, text); err == nil {
					t.Fatal("accepted competing standalone replacement")
				}
			})
		}
	}
	// Existing default/source/family encodings and declaration permissiveness stay.
	for _, tc := range []struct{ suffix, json string }{
		{"", `{"function":"Hook","predicate":"Admit"}`},
		{" source", `{"function":"Hook","predicate":"Admit","source_aware":true}`},
		{" source family=test", `{"function":"Hook","predicate":"Admit","source_aware":true,"family":"test"}`},
	} {
		cfg, err := load(t, "hle_func_if 8123 Hook Admit"+tc.suffix+"\n")
		if err != nil {
			t.Fatal(err)
		}
		data, err := json.Marshal(cfg.HLEFunctionsIf[0x8123])
		if err != nil || string(data) != tc.json {
			t.Fatalf("default JSON changed: %s (%v)", data, err)
		}
		var round HLEFunctionIf
		if err := json.Unmarshal(data, &round); err != nil || round.StandaloneEntry {
			t.Fatal("omitted false standalone mode did not round trip", err)
		}
		if _, intercepted := HLEEntryPoints(cfg)[0x8123]; !intercepted {
			t.Fatal("default hook lost its hard interception")
		}
	}
}
