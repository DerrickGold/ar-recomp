package emitter

import (
	"fmt"
	"regexp"
	"sort"
	"strings"
)

var (
	branchRegionConditional = regexp.MustCompile(`(?m)^    (if \(cpu->_flag_[A-Z]+ == [01]\)) \{ goto (L_\w+); \}\n    goto (L_\w+); /\* fall-through \*/\n\s*\z`)
	branchRegionJump        = regexp.MustCompile(`(?m)^    goto (L_\w+);(?: /\* implicit fall-through \*/)?\n\s*\z`)
	branchRegionTrace       = regexp.MustCompile(`(?m)^(?:    cpu_trace_block\(cpu, |    sr_compact_run_block\(cpu, \w+, )(0x[0-9a-fA-F]{6})u?\);`)
)

type branchRegionSite struct {
	file, taken, next string
	head, fall        compactRegionBlock
	trace             [2]string
}

// ShareBranchRegions outlines a conditional and its private fall-through
// block. The helper returns a selector for the two caller-owned exits. The
// decoded edges and the emitted C must agree, including any extra entries
// used to resume a routine after a computed transfer.
func (known CompactDefinitions) ShareBranchRegions(units map[string]string, results []*FunctionResult) (string, string, int) {
	graphs := intersectionGraphs(results)
	var files []string
	for file := range units {
		files = append(files, file)
	}
	sort.Strings(files)
	index := make(map[string][]branchRegionSite)
	var order []string
	for _, file := range files {
		for _, owner := range intersectionOwners(file, units[file], graphs) {
			for _, label := range sortedIntersectionLabels(owner.blocks) {
				body, site, ok := matchBranchRegion(file, owner.blocks[label])
				if !ok {
					continue
				}
				if len(index[body]) == 0 {
					order = append(order, body)
				}
				index[body] = append(index[body], site)
			}
		}
	}
	var header, support strings.Builder
	edits := make(map[string][]compactEdit)
	used := make(map[string]map[int]bool)
	count := 0
	for _, body := range order {
		var sites []branchRegionSite
		for _, site := range index[body] {
			if used[site.file][site.head.begin] || used[site.file][site.fall.begin] {
				continue
			}
			sites = append(sites, site)
		}
		// Byte estimates are deliberately conservative: each call now needs
		// two guest sites plus an exit test. Tiny shapes cannot pay for that.
		if len(sites) < 3 || (len(sites)-1)*len(body) < 400+len(sites)*150 {
			continue
		}
		name := compactBodyName("branch", body)
		if known.add(name) {
			signature := "unsigned " + name + "(CpuState *cpu, uint32 head_pc, uint32 fall_pc)"
			fmt.Fprintf(&header, "%s;\n", signature)
			fmt.Fprintf(&support, "\nNOINLINE %s {\n%s}\n", signature, body)
		}
		for _, site := range sites {
			text := fmt.Sprintf("    if (%s(cpu, %su, %su)) { goto %s; }\n    goto %s;\n",
				name, site.trace[0], site.trace[1], site.taken, site.next)
			edits[site.file] = append(edits[site.file], compactEdit{site.head.statements, site.head.end, text},
				compactEdit{site.fall.begin, site.fall.end, ""})
			if used[site.file] == nil {
				used[site.file] = make(map[int]bool)
			}
			used[site.file][site.head.begin], used[site.file][site.fall.begin] = true, true
			count++
		}
	}
	applyCompactEdits(units, edits)
	return header.String(), support.String(), count
}

func matchBranchRegion(file string, head *intersectionBlock) (string, branchRegionSite, bool) {
	fail := branchRegionSite{}
	if len(head.guests) != 2 {
		return "", fail, false
	}
	conditional := branchRegionConditional.FindStringSubmatchIndex(head.body)
	if conditional == nil {
		return "", fail, false
	}
	fallLabel := head.body[conditional[6]:conditional[7]]
	taken := head.body[conditional[4]:conditional[5]]
	fall := head.owner.blocks[fallLabel]
	if fall == nil || fall == head || fallLabel == taken || fall.entry || len(fall.predecessors) != 1 ||
		fall.predecessors[0] != head || len(fall.guests) != 1 || len(fall.transfers) != 1 ||
		fall.transfers[0] == fallLabel {
		return "", fail, false
	}
	jump := branchRegionJump.FindStringIndex(fall.body)
	if jump == nil || !compactRegionBlockSafe(head.body) || !compactRegionBlockSafe(fall.body) {
		return "", fail, false
	}
	first, trace1, ok1 := branchRegionEffects(head.body[:conditional[0]], "head_pc")
	second, trace2, ok2 := branchRegionEffects(fall.body[:jump[0]], "fall_pc")
	// Tracing and an exit test can compile to very little native code.
	// Require guest work before paying for an out-of-line branch helper.
	if !ok1 || !ok2 || branchRegionWork(first)+branchRegionWork(second) < 2 {
		return "", fail, false
	}
	body := "    {\n" + first + "    }\n    " + head.body[conditional[2]:conditional[3]] +
		" { return 1u; }\n    {\n" + second + "    }\n    return 0u;\n"
	return body, branchRegionSite{
		file: file, taken: taken, next: fall.transfers[0], head: head.span, fall: fall.span,
		trace: [2]string{trace1, trace2},
	}, true
}

func branchRegionEffects(source, parameter string) (body, trace string, ok bool) {
	if compactFrame.MatchString(source) || strings.Contains(source, "_pending_skip") ||
		strings.Contains(source, "return ") || compactRegionAnyGo.MatchString(source) {
		return "", "", false
	}
	sites := branchRegionTrace.FindAllStringSubmatchIndex(source, -1)
	if len(sites) != 1 || sites[0][0] != 0 {
		return "", "", false
	}
	start, end := sites[0][2], sites[0][3]
	trace = source[start:end]
	return normalizeReturnBlock(source[:start]+parameter+source[end+strings.IndexByte(source[end:], ')'):], ""), trace, true
}

func branchRegionWork(body string) int {
	work := 0
	for _, line := range strings.Split(body, "\n") {
		line = strings.TrimSpace(line)
		if !strings.HasPrefix(line, "cpu_trace_block(") &&
			(strings.Contains(line, "cpu->") || strings.Contains(line, "(cpu")) {
			work++
		}
	}
	return work
}
