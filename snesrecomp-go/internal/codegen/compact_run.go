package codegen

import (
	"fmt"
	"sort"
	"strconv"
	"strings"

	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

type compactRunArg struct {
	width int
	value uint32
}

// CompactRunOp is one complete lowered instruction with its integer operands
// separated from its executable template.
type CompactRunOp struct {
	key, body string
	args      []compactRunArg
}

func BuildCompactRunOp(ops []ir.Op) (CompactRunOp, bool) {
	body, operands, ok := compactInstructionTemplate(ops, true)
	if !ok || len(ops) == 0 {
		return CompactRunOp{}, false
	}
	operation := CompactRunOp{body: body}
	key := body
	for _, operand := range operands {
		value, err := strconv.ParseUint(strings.TrimSuffix(operand.value, "u"), 0, 32)
		if err != nil {
			return CompactRunOp{}, false
		}
		var width int
		switch operand.ctype {
		case "uint8":
			width = 1
		case "uint16":
			width = 2
		case "uint32":
			width = 4
		default:
			return CompactRunOp{}, false
		}
		operation.args = append(operation.args, compactRunArg{width, uint32(value)})
		key += " " + operand.ctype
	}
	operation.key = compactSymbol("run_op", key)
	return operation, true
}

type compactRun struct {
	ops []CompactRunOp
	pc  *uint32
}

// CompactRun records a sequence of lowered instructions and optionally the
// block PC whose history entry and watchdog check must run before them.
func (catalog *CompactCatalog) CompactRun(ops []CompactRunOp, pc *uint32) string {
	var key strings.Builder
	if pc != nil {
		fmt.Fprintf(&key, "pc:%06x\n", *pc)
	}
	for _, op := range ops {
		key.WriteString(op.key)
		for _, operand := range op.args {
			fmt.Fprintf(&key, ":%x", operand.value)
		}
		key.WriteByte('\n')
	}
	name := compactSymbol("sequence", key.String())
	catalog.mu.Lock()
	catalog.runs[name] = compactRun{ops, pc}
	catalog.mu.Unlock()
	if pc != nil {
		return fmt.Sprintf("sr_compact_run_block(cpu, %s);", name)
	}
	return fmt.Sprintf("sr_compact_run(cpu, %s);", name)
}

func (catalog *CompactCatalog) writeCompactRuns(h, c *strings.Builder, used map[string]bool) {
	var names []string
	operations := make(map[string]CompactRunOp)
	counts := make(map[string]int)
	for name, run := range catalog.runs {
		if used != nil && !used[name] {
			continue
		}
		names = append(names, name)
		for _, op := range run.ops {
			operations[op.key] = op
			counts[op.key]++
		}
	}
	if len(names) == 0 {
		return
	}
	sort.Strings(names)
	keys := make([]string, 0, len(operations))
	for key := range operations {
		keys = append(keys, key)
	}
	sort.Slice(keys, func(i, j int) bool {
		a, b := keys[i], keys[j]
		if counts[a] != counts[b] {
			return counts[a] > counts[b]
		}
		return a < b
	})
	// Record IDs 0 and 1 end a run and enter a guest block. The 255
	// escape carries a 16-bit ID, keeping the most common templates at
	// one byte. All multibyte record fields are little-endian.
	ids := make(map[string]uint32, len(keys))
	for i, key := range keys {
		ids[key] = uint32(i + 2)
	}
	h.WriteString("void sr_compact_run(CpuState *cpu, const uint8 *code);\n")
	h.WriteString("#define sr_compact_run_block sr_compact_run\n")
	for _, name := range names {
		run := catalog.runs[name]
		var bytes []byte
		if run.pc != nil {
			pc := *run.pc
			bytes = append(bytes, 1, byte(pc), byte(pc>>8), byte(pc>>16))
		}
		for _, operation := range run.ops {
			id := ids[operation.key]
			if id < 255 {
				bytes = append(bytes, byte(id))
			} else {
				bytes = append(bytes, 255, byte(id), byte(id>>8))
			}
			for _, operand := range operation.args {
				for i := 0; i < operand.width; i++ {
					bytes = append(bytes, byte(operand.value>>uint(8*i)))
				}
			}
		}
		bytes = append(bytes, 0)
		fmt.Fprintf(h, "extern const uint8 %s[%d];\n", name, len(bytes))
		fmt.Fprintf(c, "const uint8 %s[%d] = {", name, len(bytes))
		for i, value := range bytes {
			if i%16 == 0 {
				c.WriteString("\n    ")
			}
			fmt.Fprintf(c, "0x%02x,", value)
		}
		c.WriteString("\n};\n")
	}
	c.WriteString(`
static inline uint32 sr_compact_read_operand(const uint8 *p, unsigned bytes) {
    uint32 value = p[0];
    if (bytes >= 2) value |= (uint32)p[1] << 8;
    if (bytes >= 3) value |= (uint32)p[2] << 16;
    if (bytes == 4) value |= (uint32)p[3] << 24;
    return value;
}

NOINLINE void sr_compact_run(CpuState *cpu, const uint8 *code) {
    for (;;) {
        unsigned opcode = *code++;
`)
	if len(keys) >= 254 {
		c.WriteString(`        if (opcode == 255) {
            opcode = sr_compact_read_operand(code, 2);
            code += 2;
        }
`)
	}
	c.WriteString(`        switch (opcode) {
        case 0: return;
        case 1: {
            uint32 pc = sr_compact_read_operand(code, 3);
            code += 3;
            cpu_trace_block(cpu, pc);
            WatchdogCheck();
            break;
        }
`)
	for i, key := range keys {
		operation := operations[key]
		fmt.Fprintf(c, "        case %d: {\n", i+2)
		for arg, operand := range operation.args {
			fmt.Fprintf(c, "            uint%d _operand%d = sr_compact_read_operand(code, %d);\n",
				8*operand.width, arg, operand.width)
			fmt.Fprintf(c, "            code += %d;\n", operand.width)
		}
		for _, line := range strings.Split(operation.body, "\n") {
			fmt.Fprintf(c, "            %s\n", line)
		}
		c.WriteString("            break;\n        }\n")
	}
	c.WriteString("        default: return;\n        }\n    }\n}\n")
}
