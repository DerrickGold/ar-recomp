package emitter

import (
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/codegen"
)

func TestCompactSpecializesProvenRegisterWritesAndWRAMReads(t *testing.T) {
	data := []byte{
		0xa9, 0x01, // lda #$01 from unproven entry mode
		0xc2, 0x30, // rep #$30
		0xa9, 0x00, 0x01, // lda #$0100
		0x5b,       // tcd
		0xa5, 0x10, // lda $10, proven physical WRAM
		0xe2, 0x30, // sep #$30
		0xbf, 0xff, 0x1e, 0x80, // lda $801eff,x, entire indexed range is WRAM
		0xa2, 0x40, // ldx #$40, zero-extended in either mode
		0xaf, 0x10, 0x42, 0x80, // lda $804210, RDNMI bus and live M fallback
		0x60,
	}
	baseline := emitTestFunction(t, data, FunctionOptions{Name: "Caller", RdnmiReadSites: true})
	for _, forbidden := range []string{"sr_read_wram", "sr_write_a8_proven", "cpu_write_a16"} {
		if strings.Contains(baseline, forbidden) {
			t.Fatalf("non-compact output uses %s:\n%s", forbidden, baseline)
		}
	}
	context := codegen.NewContext()
	context.NativeHotPaths = true
	context.Compact = codegen.NewCompactCatalog()
	source := emitTestFunction(t, data, FunctionOptions{Name: "Caller", Codegen: context, RdnmiReadSites: true})
	_, support := context.Compact.Sources(nil)
	all := source + "\n" + support
	for _, want := range []string{"sr_read_wram16", "sr_read_wram8", "sr_write_a8_proven", "cpu_write_a16", "cpu_write_x16", "cpu_read8_at", "cpu_write_a_m"} {
		if !strings.Contains(all, want) {
			t.Errorf("missing %s in compact output:\n%s", want, all)
		}
	}
}

func TestCompactSpecializationKeepsPackedRecordsStable(t *testing.T) {
	data := []byte{0xe2, 0x30, 0xa9, 0x40, 0xaf, 0x10, 0x00, 0x80, 0x60}
	context := codegen.NewContext()
	context.NativeHotPaths = true
	context.Compact = codegen.NewProfiledCompactCatalog(map[uint32]struct{}{0x008100: {}})
	source := emitTestFunction(t, data, FunctionOptions{Name: "Packed", Codegen: context})
	_, support := context.Compact.Sources(nil)
	if !strings.Contains(source, "sr_compact_run_block(") ||
		!strings.Contains(support, "cpu_write_a_m(") ||
		strings.Contains(support, "sr_write_a8_proven(") ||
		strings.Contains(support, "sr_read_wram8(") {
		t.Fatal("native specialization changed the packed record path")
	}
}
