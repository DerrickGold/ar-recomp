package emitter

import (
	"fmt"
	"strings"
	"testing"
)

func compactRegionFixture(name, mode, word string, extraEntry bool) string {
	var source strings.Builder
	fmt.Fprintf(&source, "RecompReturn %s(CpuState *cpu) {\n  uint32 _entry_context = sr_function_enter(cpu, %q, %s, 0u);\n", name, name, word)
	source.WriteString("  uint16 _entry_s = (uint16)_entry_context;\n  uint8 _hrv = (uint8)(_entry_context >> 16);\n")
	fmt.Fprintf(&source, "  L_8000_%s:\n", mode)
	if extraEntry {
		fmt.Fprintf(&source, "    if (cpu->_flag_C == 0) { goto L_8030_%s; }\n", mode)
	}
	fmt.Fprintf(&source, "    goto L_8010_%s;\n", mode)
	fmt.Fprintf(&source, "  L_8010_%s:\n    cpu_trace_block(cpu, 0x008010);\n", mode)
	for i := 0; i < 10; i++ {
		fmt.Fprintf(&source, "    cpu_write8(cpu, 0, (uint16)0x%04x, cpu->A);\n", 0x21ff-i)
	}
	fmt.Fprintf(&source, "    if (cpu->_flag_N == 1) { goto L_8030_%s; }\n    goto L_8020_%s;\n", mode, mode)
	fmt.Fprintf(&source, "  L_8020_%s:\n    cpu_trace_block(cpu, 0x008020);\n    goto L_8010_%s;\n", mode, mode)
	fmt.Fprintf(&source, "  L_8030_%s:\n    cpu_trace_block(cpu, 0x008030);\n", mode)
	fmt.Fprintf(&source, "    { return sr_return_native(cpu, _entry_s, _hrv, 0x008030u, %q, -1, NULL, 0u); }\n", name)
	source.WriteString("  RecompStackPop();\n  return RECOMP_RETURN_NORMAL;\n}\n")
	return source.String()
}

func TestShareCompactRegionsPreservesLoopAndOwner(t *testing.T) {
	first := compactRegionFixture("First_M0X0", "M0X0", "0x00008000u", false)
	second := compactRegionFixture("Second_M0X1", "M0X1", "0x02008000u", false)
	// Keep the function entries distinct so factoring happens below them.
	second = strings.Replace(second, "    goto L_8010_M0X1;\n  L_8010_M0X1:", "    cpu->_flag_C = 1;\n    goto L_8010_M0X1;\n  L_8010_M0X1:", 1)
	units := map[string]string{"a.c": first, "b.c": second}
	header, support := ShareCompactRegions(units)
	if strings.Count(header, "sr_compact_region_") != 1 ||
		strings.Count(support, "cpu_trace_block(cpu, 0x008010)") != 1 ||
		!strings.Contains(support, "goto L_shared_0;") ||
		!strings.Contains(support, "0x008030u, owner_name, -1") ||
		strings.Contains(support, "sr_function_enter(") {
		t.Fatalf("shared region lost its loop, block history or return context:\n%s", support)
	}
	for file, owner := range map[string]string{"a.c": "First_M0X0", "b.c": "Second_M0X1"} {
		code := units[file]
		if !strings.Contains(code, "sr_function_enter(cpu, "+fmt.Sprintf("%q", owner)) ||
			!strings.Contains(code, "(cpu, _entry_s, _hrv, "+fmt.Sprintf("%q", owner)+");") ||
			strings.Contains(code, "  L_8030_") {
			t.Fatalf("%s lost its original owner or includes an extracted label:\n%s", file, code)
		}
	}
}

func TestShareCompactRegionsRejectsOutsidePredecessorsAndLocals(t *testing.T) {
	first := compactRegionFixture("First_M0X0", "M0X0", "0x00008000u", false)
	second := compactRegionFixture("Second_M0X1", "M0X1", "0x02008000u", true)
	units := map[string]string{"a.c": first, "b.c": second}
	if _, body := ShareCompactRegions(units); body != "" || units["a.c"] != first || units["b.c"] != second {
		t.Fatal("shared a region with an alternate incoming edge")
	}
	if compactRegionBlockSafe("    cpu_write8(cpu, 0, 0x80, _external);\n    goto L_8010_M0X0;\n") {
		t.Fatal("moved a read of an owner-local C value")
	}
	if compactRegionBlockSafe("    goto *_target;\n    goto L_8010_M0X0;\n") {
		t.Fatal("moved an opaque C branch")
	}
}
