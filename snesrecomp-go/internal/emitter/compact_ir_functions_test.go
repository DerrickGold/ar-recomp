package emitter

import (
	"fmt"
	"strings"
	"testing"
)

func irSharingFixture(name string, pc uint32, immediate uint32) string {
	return fmt.Sprintf(`RecompReturn %[1]s(CpuState *cpu) {
  uint32 _entry_context = sr_function_enter(cpu, "%[1]s", 0x%08[2]Xu, 0u);
  uint16 _entry_s = (uint16)_entry_context;
  uint8 _hrv = (uint8)(_entry_context >> 16);
  L_%04[3]X_M1X1:
    cpu_trace_block(cpu, 0x%06[4]X);
    WatchdogCheck();
    uint16 _v1 = 0x%04[6]Xu;
    cpu_write16(cpu, 0x7e, (uint16)0x008000u, _v1);
    cpu_write16(cpu, 0x7e, (uint16)0x008000u, _v1);
    cpu_write16(cpu, 0x7e, (uint16)0x008000u, _v1);
    cpu_write16(cpu, 0x7e, (uint16)0x008000u, _v1);
    cpu_write16(cpu, 0x7e, (uint16)0x008000u, _v1);
    cpu_write16(cpu, 0x7e, (uint16)0x008000u, _v1);
    cpu_write16(cpu, 0x7e, (uint16)0x008000u, _v1);
    { return sr_return_native(cpu, _entry_s, _hrv, 0x%06[5]Xu, "%[1]s", -1, NULL, 0u); }
  RecompStackPop();
  return RECOMP_RETURN_NORMAL;
}
`, name, pc|0x03000000, uint16(pc), pc, pc+3, immediate)
}

func TestIRRoutineSharingRelocatesOnlySiteOperands(t *testing.T) {
	entries := []string{"bank_00_8000_M1X1", "bank_01_8100_M1X1", "bank_01_8200_M1X1"}
	units := map[string]string{
		"a.c": irSharingFixture(entries[0], 0x008000, 0xa3),
		"b.c": irSharingFixture(entries[1], 0x018100, 0xa3),
		"c.c": irSharingFixture(entries[2], 0x018200, 0xa3),
	}
	unclassified := units["c.c"]
	shapes := CompactRoutineIndex{
		entries[0]: {exact: "same", template: "template"},
		entries[1]: {exact: "same", template: "template"},
	}
	_, shared, stats := ShareCompactIRFunctions(units, true, shapes)
	if stats.Bodies != 1 || stats.Entries != 2 || units["c.c"] != unclassified {
		t.Fatalf("expected exactly the two IR-approved entries to fold: %+v", stats)
	}
	for _, want := range []string{
		"cpu_trace_block(cpu, (owner_entry & 0xFFFFFFu))",
		"sr_return_native(cpu, _entry_s, _hrv, (owner_entry & 0xFFFFFFu) + 0x3u",
		"cpu_write16(cpu, 0x7e, (uint16)0x008000u, _value0)",
	} {
		if !strings.Contains(shared, want) {
			t.Fatalf("wrong code-site or data operand. Missing %q in:\n%s", want, shared)
		}
	}
	if !strings.Contains(units["a.c"], "0x03008000u") || !strings.Contains(units["b.c"], "0x03018100u") {
		t.Fatalf("shipping wrappers lost their original PCs: %v", units)
	}
}

func TestIRRoutineSharingCarriesTypedOperandRecords(t *testing.T) {
	a, b := "bank_00_8000_M1X1", "bank_01_8100_M1X1"
	units := map[string]string{
		"a.c": irSharingFixture(a, 0x008000, 0xa3),
		"b.c": irSharingFixture(b, 0x018100, 0x8010),
	}
	shape := CompactRoutineIndex{a: {exact: "a", template: "same"}, b: {exact: "b", template: "same"}}
	header, helper, stats := ShareCompactIRFunctions(units, false, shape)
	if stats.Bodies != 1 || stats.Entries != 2 || !strings.Contains(header, "uint16 v0;") {
		t.Fatalf("expected a single 16-bit operand record: %+v\n%s", stats, header)
	}
	if !strings.Contains(helper, "((unsigned int)args->v0)") || !strings.Contains(helper, "(uint16)((unsigned int)0x008000u)") {
		t.Fatalf("lost the type or fixed operand in:\n%s", helper)
	}
	if !strings.Contains(units["a.c"], "routine_args = {0x00A3u}") ||
		!strings.Contains(units["b.c"], "routine_args = {0x8010u}") {
		t.Fatalf("different decoded operands were lost: %v", units)
	}
}
