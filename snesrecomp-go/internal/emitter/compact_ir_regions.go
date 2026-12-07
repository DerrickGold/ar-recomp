package emitter

import (
	"fmt"
	"sort"
	"strings"

	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
	"github.com/DerrickGold/snesrecomp-go/internal/ir"
)

type compactIRBlock struct {
	label, statements string
	entry             bool
}

type compactIRRegion struct {
	key    string
	blocks []compactIRBlock
}

type compactIRPlan struct {
	key     string
	blocks  []int
	entries []bool
}

// Form regions from the lowered guest graph before emitting any C. Every
// successor is local, and the entry set includes every incoming edge.
func planCompactIRRegions(flow ir.RoutineFlow, order []decoder.DecodeKey) []compactIRPlan {
	predecessors := make([][]int, len(flow.Blocks))
	shapes := make([]string, len(flow.Blocks))
	eligible := make([]bool, len(flow.Blocks))
	labels := make(map[string]bool, len(order))
	for _, key := range order {
		name := label(key)
		if labels[name] {
			return nil
		}
		labels[name] = true
	}
	for i, block := range flow.Blocks {
		for _, edge := range block.Exit.Edges {
			if edge.Target >= 0 {
				predecessors[edge.Target] = append(predecessors[edge.Target], i)
			}
		}
		eligible[i] = canShareIRBlock(block)
		if eligible[i] {
			var shape strings.Builder
			fmt.Fprintf(&shape, "%06x\n", block.PC)
			for _, ops := range block.Instructions {
				shape.WriteString(ir.OperationKey(ir.CanonicalValues(ops)))
				shape.WriteByte('\n')
			}
			shapes[i] = shape.String()
		}
	}
	var regions []compactIRPlan
	for root := range flow.Blocks {
		if !eligible[root] || len(flow.Blocks[root].Exit.Edges) == 0 {
			continue
		}
		blocks := compactIRClosure(root, flow.Blocks, eligible)
		if len(blocks) < 2 {
			continue
		}
		sort.Slice(blocks[1:], func(a, b int) bool { return label(order[blocks[a+1]]) < label(order[blocks[b+1]]) })
		internal := make(map[int]int, len(blocks))
		for i, block := range blocks {
			internal[block] = i
		}
		var key strings.Builder
		region := compactIRPlan{blocks: blocks}
		entries := 0
		for i, block := range blocks {
			entry := i == 0 || flow.Entry == block
			for _, predecessor := range predecessors[block] {
				if _, inside := internal[predecessor]; !inside {
					entry = true
				}
			}
			if entry {
				entries++
			}
			fmt.Fprintf(&key, "entry=%t\n%s", entry, shapes[block])
			for _, edge := range flow.Blocks[block].Exit.Edges {
				fmt.Fprintf(&key, "edge %d -> %d\n", edge.Kind, internal[edge.Target])
			}
			region.entries = append(region.entries, entry)
		}
		if entries <= 3 {
			region.key = key.String()
			regions = append(regions, region)
		}
	}
	return regions
}

// The C backend still has owner-specific or synthetic control transfers.
// Verify that it emitted the modeled edges and that any extra incoming edge
// reaches a declared entry before turning a plan into an output candidate.
func verifyCompactIRRegions(plans []compactIRPlan, flow ir.RoutineFlow, order []decoder.DecodeKey, blockLines map[decoder.DecodeKey][]string) []compactIRRegion {
	statements := make([]string, len(order))
	eligible := make([]bool, len(order))
	extraPredecessor := make([]bool, len(order))
	labels := make(map[string]int, len(order))
	for i, key := range order {
		labels[label(key)] = i
	}
	for i, key := range order {
		body := strings.Join(emitBlockStatements(key, blockLines[key]), "\n") + "\n"
		statements[i] = body
		eligible[i] = compactRegionBlockSafe(body)
		for _, transfer := range compactRegionGoto.FindAllStringSubmatch(body, -1) {
			target, found := labels[transfer[1]]
			if !found {
				eligible[i] = false
				continue
			}
			predicted := false
			for _, edge := range flow.Blocks[i].Exit.Edges {
				predicted = predicted || edge.Target == target
			}
			if !predicted {
				eligible[i] = false
				extraPredecessor[target] = true
			}
		}
		if i+1 < len(order) && !compactRegionExit.MatchString(body) {
			extraPredecessor[i+1] = true
		}
	}
	var regions []compactIRRegion
	for _, plan := range plans {
		region := compactIRRegion{key: plan.key}
		bytes, entries := 0, 0
		for i, block := range plan.blocks {
			entry := plan.entries[i]
			if !eligible[block] || (extraPredecessor[block] && !entry) {
				break
			}
			region.blocks = append(region.blocks, compactIRBlock{label(order[block]), statements[block], entry})
			bytes += len(statements[block])
			if entry {
				entries++
			}
		}
		if len(region.blocks) == len(plan.blocks) && bytes >= 480+240*(entries-1) {
			regions = append(regions, region)
		}
	}
	return regions
}

func canShareIRBlock(block ir.FlowBlock) bool {
	if block.Exit.Opaque || block.Exit.Call != nil {
		return false
	}
	if len(block.Exit.Edges) == 0 {
		return block.Exit.Return != nil && block.Exit.Frame == ir.CallerFrame
	}
	for _, edge := range block.Exit.Edges {
		if edge.Target < 0 || edge.Kind == ir.FlowResume || edge.Kind == ir.FlowDispatch {
			return false
		}
	}
	return block.Exit.Return == nil
}

func compactIRClosure(root int, blocks []ir.FlowBlock, eligible []bool) []int {
	const maxBlocks = 32
	order := []int{root}
	seen := map[int]bool{root: true}
	for i := 0; i < len(order); i++ {
		block := order[i]
		if !eligible[block] {
			return nil
		}
		for _, edge := range blocks[block].Exit.Edges {
			if !seen[edge.Target] {
				seen[edge.Target] = true
				order = append(order, edge.Target)
			}
		}
		if len(order) > maxBlocks {
			return nil
		}
	}
	return order
}

// CompactFlowIndex holds the typed region candidates for the original
// functions. Post-emission passes can move or replace their C fragments.
type CompactFlowIndex map[string][]compactIRRegion

func IndexCompactFlow(index CompactFlowIndex, results []*FunctionResult) CompactFlowIndex {
	for _, result := range results {
		if len(result.compactFlowRegions) == 0 {
			continue
		}
		match := compactFunction.FindStringSubmatch(result.Source)
		if match == nil {
			continue
		}
		if index == nil {
			index = make(CompactFlowIndex)
		}
		index[match[1]] = result.compactFlowRegions
	}
	return index
}

func findTypedRegions(file, source string, index map[string]*compactRegionGroup, flows CompactFlowIndex) {
	for _, match := range compactFunction.FindAllStringSubmatchIndex(source, -1) {
		start := match[1]
		owner := source[match[2]:match[3]]
		candidates := flows[owner]
		if len(candidates) == 0 {
			continue
		}
		end := strings.Index(source[start:], "\n}\n")
		if end < 0 {
			continue
		}
		body := source[start : start+end+1]
		labels := make(map[string]compactRegionBlock)
		for _, label := range compactRegionLabel.FindAllStringSubmatchIndex(body, -1) {
			labels[body[label[2]:label[3]]] = compactRegionBlock{begin: start + label[0], statements: start + label[1]}
		}
		for _, candidate := range candidates {
			addTypedRegion(file, owner, source, index, labels, candidate)
		}
	}
}

func addTypedRegion(file, owner, source string, index map[string]*compactRegionGroup, labels map[string]compactRegionBlock, candidate compactIRRegion) {
	site := compactRegionSite{file: file, owner: owner}
	aliases := make(map[string]string, len(candidate.blocks))
	for i, expected := range candidate.blocks {
		block, found := labels[expected.label]
		if !found || !strings.HasPrefix(source[block.statements:], expected.statements) {
			return
		}
		block.end = block.statements + len(expected.statements)
		site.blocks = append(site.blocks, block)
		site.sourceBytes += len(expected.statements)
		aliases[expected.label] = fmt.Sprintf("L_shared_%d", i)
		if expected.entry {
			site.entries = append(site.entries, i)
		}
	}
	var template strings.Builder
	quotedOwner := fmt.Sprintf("%q", owner)
	for _, block := range candidate.blocks {
		fmt.Fprintf(&template, "  %s: {\n", aliases[block.label])
		template.WriteString(canonicalCompactRegionBlock(block.statements, quotedOwner, aliases))
		template.WriteString("    }\n")
	}
	// Preserve site-specific diagnostic and runtime contracts that have no
	// counterpart in the typed guest operations yet.
	body := template.String()
	key := "typed\n" + candidate.key + "\n" + body
	group := index[key]
	if group == nil {
		group = &compactRegionGroup{key: key, body: body, typed: true}
		index[key] = group
	}
	group.sites = append(group.sites, site)
}
