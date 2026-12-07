package tooling

import (
	"bytes"
	"encoding/json"
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/config"
)

func TestSourceHookObligationReports(t *testing.T) {
	cfg := &config.Config{
		Entries: []config.Entry{
			{Name: "bank_00_8123", Start: 0x8123, EntryMX: config.MX{M: 0, X: 1}},
		},
		HLEFunctionsIf: map[uint16]config.HLEFunctionIf{
			0x8123: {Function: "Hook", Predicate: "Admit", SourceAware: true},
		},
	}
	banks := []shadowBank{{ID: 0, Config: cfg}}
	if got := shadowEntryHLEObligations(cfg, 0x8123); len(got) != 1 || got[0] != "hle_func_if:Hook:Admit:source" {
		t.Fatal(got)
	}
	report := analyzeShadowEntryAblation(make([]byte, 0x8000), banks, nil)
	if len(report.HLEObligations) != 1 || !report.HLEObligations[0].SourceAware {
		t.Fatal(report.HLEObligations)
	}
	data, err := json.Marshal(report)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Contains(data, []byte(`"source_aware":true`)) {
		t.Fatal(string(data))
	}
	var output bytes.Buffer
	if err := WriteShadowReport(&output, ShadowReport{EntryAblation: report}, "text", true); err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(output.String(), "source_aware=true") {
		t.Fatal(output.String())
	}
}
