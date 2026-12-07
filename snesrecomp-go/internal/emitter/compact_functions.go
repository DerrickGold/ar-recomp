package emitter

import (
	"fmt"
	"regexp"
	"sort"
	"strconv"
	"strings"
)

type compactFunctionSite struct {
	file, name, entry string
	begin, end        int
	body              string
	operands          []string
}

var (
	compactFunction   = regexp.MustCompile(`(?m)^RecompReturn ([A-Za-z_]\w*_M[01]X[01])\(CpuState \*cpu\) \{\n`)
	compactEntry      = regexp.MustCompile(`^  uint32 _entry_context = sr_function_enter\(cpu, ("[A-Za-z_]\w*"), (0x[0-9A-Fa-f]{2}([0-9A-Fa-f]{6})u), [0-9]+u\);\n`)
	compactLabel      = regexp.MustCompile(`(?s)"(?:\\.|[^"\\])*"|/\*.*?\*/|//[^\n]*|\bL_[0-9A-Fa-f]{4}_M[01]X[01]\b`)
	compactLocal      = regexp.MustCompile(`(?m)^\s*(L_[0-9A-Fa-f]{4}_M[01]X[01]):`)
	compactStatic     = regexp.MustCompile(`(?m)^\s*\{ static const (?:SrCompactCallSite|sr_compact_args_\w+) [A-Za-z_]\w* = [^\n]+;\n`)
	compactModeOpcode = regexp.MustCompile(`^\s*sr_compact_op_[0-9a-f]{24}\(cpu(?:, 0x[0-9A-Fa-f]+u?)*\);$`)
	compactSpecial    = regexp.MustCompile(`(?m)^\s*#|\b(?:static|__func__|__LINE__|__FILE__|__COUNTER__)\b`)
)

// ShareCompactFunctions groups sibling variants by their emitted code.
// Structurally compatible variants can also share a body when complete
// lowered instructions differ. Each entry retains its own symbol,
// diagnostic name and expected M/X.
func ShareCompactFunctions(units map[string]string) (declarations, definitions string) {
	return ShareCompactFunctionsWithOptions(units, false)
}

func ShareCompactFunctionsWithOptions(units map[string]string, stripEntryNames bool) (declarations, definitions string) {
	declarations, definitions, _ = ShareCompactIRFunctions(units, stripEntryNames, nil)
	return
}

// CompactIRFunctionStats counts distinct native helpers and the entries they
// serve when the pre-C routine graph and relocated C both match.
type CompactIRFunctionStats struct {
	Bodies, Entries int
}

func ShareCompactIRFunctions(units map[string]string, stripEntryNames bool, shapes CompactRoutineIndex) (declarations, definitions string, stats CompactIRFunctionStats) {
	return make(CompactDefinitions).ShareIRFunctions(units, stripEntryNames, shapes)
}

func (known CompactDefinitions) ShareIRFunctions(units map[string]string, stripEntryNames bool, shapes CompactRoutineIndex) (declarations, definitions string, stats CompactIRFunctionStats) {
	files := make([]string, 0, len(units))
	for file := range units {
		files = append(files, file)
	}
	sort.Strings(files)
	index := make(map[string][]compactFunctionSite)
	modeGroups := make(map[string][]compactFunctionSite)
	relocated := make(map[string][]compactFunctionSite)
	templates := make(map[string][]compactFunctionSite)
	var order, modeOrder, relocatedOrder, templateOrder []string
	for _, file := range files {
		source := units[file]
		for _, match := range compactFunction.FindAllStringSubmatchIndex(source, -1) {
			end := strings.Index(source[match[1]:], "\n}\n")
			if end < 0 {
				continue
			}
			name := source[match[2]:match[3]]
			raw := source[match[1] : match[1]+end+1]
			entry := compactEntry.FindStringSubmatchIndex(raw)
			if entry == nil || raw[entry[2]:entry[3]] != fmt.Sprintf("%q", name) || len(raw) < 650 {
				continue
			}
			if !compactFunctionCallsKnown(raw) || compactSpecial.MatchString(compactStatic.ReplaceAllString(raw, "")) {
				continue
			}
			body := canonicalCompactFunction(raw, raw[entry[2]:entry[3]], raw[entry[4]:entry[5]])
			key := raw[entry[6]:entry[7]] + "\n" + body
			if len(index[key]) == 0 {
				order = append(order, key)
			}
			site := compactFunctionSite{
				file: file, name: name, entry: raw[entry[4]:entry[5]], begin: match[1], end: match[1] + end + 1, body: body,
			}
			index[key] = append(index[key], site)
			if shape := shapes[name]; shape.exact != "" {
				if relative, ok := relocateCompactFunction(body, site.entry); ok {
					key := shape.exact + "\n" + relative
					if len(relocated[key]) == 0 {
						relocatedOrder = append(relocatedOrder, key)
					}
					relocatedSite := site
					relocatedSite.body = relative
					relocated[key] = append(relocated[key], relocatedSite)
					if shape.template != "" {
						operandBody, operands := bindCompactRoutineOperands(relative)
						if len(operands) > 0 {
							key := shape.template + "\n" + operandBody
							if len(templates[key]) == 0 {
								templateOrder = append(templateOrder, key)
							}
							operandSite := relocatedSite
							operandSite.body, operandSite.operands = operandBody, operands
							templates[key] = append(templates[key], operandSite)
						}
					}
				}
			}
			family := name[:len(name)-5] + "@" + raw[entry[6]:entry[7]]
			if shape := compactModeShape(family, body); shape != "" {
				if len(modeGroups[shape]) == 0 {
					modeOrder = append(modeOrder, shape)
				}
				modeGroups[shape] = append(modeGroups[shape], site)
			}
		}
	}
	var header, support strings.Builder
	edits := make(map[string][]compactEdit)
	folded := make(map[string]bool)
	write := func(name, body string, sites []compactFunctionSite, preserveEntryPC bool, record string, fields []compactField) {
		parameters := "CpuState *cpu, const char *owner_name, uint32 owner_entry"
		if stripEntryNames {
			parameters = "CpuState *cpu, uint32 owner_entry"
			body = strings.ReplaceAll(body, "owner_name", `"(unnamed)"`)
		}
		if len(fields) > 0 {
			if known.add(record) {
				fmt.Fprintf(&header, "typedef struct %s {\n", record)
				for _, field := range fields {
					fmt.Fprintf(&header, "    uint%d v%d;\n", field.width*8, field.slot)
				}
				fmt.Fprintf(&header, "} %s;\n", record)
			}
			parameters += ", const " + record + " *args"
		}
		if known.add(name) {
			declaration := fmt.Sprintf("RecompReturn %s(%s)", name, parameters)
			fmt.Fprintf(&header, "%s;\n", declaration)
			fmt.Fprintf(&support, "\nNOINLINE %s {\n%s}\n", declaration, body)
		}
		for _, site := range sites {
			arguments := fmt.Sprintf("cpu, %q, %s", site.name, site.entry)
			if stripEntryNames {
				word, err := strconv.ParseUint(strings.TrimSuffix(site.entry, "u"), 0, 32)
				if err != nil {
					panic(err) // compactEntry recognizes only hexadecimal words
				}
				if !preserveEntryPC {
					word &= 0x03000000
				}
				arguments = fmt.Sprintf("cpu, 0x%08Xu", word)
			}

			var setup string
			if len(fields) != 0 {
				var values []string
				for _, field := range fields {
					values = append(values, site.operands[field.slot])
				}
				setup = fmt.Sprintf("  static const %s routine_args = {%s};\n", record, strings.Join(values, ", "))
				arguments += ", &routine_args"
			}
			call := setup + fmt.Sprintf("  return %s(%s);\n", name, arguments)
			edits[site.file] = append(edits[site.file], compactEdit{site.begin, site.end, call})
			folded[site.name] = true
		}
	}
	for _, key := range modeOrder {
		sites := modeGroups[key]
		if body, ok := mergeCompactModes(sites); ok {
			write(compactBodyName("function", key+body), body, sites, false, "", nil)
		}
	}
	unfolded := func(candidates []compactFunctionSite) []compactFunctionSite {
		var sites []compactFunctionSite
		distinctEntries := make(map[string]bool)
		for _, site := range candidates {
			if !folded[site.name] {
				sites = append(sites, site)
				distinctEntries[site.entry[len(site.entry)-7:len(site.entry)-1]] = true
			}
		}
		if len(distinctEntries) < 2 {
			return nil
		}
		return sites
	}
	for _, key := range relocatedOrder {
		if sites := unfolded(relocated[key]); len(sites) != 0 {
			write(compactBodyName("ir_function", key), sites[0].body, sites, true, "", nil)
			stats.Bodies++
			stats.Entries += len(sites)
		}
	}
	for _, key := range templateOrder {
		sites := unfolded(templates[key])
		if len(sites) == 0 {
			continue
		}
		group := compactBlockGroup{body: sites[0].body}
		for _, site := range sites {
			group.sites = append(group.sites, compactSite{operands: site.operands})
		}
		record, fields, body := compactRecord(group)
		if len(fields) != 0 {
			write(compactBodyName("ir_template", key+body+record), body, sites, true, record, fields)
			stats.Bodies++
			stats.Entries += len(sites)
		}
	}
	for _, key := range order {
		var sites []compactFunctionSite
		for _, site := range index[key] {
			if !folded[site.name] {
				sites = append(sites, site)
			}
		}
		if len(sites) >= 2 {
			write(compactBodyName("function", key), sites[0].body, sites, false, "", nil)
		}
	}
	applyCompactEdits(units, edits)
	return header.String(), support.String(), stats
}

func compactFunctionCallsKnown(body string) bool {
	for _, match := range compactCallToken.FindAllStringSubmatch(body, -1) {
		name := match[1]
		switch name {
		case "if", "switch", "return", "WatchdogCheck", "RecompStackPop",
			"sr_return_native", "sr_tail_transfer", "sr_function_enter", "sr_entry_mx_check", "sr_missing_mx_variant_warn":
			continue
		}
		if strings.HasPrefix(name, "cpu_") || strings.HasPrefix(name, "sr_compact_") ||
			name == "sr_read_wram8" || name == "sr_read_wram16" || name == "sr_write_wram8" || name == "sr_write_wram16" {
			continue
		}
		return false
	}
	return true
}

func canonicalCompactFunction(body, owner, entry string) string {
	// Parameterize only the entry PC/M/X word, not identical literals
	// elsewhere. Function names are only substituted as complete strings.
	i := strings.Index(body, entry)
	body = body[:i] + "owner_entry" + body[i+len(entry):]
	labels := map[string]string{}
	for _, match := range compactLocal.FindAllStringSubmatch(body, -1) {
		if labels[match[1]] == "" {
			labels[match[1]] = fmt.Sprintf("L_shared_%d", len(labels))
		}
	}
	body = compactLabel.ReplaceAllStringFunc(body, func(token string) string {
		if label := labels[token]; label != "" {
			return label
		}
		return token
	})
	names := map[string]string{}
	return compactTokens.ReplaceAllStringFunc(body, func(token string) string {
		switch token[0] {
		case '"':
			if token == owner {
				return "owner_name"
			}
			return token
		case '/':
			return ""
		default:
			if names[token] == "" {
				names[token] = fmt.Sprintf("_value%d", len(names))
			}
			return names[token]
		}
	})
}

// Canonical C keeps all labels, edges, diagnostics and other
// effects in the shape. Only complete, parameterized opcode calls may vary.
// Their original operands stay in the selected lane.
func compactModeShape(family, body string) string {
	var shape strings.Builder
	shape.WriteString(family)
	shape.WriteByte('\n')
	opcodes := 0
	for _, line := range strings.Split(body, "\n") {
		if compactModeOpcode.MatchString(line) {
			shape.WriteString(line[:len(line)-len(strings.TrimLeft(line, " "))])
			shape.WriteString("<opcode>")
			opcodes++
		} else {
			shape.WriteString(line)
		}
		shape.WriteByte('\n')
	}
	if opcodes < 8 {
		return ""
	}
	return shape.String()
}

type compactModeRun struct {
	first, end int
}

func mergeCompactModes(sites []compactFunctionSite) (string, bool) {
	if len(sites) < 2 || len(sites) > 4 {
		return "", false
	}
	bodies := make([][]string, len(sites))
	modes := make([]uint32, len(sites))
	var seen [4]bool
	for i, site := range sites {
		word, err := strconv.ParseUint(strings.TrimSuffix(site.entry, "u"), 0, 32)
		if err != nil {
			return "", false
		}
		mode := uint32(word>>24) & 3
		if seen[mode] {
			return "", false
		}
		seen[mode], modes[i] = true, mode
		bodies[i] = strings.Split(site.body, "\n")
		if len(bodies[i]) != len(bodies[0]) {
			return "", false
		}
	}
	var runs []compactModeRun
	sharedOps := 0
	for i, first := range bodies[0] {
		same := true
		for _, body := range bodies[1:] {
			same = same && body[i] == first
		}
		if same {
			if compactModeOpcode.MatchString(first) {
				sharedOps++
			}
			continue
		}
		for _, body := range bodies {
			if !compactModeOpcode.MatchString(body[i]) {
				return "", false
			}
		}
		if n := len(runs); n > 0 && runs[n-1].end == i {
			runs[n-1].end++
		} else {
			runs = append(runs, compactModeRun{i, i + 1})
		}
	}
	// Keep the existing exact-body pass for identical lanes. For mixed
	// lanes, require room to pay for one switch per divergent run.
	if len(runs) == 0 || sharedOps < 6 ||
		sharedOps*(len(sites)-1) < 4*len(runs) {
		return "", false
	}
	var output strings.Builder
	output.WriteString("  unsigned _compact_mode = (owner_entry >> 24) & 3u;\n")
	offset := 0
	for _, run := range runs {
		output.WriteString(strings.Join(bodies[0][offset:run.first], "\n"))
		output.WriteByte('\n')
		indent := bodies[0][run.first][:len(bodies[0][run.first])-len(strings.TrimLeft(bodies[0][run.first], " "))]
		fmt.Fprintf(&output, "%sswitch (_compact_mode) {\n", indent)
		groups := make(map[string][]uint32)
		var lanes []string
		for i, body := range bodies {
			code := strings.Join(body[run.first:run.end], "\n")
			if len(groups[code]) == 0 {
				lanes = append(lanes, code)
			}
			groups[code] = append(groups[code], modes[i])
		}
		for i, lane := range lanes {
			if i+1 == len(lanes) {
				fmt.Fprintf(&output, "%sdefault:\n", indent)
			} else {
				for _, mode := range groups[lane] {
					fmt.Fprintf(&output, "%scase %d:\n", indent, mode)
				}
			}
			for _, line := range strings.Split(lane, "\n") {
				output.WriteString(line + "\n")
			}
			fmt.Fprintf(&output, "%s  break;\n", indent)
		}
		fmt.Fprintf(&output, "%s}\n", indent)
		offset = run.end
	}
	output.WriteString(strings.Join(bodies[0][offset:], "\n"))
	return output.String(), true
}
