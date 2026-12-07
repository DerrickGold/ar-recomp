package emitter

import (
	"crypto/sha256"
	"fmt"
	"regexp"
	"sort"
	"strconv"
	"strings"
)

type compactSite struct {
	file, owner string
	begin, end  int
	operands    []string
}

type compactBlockGroup struct {
	body  string
	sites []compactSite
}

type compactEdit struct {
	begin, end int
	text       string
}

var (
	compactBlockStart   = regexp.MustCompile(`(?m)^    cpu_trace_block\(cpu, 0x[0-9A-Fa-f]+\);\n    WatchdogCheck\(\);\n`)
	compactBoundary     = regexp.MustCompile(`(?m)^(?:\S|  L_[A-Za-z_0-9]+:)`)
	compactReturn       = regexp.MustCompile(`(?m)^    \{ return sr_return_native\(cpu, _entry_s, _hrv, 0x[0-9a-fA-F]+u, ("[A-Za-z_0-9]+"|_owner_name), -?[0-9]+, NULL, [^\n]+?\); \} /\* helper owns activation pop \*/\n`)
	compactLocalEdge    = regexp.MustCompile(`(?m)^(?:    if \(cpu->_flag_[A-Z] == [01]\) \{ goto L_\w+; \}\n)?    goto L_\w+;(?: /\* (?:implicit )?fall-through \*/)?\n`)
	compactUnsafe       = regexp.MustCompile(`(?m)\b(?:goto|static|_pending_skip|_return_origin|__func__|__LINE__)\b|^\s*#`)
	compactFrame        = regexp.MustCompile(`\b(?:_entry_s|_hrv|_owner_name|_call_owner)\b`)
	compactCallToken    = regexp.MustCompile(`\b([A-Za-z_][A-Za-z_0-9]*)\(`)
	compactInteger      = regexp.MustCompile(`\b0x[0-9a-fA-F]+u?\b`)
	compactIntegerToken = regexp.MustCompile(`(?s)"(?:\\.|[^"\\])*"|/\*.*?\*/|//[^\n]*|\b0x[0-9a-fA-F]+u?\b`)
	compactLiteral      = regexp.MustCompile(`^\s*uint(?:8|16) _v[0-9]+ = 0x[0-9a-fA-F]+u?;$`)
	compactTokens       = regexp.MustCompile(`(?s)"(?:\\.|[^"\\])*"|/\*.*?\*/|//[^\n]*|\b_(?:tc\d+_\d+|[vt]\d+)\b`)
	compactSlot         = regexp.MustCompile(`__operand([0-9]+)__`)
)

// ShareCompactBlocks finds closed, structurally identical sequences even when
// their guest addresses or operands differ. Each original location keeps its
// local control-flow labels and only carries the varying values in a record.
// Helpers have external linkage because a pattern can span multiple banks.
func ShareCompactBlocks(units map[string]string) (declarations, definitions string) {
	return make(CompactDefinitions).ShareBlocks(units)
}

// CompactDefinitions allows successive sharing passes to emit each immutable
// helper or record type once, while routing additional sites to it.
type CompactDefinitions map[string]bool

func (definitions CompactDefinitions) add(name string) bool {
	if definitions[name] {
		return false
	}
	definitions[name] = true
	return true
}

func (known CompactDefinitions) ShareBlocks(units map[string]string) (declarations, definitions string) {
	files := make([]string, 0, len(units))
	for file := range units {
		files = append(files, file)
	}
	sort.Strings(files)
	index := make(map[string]int)
	var groups []compactBlockGroup
	for _, file := range files {
		for _, candidate := range compactCandidates(file, units[file]) {
			k, ok := index[candidate.body]
			if !ok {
				k = len(groups)
				index[candidate.body] = k
				groups = append(groups, compactBlockGroup{body: candidate.body})
			}
			groups[k].sites = append(groups[k].sites, candidate.sites[0])
		}
	}
	var header, support strings.Builder
	edits := make(map[string][]compactEdit)
	for _, group := range groups {
		record, fields, body := compactRecord(group)
		if len(fields) == 0 {
			continue
		}
		isReturn := group.sites[0].owner != ""
		result, params := "void", "CpuState *cpu, const "+record+" *args"
		if isReturn {
			result = "RecompReturn"
			params = "CpuState *cpu, uint16 _entry_s, uint8 _hrv, const char *owner_name, const " + record + " *args"
		}
		fn := strings.Replace(record, "args", "block", 1)
		if known.add(fn) {
			fmt.Fprintf(&header, "typedef struct %s {\n", record)
			for _, field := range fields {
				fmt.Fprintf(&header, "    uint%d v%d;\n", field.width*8, field.slot)
			}
			fmt.Fprintf(&header, "} %s;\n%s %s(%s);\n", record, result, fn, params)
			fmt.Fprintf(&support, "\nNOINLINE %s %s(%s) {\n%s}\n", result, fn, params, body)
		}
		for _, site := range group.sites {
			values := make([]string, 0, len(fields))
			for _, field := range fields {
				values = append(values, site.operands[field.slot])
			}
			call := fn + "(cpu, &_args);"
			if isReturn {
				call = fmt.Sprintf("return %s(cpu, _entry_s, _hrv, %s, &_args);", fn, site.owner)
			}
			replacement := fmt.Sprintf("    { static const %s _args = {%s};\n      %s }\n", record, strings.Join(values, ", "), call)
			edits[site.file] = append(edits[site.file], compactEdit{site.begin, site.end, replacement})
		}
	}
	applyCompactEdits(units, edits)
	return header.String(), support.String()
}

func compactCandidates(file, source string) []compactBlockGroup {
	var found []compactBlockGroup
	starts := compactBlockStart.FindAllStringIndex(source, -1)
	for i, start := range starts {
		limit := min(start[0]+3500, len(source))
		if i+1 < len(starts) {
			limit = min(limit, starts[i+1][0])
		}
		open := source[start[1]:limit]
		if edge := compactBoundary.FindStringIndex(open); edge != nil {
			open = open[:edge[0]]
		}
		end, owner := 0, ""
		if terminal := compactReturn.FindStringSubmatchIndex(open); terminal != nil {
			owner = open[terminal[2]:terminal[3]]
			if strings.Contains(open[:terminal[0]], "return ") {
				continue
			}
			end = start[1] + terminal[1]
		} else if edge := compactLocalEdge.FindStringIndex(open); edge != nil &&
			strings.TrimSpace(open[edge[1]:]) == "" {
			end = start[1] + edge[0]
		}
		if end-start[0] < 430 {
			continue
		}
		raw := source[start[0]:end]
		if compactUnsafe.MatchString(raw) ||
			(owner == "" && (compactFrame.MatchString(raw) || strings.Contains(raw, "return "))) {
			continue
		}
		if !compactBlockCallsKnown(raw) {
			continue
		}
		body, values := compactCanonicalBlock(raw, owner)
		found = append(found, compactBlockGroup{body, []compactSite{{file, owner, start[0], end, values}}})
	}
	return found
}

// The helper translation unit has access to runtime and compact helpers. In
// particular it cannot jump into a caller or call its private region helpers.
func compactBlockCallsKnown(source string) bool {
	for _, match := range compactCallToken.FindAllStringSubmatch(source, -1) {
		name := match[1]
		if name == "if" || name == "switch" || name == "WatchdogCheck" || name == "sr_return_native" ||
			strings.HasPrefix(name, "cpu_") || strings.HasPrefix(name, "sr_compact_op_") ||
			strings.HasPrefix(name, "sr_compact_decimal_") {
			continue
		}
		return false
	}
	return true
}

func compactCanonicalBlock(raw, owner string) (string, []string) {
	var values []string
	bind := func(literal string) string {
		key := fmt.Sprintf("__operand%d__", len(values))
		values = append(values, literal)
		return key
	}
	lines := strings.Split(raw, "\n")
	for i, line := range lines {
		switch {
		case strings.HasPrefix(line, "    { return sr_return_native("):
			line = strings.Replace(line, owner, "owner_name", 1)
			first := compactInteger.FindStringIndex(line)
			line = line[:first[0]] + bind(line[first[0]:first[1]]) + line[first[1]:]
		case strings.Contains(line, "cpu_trace_block("), compactLiteral.MatchString(line),
			strings.Contains(line, "cpu_read"), strings.Contains(line, "cpu_write"),
			strings.Contains(line, "sr_compact_op_"):
			line = compactIntegerToken.ReplaceAllStringFunc(line, func(token string) string {
				if token[0] == '"' || token[0] == '/' {
					return token
				}
				return bind(token)
			})
		}
		lines[i] = line
	}
	names := make(map[string]string)
	body := compactTokens.ReplaceAllStringFunc(strings.Join(lines, "\n"), func(token string) string {
		switch token[0] {
		case '"':
			return token
		case '/':
			return " "
		default:
			if names[token] == "" {
				names[token] = fmt.Sprintf("_local%d", len(names))
			}
			return names[token]
		}
	})
	if owner == "" {
		body = "/* local continuation */\n" + body
	}
	return body, values
}

type compactField struct {
	width int
	slot  int
}

func compactRecord(group compactBlockGroup) (string, []compactField, string) {
	if len(group.sites) < 2 || (len(group.sites) == 2 && len(group.body) < 640) {
		return "", nil, ""
	}
	columns := len(group.sites[0].operands)
	for _, site := range group.sites {
		if len(site.operands) != columns {
			return "", nil, ""
		}
	}
	fields := make([]compactField, 0, columns)
	subs := make([]string, columns)
	varying := make(map[string]int)
	for _, parameter := range compactSlot.FindAllStringSubmatch(group.body, -1) {
		slot, _ := strconv.Atoi(parameter[1])
		if slot >= columns {
			return "", nil, ""
		}
		if subs[slot] != "" {
			continue
		}
		data := make([]string, 0, len(group.sites))
		var maxValue uint64
		fixed := group.sites[0].operands[slot]
		var differs bool
		for _, site := range group.sites {
			value := site.operands[slot]
			differs = differs || fixed != value
			number, err := strconv.ParseUint(strings.TrimSuffix(value, "u"), 0, 32)
			if err != nil {
				return "", nil, ""
			}
			data = append(data, strconv.FormatUint(number, 16))
			maxValue = max(maxValue, number)
		}
		if !differs {
			subs[slot] = fixed
			continue
		}
		key := strings.Join(data, ",")
		if earlier, ok := varying[key]; ok {
			subs[slot] = subs[earlier]
			continue
		}
		varying[key] = slot
		width := 1
		if maxValue > 0xffff {
			width = 4
		} else if maxValue > 0xff {
			width = 2
		}
		fields = append(fields, compactField{width, slot})
		subs[slot] = fmt.Sprintf("args->v%d", slot)
	}
	if len(fields) == 0 {
		return "", nil, ""
	}
	sort.SliceStable(fields, func(i, j int) bool { return fields[i].width > fields[j].width })
	size := 0
	for _, field := range fields {
		size += field.width
	}
	align := fields[0].width
	size = (size + align - 1) / align * align
	if size > 24 || len(group.body) < 500+size*9 {
		return "", nil, ""
	}
	body := compactSlot.ReplaceAllStringFunc(group.body, func(token string) string {
		slot, _ := strconv.Atoi(token[9 : len(token)-2])
		return subs[slot]
	})
	// The record layout and executable body both contribute to the identity.
	var key strings.Builder
	key.WriteString(body)
	for _, field := range fields {
		fmt.Fprintf(&key, "/%d:%d", field.slot, field.width)
	}
	return compactBodyName("args", key.String()), fields, body
}

func applyCompactEdits(units map[string]string, edits map[string][]compactEdit) {
	for file, changes := range edits {
		sort.Slice(changes, func(i, j int) bool { return changes[i].begin < changes[j].begin })
		original := units[file]
		var out strings.Builder
		offset := 0
		for _, change := range changes {
			out.WriteString(original[offset:change.begin])
			out.WriteString(change.text)
			offset = change.end
		}
		out.WriteString(original[offset:])
		units[file] = out.String()
	}
}

func compactBodyName(prefix, body string) string {
	sum := sha256.Sum256([]byte(body))
	return fmt.Sprintf("sr_compact_%s_%x", prefix, sum[:12])
}
