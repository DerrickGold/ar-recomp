package emitter

import (
	"fmt"
	"regexp"
	"sort"
	"strings"
)

var (
	compactRegionLabel = regexp.MustCompile(`(?m)^  (L_[0-9A-F]{4}_M[01]X[01]):\n`)
	compactRegionAnyGo = regexp.MustCompile(`\bgoto\b`)
	compactRegionGoto  = regexp.MustCompile(`\bgoto ([A-Za-z_]\w*);`)
	compactRegionExit  = regexp.MustCompile(`(?m)^    (?:goto L_\w+;|return [^\n]+;|\{ return [^\n]+; \})(?: /\* [^\n]* \*/)?\s*\z`)
	compactRegionFall  = regexp.MustCompile(`(?m)^  RecompStackPop\(\);\n  return RECOMP_RETURN_NORMAL;\n\z`)
	compactRegionField = regexp.MustCompile(`->\s*_[a-zA-Z]\w*`)
	compactRegionLocal = regexp.MustCompile(`\b_[A-Za-z]\w*\b`)
	compactRegionDecl  = regexp.MustCompile(`\b(?:uint(?:8|16|32)|int|unsigned|bool|RecompReturn|CpuReturnScope|SrCompactCallSite|sr_compact_args_\w+)\s+\**\s*(_[A-Za-z]\w*)\b`)
)

type compactRegionBlock struct {
	begin, statements, end int
	body                   string
	successors             []int
	safe                   bool
}

type compactRegionSite struct {
	file, owner string
	blocks      []compactRegionBlock
	entries     []int
	sourceBytes int
}

type compactRegionGroup struct {
	key, body string
	typed     bool
	sites     []compactRegionSite
}

// ShareCompactRegions factors duplicate, single-entry control-flow regions.
// Their callers retain the original labels and activation. The shared helper
// executes the same history updates, local branches and return statements.
func ShareCompactRegions(units map[string]string) (declarations, definitions string) {
	return ShareCompactFlowRegions(units, nil)
}

// ShareCompactFlowRegions combines typed region candidates with the existing
// closed-region pass. Source matching locates the already verified blocks
// in their split unit after the whole-function and terminal-block passes.
func ShareCompactFlowRegions(units map[string]string, flows CompactFlowIndex) (declarations, definitions string) {
	return make(CompactDefinitions).ShareFlowRegions(units, flows)
}

func (known CompactDefinitions) ShareFlowRegions(units map[string]string, flows CompactFlowIndex) (declarations, definitions string) {
	files := make([]string, 0, len(units))
	for file := range units {
		files = append(files, file)
	}
	sort.Strings(files)
	index := make(map[string]*compactRegionGroup)
	for _, file := range files {
		findCompactRegions(file, units[file], index)
		if len(flows) != 0 {
			findTypedRegions(file, units[file], index, flows)
		}
	}
	var groups []*compactRegionGroup
	for _, group := range index {
		if len(group.sites) >= 2 {
			groups = append(groups, group)
		}
	}
	savings := func(group *compactRegionGroup) int {
		return (len(group.sites) - 1) * group.sites[0].sourceBytes
	}
	sort.Slice(groups, func(i, j int) bool {
		a, b := groups[i], groups[j]
		if sa, sb := savings(a), savings(b); sa != sb {
			return sa > sb
		}
		if a.typed != b.typed {
			return a.typed
		}
		return a.key < b.key
	})
	var h, c strings.Builder
	edits := make(map[string][]compactEdit)
	used := make(map[string]map[int]bool)
	for _, group := range groups {
		var sites []compactRegionSite
		picked := make(map[string]map[int]bool)
		for _, site := range group.sites {
			if freeCompactRegion(used[site.file], site.blocks) && freeCompactRegion(picked[site.file], site.blocks) {
				sites = append(sites, site)
				recordCompactRegion(picked, site)
			}
		}
		if len(sites) < 2 {
			continue
		}
		known.writeCompactRegion(group, sites, &h, &c, edits)
		for _, site := range sites {
			recordCompactRegion(used, site)
		}
	}
	applyCompactEdits(units, edits)
	return h.String(), c.String()
}

func (known CompactDefinitions) writeCompactRegion(group *compactRegionGroup, sites []compactRegionSite, h, c *strings.Builder, edits map[string][]compactEdit) {
	prefix := "region"
	if group.typed {
		prefix = "flow"
	}
	name := compactBodyName(prefix, group.key)
	multiple := len(sites[0].entries) > 1
	parameters := "uint16 _entry_s, uint8 _hrv, const char *owner_name"
	if multiple {
		parameters = "uint32 entry_context, const char *owner_name, unsigned selector"
	}
	signature := fmt.Sprintf("RecompReturn %s(CpuState *cpu, %s)", name, parameters)
	if known.add(name) {
		fmt.Fprintf(h, "%s;\n", signature)
		fmt.Fprintf(c, "\nNOINLINE %s {\n", signature)
		if multiple {
			c.WriteString("    uint16 _entry_s = (uint16)entry_context;\n    uint8 _hrv = (uint8)(entry_context >> 16);\n    switch (selector) {\n")
			for _, id := range sites[0].entries[1:] {
				fmt.Fprintf(c, "    case %d: goto L_shared_%d;\n", id, id)
			}
			c.WriteString("    default: goto L_shared_0;\n    }\n")
		}
		c.WriteString(group.body)
		c.WriteString("}\n")
	}
	for _, site := range sites {
		for i, block := range site.blocks {
			if i != 0 && !containsEntry(site.entries, i) {
				edits[site.file] = append(edits[site.file], compactEdit{block.begin, block.end, ""})
				continue
			}
			call := fmt.Sprintf("%s(cpu, _entry_s, _hrv, %q)", name, site.owner)
			if multiple {
				call = fmt.Sprintf("%s(cpu, (uint32)_entry_s | ((uint32)_hrv << 16), %q, %du)", name, site.owner, i)
			}
			edits[site.file] = append(edits[site.file], compactEdit{block.statements, block.end, "    return " + call + ";\n"})
		}
	}
}

func containsEntry(entries []int, id int) bool {
	for _, entry := range entries {
		if id == entry {
			return true
		}
	}
	return false
}

func freeCompactRegion(used map[int]bool, blocks []compactRegionBlock) bool {
	for _, block := range blocks {
		if used[block.begin] {
			return false
		}
	}
	return true
}

func recordCompactRegion(used map[string]map[int]bool, site compactRegionSite) {
	if used[site.file] == nil {
		used[site.file] = make(map[int]bool)
	}
	for _, block := range site.blocks {
		used[site.file][block.begin] = true
	}
}

func findCompactRegions(file, source string, index map[string]*compactRegionGroup) {
	for _, match := range compactFunction.FindAllStringSubmatchIndex(source, -1) {
		start := match[1]
		end := strings.Index(source[start:], "\n}\n")
		if end < 0 {
			continue
		}
		body := source[start : start+end+1]
		owner := source[match[2]:match[3]]
		entry := compactEntry.FindStringSubmatch(body)
		labels := compactRegionLabel.FindAllStringSubmatchIndex(body, -1)
		epilogue := compactRegionFall.FindStringIndex(body)
		if entry == nil || entry[1] != fmt.Sprintf("%q", owner) || len(labels) < 2 ||
			epilogue == nil || epilogue[0] < labels[len(labels)-1][1] ||
			compactRegionAnyGo.MatchString(body[:labels[0][0]]) {
			continue
		}
		lookup := make(map[string]int, len(labels))
		names := make([]string, len(labels))
		for i, label := range labels {
			names[i] = body[label[2]:label[3]]
			lookup[names[i]] = i
		}
		if len(lookup) != len(labels) {
			continue
		}
		blocks := make([]compactRegionBlock, len(labels))
		predecessors := make([][]int, len(labels))
		for i, label := range labels {
			last := epilogue[0]
			if i+1 < len(labels) {
				last = labels[i+1][0]
			}
			block := &blocks[i]
			block.begin, block.statements, block.end = start+label[0], start+label[1], start+last
			block.body = body[label[1]:last]
			block.safe = compactRegionBlockSafe(block.body)
			// Treat any block without a recognized terminator as a potential
			// fall-through predecessor, even when we will never move it.
			if i+1 < len(labels) && !compactRegionExit.MatchString(block.body) {
				predecessors[i+1] = append(predecessors[i+1], i)
			}
			for _, transfer := range compactRegionGoto.FindAllStringSubmatch(block.body, -1) {
				target, ok := lookup[transfer[1]]
				if !ok {
					block.safe = false
					continue
				}
				block.successors = append(block.successors, target)
				predecessors[target] = append(predecessors[target], i)
			}
		}
		for i, block := range blocks {
			if !block.safe || len(block.successors) == 0 {
				continue
			}
			order := closedCompactRegion(i, blocks, predecessors)
			if len(order) < 2 {
				continue
			}
			bytes := 0
			for _, id := range order {
				bytes += len(blocks[id].body)
			}
			if bytes < 480 {
				continue
			}
			sort.Slice(order[1:], func(a, b int) bool { return names[order[a+1]] < names[order[b+1]] })
			aliases := make(map[string]string, len(order))
			for n, id := range order {
				aliases[names[id]] = fmt.Sprintf("L_shared_%d", n)
			}
			site := compactRegionSite{file: file, owner: owner, sourceBytes: bytes}
			var template strings.Builder
			for _, id := range order {
				fmt.Fprintf(&template, "  %s: {\n", aliases[names[id]])
				template.WriteString(canonicalCompactRegionBlock(blocks[id].body, entry[1], aliases))
				template.WriteString("    }\n")
				site.blocks = append(site.blocks, blocks[id])
			}
			key := entry[3][:2] + names[i][2:6] + "\n" + template.String()
			group := index[key]
			if group == nil {
				group = &compactRegionGroup{key: key, body: template.String()}
				index[key] = group
			}
			group.sites = append(group.sites, site)
		}
	}
}

func compactRegionBlockSafe(body string) bool {
	if !compactRegionExit.MatchString(body) || !compactFunctionCallsKnown(body) ||
		compactSpecial.MatchString(compactStatic.ReplaceAllString(body, "")) ||
		strings.Contains(body, "_return_origin") || strings.Contains(body, "_return_word_s") {
		return false
	}
	// The only owner locals in scope in the shared helper are the activation
	// inputs. Check the other generated locals have definitions in this block.
	code := compactLabel.ReplaceAllStringFunc(body, func(token string) string {
		if token[0] == '"' || token[0] == '/' {
			return " "
		}
		return token
	})
	if len(compactRegionAnyGo.FindAllString(code, -1)) != len(compactRegionGoto.FindAllString(code, -1)) {
		return false
	}
	locals := map[string]bool{"_entry_s": true, "_hrv": true}
	for _, decl := range compactRegionDecl.FindAllStringSubmatch(code, -1) {
		locals[decl[1]] = true
	}
	for _, name := range compactRegionLocal.FindAllString(compactRegionField.ReplaceAllString(code, ""), -1) {
		if !locals[name] {
			return false
		}
	}
	return true
}

func closedCompactRegion(root int, blocks []compactRegionBlock, predecessors [][]int) []int {
	// Bound code growth and compile time. Larger identical function bodies
	// are already handled by ShareCompactFunctions.
	const maxBlocks = 32
	order := []int{root}
	seen := map[int]bool{root: true}
	for i := 0; i < len(order); i++ {
		b := blocks[order[i]]
		if !b.safe {
			return nil
		}
		for _, next := range b.successors {
			if !seen[next] {
				seen[next] = true
				order = append(order, next)
			}
		}
		if len(order) > maxBlocks {
			return nil
		}
	}
	for _, id := range order[1:] {
		// The ordinary function entry is a separate incoming edge.
		if id == 0 {
			return nil
		}
		for _, caller := range predecessors[id] {
			if !seen[caller] {
				return nil
			}
		}
	}
	return order
}

func canonicalCompactRegionBlock(body, owner string, labels map[string]string) string {
	body = compactLabel.ReplaceAllStringFunc(body, func(token string) string {
		if label := labels[token]; label != "" {
			return label
		}
		return token
	})
	names := make(map[string]string)
	body = compactTokens.ReplaceAllStringFunc(body, func(token string) string {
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
				names[token] = fmt.Sprintf("_local%d", len(names))
			}
			return names[token]
		}
	})
	var normalized strings.Builder
	for _, line := range strings.Split(body, "\n") {
		line = strings.TrimRight(line, " \t")
		if strings.TrimSpace(line) != "" {
			normalized.WriteString(line)
			normalized.WriteByte('\n')
		}
	}
	return normalized.String()
}
