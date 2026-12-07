package regen

import (
	"fmt"
	"os"
	"path/filepath"
	"reflect"
	"regexp"
	"strings"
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
	hook.StandaloneEntry = true
	cfg.HLEFunctionsIf[0x8123] = hook
	if got := entryHLEObligations(cfg, 0x8123); len(got) != 1 || got[0] != "hle_func_if:Hook:Admit:source:entry=standalone" {
		t.Fatal(got)
	}
	hook.StandaloneEntry = false
	cfg.HLEFunctionsIf[0x8123] = hook
	if got := entryHLEObligations(cfg, 0x8123); len(got) != 1 || got[0] != "hle_func_if:Hook:Admit:source" {
		t.Fatal("default identity changed", got)
	}
}

func TestStandaloneEntryHookKeepsClosure(t *testing.T) {
	dir := t.TempDir()
	romPath := filepath.Join(dir, "fixture.sfc")
	image := make([]byte, 0x8000)
	copy(image, []byte{0xa9, 0x8f, 0, 0x02, 0, 0x20, 0, 0x81, 0x60})
	copy(image[0x100:], []byte{0xe6, 0x20, 0x60})
	if err := os.WriteFile(romPath, image, 0600); err != nil {
		t.Fatal(err)
	}
	const base = "bank = 00\nfunc Parent 8000 entry_mx:0,0\n" +
		"func SuffixCop 8003 entry_mx:0,0\nfunc SuffixReturn 8008 entry_mx:0,0\n" +
		"func Child 8100 entry_mx:0,0\n"
	var control Report
	var controlFiles map[string]string
	definitionRE := regexp.MustCompile(`(?m)^RecompReturn ([A-Za-z_][A-Za-z_0-9]*)\(CpuState \*cpu\) \{`)
	for _, guarded := range []bool{false, true} {
		label := map[bool]string{false: "baseline", true: "standalone"}[guarded]
		cfgDir, out := filepath.Join(dir, label, "cfg"), filepath.Join(dir, label, "gen")
		if err := os.MkdirAll(cfgDir, 0700); err != nil {
			t.Fatal(err)
		}
		text := base
		if guarded {
			text += "hle_func_if 8003 Hook Admit source entry=standalone\n" +
				"hle_func_if 8008 Hook Admit source entry=standalone\n"
		}
		cfgPath := filepath.Join(cfgDir, "bank00.cfg")
		if err := os.WriteFile(cfgPath, []byte(text), 0600); err != nil {
			t.Fatal(err)
		}
		report, err := Run(Options{ROMPath: romPath, ConfigDir: cfgDir, OutputDir: out, Jobs: 1, AllowStubs: true})
		if err != nil {
			t.Fatal(err)
		}
		files := make(map[string]string)
		if err := filepath.WalkDir(out, func(path string, entry os.DirEntry, err error) error {
			if err != nil || entry.IsDir() {
				return err
			}
			data, err := os.ReadFile(path)
			if err != nil {
				return err
			}
			rel, err := filepath.Rel(out, path)
			files[filepath.ToSlash(rel)] = string(data)
			return err
		}); err != nil {
			t.Fatal(err)
		}
		body := files["bank00_v2.c"]
		definitions := definitionRE.FindAllStringSubmatch(body, -1)
		if len(definitions) == 0 || files["dispatch_v2.c"] == "" {
			t.Fatal("missing actual complete-definition/dispatch inventory")
		}
		t.Logf("%s complete definitions/variants: %v; final entries=%d functions=%d", label, definitions, report.FinalEntries, report.Functions)
		actual, err := os.ReadFile(cfgPath)
		if err != nil || string(actual) != text {
			t.Fatal("regeneration mutated authored configuration", err)
		}
		// The guard is the sole allowed emitted difference; this compares every
		// complete definition, variant, parent instruction and dispatch byte.
		if guarded {
			for _, pc := range []uint16{0x8003, 0x8008} {
				guard := fmt.Sprintf("  const RecompCompiledEntry _compiled_entry = {0x%06Xu, 0, 0};\n", pc) +
					"  extern RecompReturn Hook(CpuState *cpu, RecompCompiledEntry source);\n" +
					"  extern bool Admit(CpuState *cpu, RecompCompiledEntry source);\n" +
					"  if (Admit(cpu, _compiled_entry)) {\n" +
					"    RecompReturn _r = Hook(cpu, _compiled_entry);\n" +
					"    RecompStackPop();\n" +
					"    return cpu_finish_hle_return(cpu, _r, _entry_s, _hrv);\n  }\n"
				if strings.Count(body, guard) != 1 {
					t.Fatalf("standalone $%04X guard/fallback wrapper missing", pc)
				}
				body = strings.Replace(body, guard, "", 1)
			}
			files["bank00_v2.c"] = body
			if !reflect.DeepEqual(files, controlFiles) {
				t.Fatal("standalone guard changed emitted closure/definitions/dispatch or parent decode")
			}
			if report.SemanticSourceSHA256 == control.SemanticSourceSHA256 {
				t.Fatal("guarded output was not measured")
			}
			comparable, want := report, control
			comparable.Elapsed, want.Elapsed = 0, 0
			comparable.SemanticSourceSHA256, want.SemanticSourceSHA256 = "", ""
			if !reflect.DeepEqual(comparable, want) {
				t.Fatalf("standalone guard changed closure report:\n%+v\n%+v", comparable, want)
			}
		} else {
			control, controlFiles = report, files
		}
	}
}
