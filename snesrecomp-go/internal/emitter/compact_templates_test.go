package emitter

import (
	"fmt"
	"strings"
	"testing"
)

func TestShareCompactBlocksKeepsLocalBranchesAndPacksVaryingValues(t *testing.T) {
	block := func(pc, dst, operand int) string {
		body := fmt.Sprintf("  L_%04X_M1X1:\n    cpu_trace_block(cpu, 0x%06X);\n    WatchdogCheck();\n", pc, pc)
		// Only one hardware address varies. The other addresses are part of
		// the common template and must stay out of each site's payload.
		for i := 0; i < 12; i++ {
			address := 0x2100 + i
			if i == 3 {
				address = operand
			}
			body += fmt.Sprintf("    cpu_write8(cpu, 0x00, (uint16)(0x%04X), cpu->A);\n", address)
		}
		return body + fmt.Sprintf("    if (cpu->_flag_Z == 0) { goto L_%04X_M1X1; }\n    goto L_%04X_M1X1; /* fall-through */\n}\n", dst, dst+1)
	}
	a, b := block(0x8000, 0x8100, 0x420b), block(0x8300, 0x8400, 0x420c)
	units := map[string]string{"bank00_v2.c": a, "bank01_v2.c": b}
	header, support := ShareCompactBlocks(units)
	if strings.Count(header, "typedef struct ") != 1 || strings.Count(header, "uint16 v") != 2 {
		t.Fatal(header)
	}
	if strings.Count(support, "NOINLINE void sr_compact_block_") != 1 ||
		!strings.Contains(support, "cpu_write8(cpu, 0x00, (uint16)(0x2100), cpu->A)") {
		t.Fatal(support)
	}
	for file, want := range map[string][]string{
		"bank00_v2.c": {"{0x008000, 0x420B}", "goto L_8100_M1X1", "goto L_8101_M1X1"},
		"bank01_v2.c": {"{0x008300, 0x420C}", "goto L_8400_M1X1", "goto L_8401_M1X1"},
	} {
		for _, fragment := range want {
			if !strings.Contains(units[file], fragment) {
				t.Errorf("%s lost %s:\n%s", file, fragment, units[file])
			}
		}
	}
}

func TestShareCompactFunctionsKeepsVariantIdentity(t *testing.T) {
	routine := func(name, mode, entry string) string {
		body := fmt.Sprintf("RecompReturn %s(CpuState *cpu) {\n  uint32 _entry_context = sr_function_enter(cpu, %q, %s, 0u);\n", name, name, entry)
		body += fmt.Sprintf("  goto L_8000_%s;\n  L_8000_%s:\n", mode, mode)
		for i := 0; i < 10; i++ {
			body += fmt.Sprintf("    cpu_write8(cpu, 0x00, (uint16)(0x%04X), cpu->A);\n", 0x2100+i)
		}
		return body + "    RecompStackPop();\n    return RECOMP_RETURN_NORMAL;\n}\n"
	}
	a, b := routine("F_M0X0", "M0X0", "0x00008000u"), routine("F_M0X1", "M0X1", "0x02008000u")
	units := map[string]string{"a.c": a, "b.c": b}
	_, body := ShareCompactFunctions(units)
	if strings.Count(body, "NOINLINE RecompReturn sr_compact_function_") != 1 ||
		!strings.Contains(body, "sr_function_enter(cpu, owner_name, owner_entry, 0u)") {
		t.Fatal(body)
	}
	for file, want := range map[string]string{"a.c": `cpu, "F_M0X0", 0x00008000u`, "b.c": `cpu, "F_M0X1", 0x02008000u`} {
		if !strings.Contains(units[file], want) {
			t.Fatal(units[file])
		}
	}
	changed := strings.Replace(b, "0x2104", "0x2114", 1)
	units = map[string]string{"a.c": a, "b.c": changed}
	if _, body = ShareCompactFunctions(units); body != "" {
		t.Fatal("different guest addresses were merged as identical functions")
	}
}

func TestCompactFunctionsSelectDifferentWidthOperations(t *testing.T) {
	same := "sr_compact_op_" + strings.Repeat("a", 24)
	variable := func(i int) string {
		return "sr_compact_op_" + strings.Repeat(fmt.Sprintf("%x", i), 24)
	}
	routine := func(m, x int) string {
		mode := m | x<<1
		name := fmt.Sprintf("R_M%dX%d", m, x)
		body := fmt.Sprintf("RecompReturn %s(CpuState *cpu) {\n  uint32 _entry_context = sr_function_enter(cpu, %q, 0x%08Xu, 0u);\n", name, name, mode<<24|0x8000)
		body += fmt.Sprintf("  L_8000_M%dX%d:\n    cpu_trace_block(cpu, 0x008000);\n", m, x)
		for i := 0; i < 8; i++ {
			body += fmt.Sprintf("    %s(cpu, 0x01u);\n", same)
		}
		body += fmt.Sprintf("    %s(cpu, 0x12u);\n    %s(cpu, 0x34u);\n", variable(mode), variable(mode))
		return body + "    RecompStackPop();\n    return RECOMP_RETURN_NORMAL;\n}\n"
	}

	units := map[string]string{"a.c": routine(0, 0), "b.c": routine(1, 0) + routine(0, 1) + routine(1, 1)}
	_, body := ShareCompactFunctions(units)
	if strings.Count(body, "NOINLINE RecompReturn sr_compact_function_") != 1 ||
		strings.Count(body, "switch (_compact_mode)") != 1 ||
		strings.Count(body, same+"(cpu") != 8 {
		t.Fatal(body)
	}
	for mode, word := range []string{"0x00008000u", "0x01008000u", "0x02008000u", "0x03008000u"} {
		if !strings.Contains(units["a.c"]+units["b.c"], word) ||
			strings.Count(body, variable(mode)+"(cpu") != 2 {
			t.Fatalf("lost M/X mode %d: %s", mode, body)
		}
	}

	changed := strings.Replace(routine(1, 1), "cpu_trace_block(cpu, 0x008000)", "cpu_trace_block(cpu, 0x008001)", 1)
	units = map[string]string{"a.c": routine(0, 0), "b.c": changed}
	if _, body = ShareCompactFunctions(units); body != "" {
		t.Fatal("merged functions with different traced instruction addresses")
	}
}
