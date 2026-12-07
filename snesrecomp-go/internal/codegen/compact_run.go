package codegen

import (
	"fmt"
	"math/bits"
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
		return fmt.Sprintf("sr_compact_run_block(cpu, %s, 0x%06Xu);", name, *pc&0xffffff)
	}
	return fmt.Sprintf("sr_compact_run(cpu, %s);", name)
}

func (catalog *CompactCatalog) writeCompactRuns(h, c *strings.Builder, used map[string]bool) {
	var names []string
	operations := make(map[string]CompactRunOp)
	counts := make(map[string]int)
	operandWidths := make(map[string][]int)
	for name, run := range catalog.runs {
		if used != nil && !used[name] {
			continue
		}
		names = append(names, name)
		for _, op := range run.ops {
			operations[op.key] = op
			counts[op.key]++
			widths, found := operandWidths[op.key]
			if !found {
				widths = make([]int, len(op.args))
				operandWidths[op.key] = widths
			}
			for i, operand := range op.args {
				widths[i] = max(widths[i], (bits.Len32(operand.value)+7)/8)
			}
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
	h.WriteString(`void sr_compact_run(CpuState *cpu, const uint8 *code);
#define sr_compact_run_block(cpu, code, pc) do { \
    cpu_trace_block((cpu), (pc)); \
    sr_compact_run((cpu), (code)); \
} while (0)
`)
	records := make(map[string]string, len(names))
	for _, name := range names {
		run := catalog.runs[name]
		var bytes []byte
		if run.pc != nil {
			bytes = append(bytes, 1)
		}
		for _, operation := range run.ops {
			id := ids[operation.key]
			if id < 255 {
				bytes = append(bytes, byte(id))
			} else {
				bytes = append(bytes, 255, byte(id), byte(id>>8))
			}
			for slot, operand := range operation.args {
				for i := 0; i < operandWidths[operation.key][slot]; i++ {
					bytes = append(bytes, byte(operand.value>>uint(8*i)))
				}
			}
		}
		records[name] = string(append(bytes, 0))
	}
	data, offsets := poolCompactRuns(records)
	fmt.Fprintf(h, "extern const uint8 sr_compact_run_data[%d];\n", len(data))
	for _, name := range names {
		pc := uint32(0xffffff)
		if run := catalog.runs[name]; run.pc != nil {
			pc = *run.pc & 0xffffff
		}
		// Stable per-site aliases describe the range to target backends
		// that materialize records in a different storage class.
		fmt.Fprintf(h, "#define %s (sr_compact_run_data + %du) /* %d bytes, pc $%06X */\n",
			name, offsets[records[name]], len(records[name]), pc)
	}
	fmt.Fprintf(c, "const uint8 sr_compact_run_data[%d] = {", len(data))
	for i, value := range data {
		if i%16 == 0 {
			c.WriteString("\n    ")
		}
		fmt.Fprintf(c, "0x%02x,", value)
	}
	c.WriteString("\n};\n")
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
        case 1: WatchdogCheck(); break;
`)
	for i, key := range keys {
		operation := operations[key]
		fmt.Fprintf(c, "        case %d: {\n", i+2)
		for arg, operand := range operation.args {
			width := operandWidths[key][arg]
			fmt.Fprintf(c, "            uint%d _operand%d = ", 8*operand.width, arg)
			if width == 0 {
				c.WriteString("0;\n")
			} else {
				fmt.Fprintf(c, "sr_compact_read_operand(code, %d);\n            code += %d;\n", width, width)
			}
		}
		for _, line := range strings.Split(operation.body, "\n") {
			fmt.Fprintf(c, "            %s\n", line)
		}
		c.WriteString("            break;\n        }\n")
	}
	c.WriteString("        default: return;\n        }\n    }\n}\n")
}

// Longest records come first so identical records and byte-exact suffixes
// can point into a single immutable stream. Offsets remain deterministic.
func poolCompactRuns(records map[string]string) ([]byte, map[string]int) {
	unique := make(map[string]struct{}, len(records))
	for _, record := range records {
		unique[record] = struct{}{}
	}
	ordered := make([]string, 0, len(unique))
	for record := range unique {
		ordered = append(ordered, record)
	}
	sort.Slice(ordered, func(i, j int) bool {
		if len(ordered[i]) != len(ordered[j]) {
			return len(ordered[i]) > len(ordered[j])
		}
		return ordered[i] < ordered[j]
	})
	var data []byte
	offsets := make(map[string]int, len(ordered))
	for _, record := range ordered {
		if _, found := offsets[record]; found {
			continue
		}
		start := len(data)
		data = append(data, record...)
		for i := 0; i < len(record); i++ {
			suffix := record[i:]
			if _, needed := unique[suffix]; needed {
				if _, found := offsets[suffix]; !found {
					offsets[suffix] = start + i
				}
			}
		}
	}
	return data, offsets
}
