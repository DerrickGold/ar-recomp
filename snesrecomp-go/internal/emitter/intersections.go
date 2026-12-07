package emitter

import (
	"fmt"
	"regexp"
	"sort"
	"strconv"
	"strings"

	"github.com/DerrickGold/snesrecomp-go/internal/cfg"
	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
)

// IntersectionStats counts graph-selected regions emitted by the compact pass.
type IntersectionStats struct {
	Regions, Helpers, Owners, Blocks int
	InteriorLandings                 int
}

// Use the same lexical exclusions as the compact backend. A diagnostic
// string that happens to mention a label is not a branch.
var intersectionGoto = regexp.MustCompile(`(?s)"(?:\\.|[^"\\])*"|/\*.*?\*/|//[^\n]*|\bgoto [A-Za-z_]\w*;`)

type intersectionOwner struct {
	id         int
	file, name string
	blocks     map[string]*intersectionBlock
}

type intersectionBlock struct {
	key          decoder.DecodeKey
	label, body  string
	guests       []decoder.DecodeKey
	transfers    []string
	predecessors []*intersectionBlock
	entry        bool
	span         compactRegionBlock
	group        *intersectionNode
	owner        *intersectionOwner
}

type intersectionKey struct {
	decode decoder.DecodeKey
	code   string
	edges  string
}

type intersectionNode struct {
	label  string
	owners string
	sites  []*intersectionBlock
	nearby []*intersectionNode
}

// ShareIntersections builds a whole-ROM graph of equivalent lowered blocks.
// A node identifies the same decoded state and successor set, and its owner
// set identifies all generated routines containing the same native code.
// Components with a stable owner set can borrow the existing activation and
// return an exit selector to a caller-local label.
func ShareIntersections(units map[string]string, results []*FunctionResult) (declarations, definitions string, stats IntersectionStats) {
	owners := intersectionGraphs(results)
	stats.InteriorLandings = len(interiorLandings(owners))
	var files []string
	for name := range units {
		files = append(files, name)
	}
	sort.Strings(files)

	index := make(map[intersectionKey]*intersectionNode)
	var nodes []*intersectionNode
	for _, file := range files {
		source := units[file]
		for _, owner := range intersectionOwners(file, source, owners) {
			for _, label := range sortedIntersectionLabels(owner.blocks) {
				block := owner.blocks[label]
				if !compactRegionBlockSafe(block.body) {
					continue
				}
				edges := fmt.Sprint(block.guests)
				key := intersectionKey{
					decode: block.key,
					code:   canonicalCompactRegionBlock(block.body, strconv.Quote(owner.name), nil),
					edges:  edges,
				}
				node := index[key]
				if node == nil {
					node = &intersectionNode{label: label}
					index[key] = node
					nodes = append(nodes, node)
				}
				node.sites = append(node.sites, block)
				block.group = node
			}
		}
	}

	for _, node := range nodes {
		if len(node.sites) < 2 {
			continue
		}
		var signature strings.Builder
		for _, site := range node.sites {
			fmt.Fprintf(&signature, "%s/%d,", site.owner.file, site.owner.id)
		}
		node.owners = signature.String()
	}
	for _, node := range nodes {
		if node.owners == "" {
			continue
		}
		first := node.sites[0]
		for _, edge := range first.transfers {
			successor := first.owner.blocks[edge].group
			if successor != nil && successor != node && successor.owners == node.owners {
				node.nearby = append(node.nearby, successor)
				successor.nearby = append(successor.nearby, node)
			}
		}
	}

	var header, support strings.Builder
	edits := make(map[string][]compactEdit)
	declared := make(map[string]bool)
	seen := make(map[*intersectionNode]bool)
	for _, root := range nodes {
		if root.owners == "" || seen[root] {
			continue
		}
		component := []*intersectionNode{root}
		seen[root] = true
		for i := 0; i < len(component); i++ {
			for _, neighbor := range component[i].nearby {
				if !seen[neighbor] {
					component = append(component, neighbor)
					seen[neighbor] = true
				}
			}
		}
		sort.Slice(component, func(i, j int) bool { return component[i].label < component[j].label })
		if !writeIntersection(component, &header, &support, edits, declared, &stats) && len(component) > 1 {
			// A large component can have many entry points. Recover exact
			// single-block matches where the shared helper still pays for itself.
			for _, block := range component {
				writeIntersection([]*intersectionNode{block}, &header, &support, edits, declared, &stats)
			}
		}
	}
	applyCompactEdits(units, edits)
	return header.String(), support.String(), stats
}

// InteriorLanding identifies a decoded state which starts one owner's block
// and appears inside another owner's block. IncomingSites are distinct
// decoded guest PCs with a CFG successor at that state.
type InteriorLanding struct {
	PC            uint32   `json:"pc"`
	M             uint8    `json:"m"`
	X             uint8    `json:"x"`
	PStack        uint32   `json:"p_stack,omitempty"`
	PDepth        uint8    `json:"p_depth,omitempty"`
	BlockStarts   int      `json:"block_starts"`
	InsideBlocks  int      `json:"inside_blocks"`
	IncomingSites []uint32 `json:"incoming_sites,omitempty"`
}

// InteriorLandings ranks whole-ROM candidates by decoded incoming transfers.
func InteriorLandings(results []*FunctionResult) []InteriorLanding {
	return interiorLandings(intersectionGraphs(results))
}

func intersectionGraphs(results []*FunctionResult) map[string]*cfg.Graph {
	owners := make(map[string]*cfg.Graph)
	for _, result := range results {
		if result == nil || result.CFG == nil {
			continue
		}
		if match := compactFunction.FindStringSubmatch(result.Source); match != nil {
			owners[match[1]] = result.CFG
		}
	}
	return owners
}

func interiorLandings(owners map[string]*cfg.Graph) []InteriorLanding {
	type counts struct{ blockStarts, inside int }
	positions := make(map[decoder.DecodeKey]counts)
	for _, graph := range owners {
		for _, block := range graph.Blocks {
			for i, instruction := range block.Instructions {
				count := positions[instruction.Key]
				if i == 0 {
					count.blockStarts++
				} else {
					count.inside++
				}
				positions[instruction.Key] = count
			}
		}
	}
	targets := make(map[decoder.DecodeKey]map[uint32]bool)
	for target, position := range positions {
		if position.blockStarts != 0 && position.inside != 0 {
			targets[target] = make(map[uint32]bool)
		}
	}
	for _, graph := range owners {
		for _, block := range graph.Blocks {
			for _, successor := range block.Successors {
				if sites := targets[successor]; sites != nil {
					sites[block.Last().Key.PC] = true
				}
			}
		}
	}
	var landings []InteriorLanding
	for target, sites := range targets {
		position := positions[target]
		landing := InteriorLanding{
			PC: target.PC, M: target.M, X: target.X, PStack: target.PStack, PDepth: target.PDepth,
			BlockStarts: position.blockStarts, InsideBlocks: position.inside,
		}
		for source := range sites {
			landing.IncomingSites = append(landing.IncomingSites, source)
		}
		sort.Slice(landing.IncomingSites, func(i, j int) bool { return landing.IncomingSites[i] < landing.IncomingSites[j] })
		landings = append(landings, landing)
	}
	sort.Slice(landings, func(i, j int) bool {
		a, b := landings[i], landings[j]
		if len(a.IncomingSites) != len(b.IncomingSites) {
			return len(a.IncomingSites) > len(b.IncomingSites)
		}
		if a.BlockStarts+a.InsideBlocks != b.BlockStarts+b.InsideBlocks {
			return a.BlockStarts+a.InsideBlocks > b.BlockStarts+b.InsideBlocks
		}
		av := [...]uint32{a.PC, uint32(a.M), uint32(a.X), uint32(a.PDepth), a.PStack}
		bv := [...]uint32{b.PC, uint32(b.M), uint32(b.X), uint32(b.PDepth), b.PStack}
		for k := range av {
			if av[k] != bv[k] {
				return av[k] < bv[k]
			}
		}
		return false
	})
	return landings
}

func sortedIntersectionLabels(blocks map[string]*intersectionBlock) []string {
	var labels []string
	for label := range blocks {
		labels = append(labels, label)
	}
	sort.Strings(labels)
	return labels
}

// Locate the original host labels in the final generated C and validate their
// successors against the decoded graph. Compact passes may have changed a
// block's representation. The matched native body must still be exact.
func intersectionOwners(file, source string, graphs map[string]*cfg.Graph) []*intersectionOwner {
	var owners []*intersectionOwner
	for id, match := range compactFunction.FindAllStringSubmatchIndex(source, -1) {
		name := source[match[2]:match[3]]
		graph := graphs[name]
		if graph == nil || len(graph.Blocks) < 1 {
			continue
		}
		start := match[1]
		end := strings.Index(source[start:], "\n}\n")
		if end < 0 {
			continue
		}
		body := source[start : start+end+1]
		labels := compactRegionLabel.FindAllStringSubmatchIndex(body, -1)
		if len(labels) == 0 {
			continue
		}
		guest := make(map[string]decoder.DecodeKey, len(graph.Blocks))
		ambiguous := false
		for key := range graph.Blocks {
			tag := label(key)
			if _, exists := guest[tag]; exists {
				ambiguous = true
				break
			}
			guest[tag] = key
		}
		if ambiguous {
			continue
		}
		owner := &intersectionOwner{id: id, file: file, name: name, blocks: make(map[string]*intersectionBlock)}
		ordered := make([]*intersectionBlock, 0, len(labels))
		for i, loc := range labels {
			tag := body[loc[2]:loc[3]]
			key, known := guest[tag]
			if !known || owner.blocks[tag] != nil {
				ambiguous = true
				break
			}
			limit := len(body)
			if i+1 < len(labels) {
				limit = labels[i+1][0]
			} else if epilogue := compactRegionFall.FindStringIndex(body); epilogue != nil {
				limit = epilogue[0]
			}
			if limit < loc[1] {
				ambiguous = true
				break
			}
			block := &intersectionBlock{
				key: key, guests: graph.Blocks[key].Successors,
				label: tag, body: body[loc[1]:limit], owner: owner,
				span: compactRegionBlock{begin: start + loc[0], statements: start + loc[1], end: start + limit},
			}
			owner.blocks[tag] = block
			ordered = append(ordered, block)
		}
		if ambiguous {
			continue
		}
		ordered[0].entry = true
		for _, transfer := range compactRegionGoto.FindAllStringSubmatch(body[:labels[0][0]], -1) {
			if target := owner.blocks[transfer[1]]; target != nil {
				target.entry = true
			}
		}
		for i, block := range ordered {
			for _, transfer := range compactRegionGoto.FindAllStringSubmatch(block.body, -1) {
				target := owner.blocks[transfer[1]]
				if target == nil {
					block.body = ""
					continue
				}
				block.transfers = append(block.transfers, transfer[1])
				target.predecessors = append(target.predecessors, block)
			}
			if i+1 < len(ordered) && !compactRegionExit.MatchString(block.body) {
				ordered[i+1].predecessors = append(ordered[i+1].predecessors, block)
			}
		}
		for _, block := range ordered {
			expected := make(map[string]bool, len(block.guests))
			for _, target := range block.guests {
				expected[label(target)] = true
			}
			for _, actual := range block.transfers {
				if !expected[actual] {
					// Retain this block as an incoming owner predecessor.
					// It cannot supply a block body to a shared region.
					block.body = ""
				}
			}
		}
		owners = append(owners, owner)
	}
	return owners
}

func writeIntersection(component []*intersectionNode, header, support *strings.Builder, edits map[string][]compactEdit, declared map[string]bool, stats *IntersectionStats) bool {
	inside := make(map[*intersectionNode]bool, len(component))
	aliases := make(map[string]string, len(component))
	for id, node := range component {
		inside[node] = true
		aliases[node.label] = fmt.Sprintf("L_shared_%d", id)
	}

	entries := make([]int, 0, 4)
	exits := make(map[string]int)
	var exitLabels []string
	sourceBytes := 0
	for id, node := range component {
		sourceBytes += len(node.sites[0].body)
		entry := false
		for _, site := range node.sites {
			entry = entry || site.entry
			for _, predecessor := range site.predecessors {
				entry = entry || !inside[predecessor.group]
			}
		}
		if entry {
			entries = append(entries, id)
		}
		for _, label := range node.sites[0].transfers {
			if aliases[label] != "" {
				continue
			}
			if _, found := exits[label]; !found {
				exits[label] = len(exitLabels)
				exitLabels = append(exitLabels, label)
			}
		}
	}
	if len(entries) == 0 || len(entries) > 4 || len(exitLabels) > 4 ||
		sourceBytes*(len(component[0].sites)-1) < 520+100*len(entries)+100*len(exitLabels) {
		return false
	}

	var body strings.Builder
	if len(entries) > 1 {
		body.WriteString("    switch (selector) {\n")
		for i, id := range entries {
			fmt.Fprintf(&body, "    case %du: goto %s;\n", i, aliases[component[id].label])
		}
		body.WriteString("    default: return RECOMP_RETURN_NORMAL;\n    }\n")
	} else if entries[0] != 0 {
		fmt.Fprintf(&body, "    goto %s;\n", aliases[component[entries[0]].label])
	}
	for _, node := range component {
		block := node.sites[0]
		source := canonicalCompactRegionBlock(block.body, strconv.Quote(block.owner.name), aliases)
		source = intersectionGoto.ReplaceAllStringFunc(source, func(token string) string {
			if !strings.HasPrefix(token, "goto ") {
				return token
			}
			label := token[len("goto ") : len(token)-1]
			if exit, found := exits[label]; found {
				return fmt.Sprintf("return 0x%05xu;", 0x10000+exit)
			}
			return token
		})
		fmt.Fprintf(&body, "  %s: {\n%s    }\n", aliases[node.label], source)
	}
	returnType := "RecompReturn"
	if len(exitLabels) > 0 {
		returnType = "int"
	}
	params := "CpuState *cpu, uint16 _entry_s, uint8 _hrv, const char *owner_name"
	if len(entries) > 1 {
		params += ", unsigned selector"
	}
	name := compactBodyName("intersection", returnType+"("+params+")\n"+body.String())
	if !declared[name] {
		declared[name] = true
		stats.Helpers++
		declaration := fmt.Sprintf("%s %s(%s)", returnType, name, params)
		fmt.Fprintf(header, "%s;\n", declaration)
		fmt.Fprintf(support, "\nNOINLINE %s {\n%s}\n", declaration, body.String())
	}

	for id, node := range component {
		selector := sort.SearchInts(entries, id)
		entry := selector < len(entries) && entries[selector] == id
		for _, block := range node.sites {
			if !entry {
				edits[block.owner.file] = append(edits[block.owner.file], compactEdit{block.span.begin, block.span.end, ""})
				continue
			}
			call := fmt.Sprintf("%s(cpu, _entry_s, _hrv, %q", name, block.owner.name)
			if len(entries) > 1 {
				call += fmt.Sprintf(", %du", selector)
			}
			call += ")"
			var stub strings.Builder
			if len(exitLabels) == 0 {
				fmt.Fprintf(&stub, "    return %s;\n", call)
			} else {
				fmt.Fprintf(&stub, "    { int _intersection_result = %s;\n", call)
				for _, label := range exitLabels {
					fmt.Fprintf(&stub, "      if (_intersection_result == 0x%05xu) goto %s;\n", 0x10000+exits[label], label)
				}
				stub.WriteString("      return (RecompReturn)_intersection_result; }\n")
			}
			edits[block.owner.file] = append(edits[block.owner.file], compactEdit{block.span.statements, block.span.end, stub.String()})
		}
	}
	stats.Regions++
	stats.Owners += len(component[0].sites)
	stats.Blocks += len(component) * (len(component[0].sites) - 1)
	return true
}
