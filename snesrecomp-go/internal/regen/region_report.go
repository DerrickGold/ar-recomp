package regen

import (
	"encoding/json"
	"fmt"
	"os"
	"slices"
	"sort"

	"github.com/DerrickGold/snesrecomp-go/internal/config"
	"github.com/DerrickGold/snesrecomp-go/internal/emitter"
	"github.com/DerrickGold/snesrecomp-go/internal/graph"
)

// RegionRoot labels a guest entry as the starting point of a known-path group.
type RegionRoot struct {
	Group string `json:"group"`
	PC    uint32 `json:"pc"`
}

// RegionDispatch is a caller-supplied condition for a rooted group. Only
// these decoded table targets are traversed at the site for that group.
type RegionDispatch struct {
	Group  string `json:"group"`
	Site   uint32 `json:"site"`
	Target uint32 `json:"target"`
}

type rootedEdge struct {
	target   int
	site     uint32
	dispatch bool
}

type ownedRootedEdge struct {
	owner int
	edge  rootedEdge
}

type regionRoutine struct {
	PC        uint32                   `json:"pc"`
	M         uint8                    `json:"m"`
	X         uint8                    `json:"x"`
	Symbol    string                   `json:"symbol"`
	Inventory *emitter.RegionInventory `json:"inventory,omitempty"`
	Boundary  string                   `json:"boundary,omitempty"`
}

type regionGroup struct {
	Name           string           `json:"name"`
	Dispatch       []RegionDispatch `json:"dispatch_conditions,omitempty"`
	UnusedDispatch []RegionDispatch `json:"unused_dispatch_conditions,omitempty"`
	ExcludedEdges  int              `json:"excluded_dispatch_edges,omitempty"`
	Roots          []uint32         `json:"roots"`
	KnownEntries   []uint32         `json:"known_entries"`
	OpenTransfers  int              `json:"open_transfers"`
	MissingRoots   []uint32         `json:"missing_roots,omitempty"`
}

type regionMembership struct {
	PC     uint32   `json:"pc"`
	Groups []string `json:"groups"`
}

type regionReport struct {
	Version          int                       `json:"version"`
	InteriorLandings []emitter.InteriorLanding `json:"interior_landings,omitempty"`
	Routines         []regionRoutine           `json:"routines"`
	CyclicEntries    [][]uint32                `json:"cyclic_entry_components"`
	MatchingLoops    [][]uint32                `json:"matching_loop_headers"`
	MatchingRoutines [][]uint32                `json:"matching_closed_entries"`
	VectorRoots      []RegionRoot              `json:"vector_roots"`
	Groups           []regionGroup             `json:"groups"`
	Membership       []regionMembership        `json:"group_membership"`
	KnownTransfers   int                       `json:"known_transfers"`
	OpenTransfers    int                       `json:"open_transfers"`
}

func (repo *repository) writeRegionReport(path string, roots []RegionRoot, conditions []RegionDispatch, results map[byte][]*emitter.FunctionResult) error {
	var routines []regionRoutine
	var functions []*emitter.FunctionResult
	for _, bank := range repo.banks {
		for i, result := range results[bank.ID] {
			if result == nil {
				continue
			}
			functions = append(functions, result)
			entry := bank.Config.Entries[i]
			routine := regionRoutine{
				PC: uint32(bank.ID)<<16 | uint32(entry.Start), M: entry.EntryMX.M & 1, X: entry.EntryMX.X & 1,
				Inventory: result.RegionInventory,
			}
			routine.Symbol = fmt.Sprintf("%s_M%dX%d", entry.Name, routine.M, routine.X)
			switch {
			case routine.Inventory == nil:
				routine.Boundary = "no_lowered_body"
			case bank.Config.HLEFunctionsIf[entry.Start].Function != "":
				routine.Boundary = "conditional_native_entry"
			}
			routines = append(routines, routine)
		}
	}
	var vectors []RegionRoot
	for _, entry := range config.AppendAutoVectorEntries(repo.image, nil) {
		root := RegionRoot{Group: entry.Name, PC: uint32(entry.Start)}
		if len(vectors) == 0 || root != vectors[len(vectors)-1] {
			vectors = append(vectors, root)
		}
	}
	canonicalPC := func(pc uint32) uint32 {
		return uint32(canonicalBank(repo.byBank, byte(pc>>16)))<<16 | (pc & 0xffff)
	}
	report := buildRegionReport(routines, vectors, roots, conditions, canonicalPC)
	report.InteriorLandings = emitter.InteriorLandings(functions)
	data, err := json.Marshal(report)
	if err != nil {
		return err
	}
	return os.WriteFile(path, append(data, '\n'), 0o644)
}

// The whole-ROM view projects variant references to guest entry PCs. This
// conservatively includes all available M/X bodies at a reached address.
// The report keeps the original variants and typed local CFGs for inspection.
func buildRegionReport(routines []regionRoutine, vectors, roots []RegionRoot, conditions []RegionDispatch, canonicalPC func(uint32) uint32) regionReport {
	report := regionReport{Version: 1, Routines: routines, VectorRoots: vectors}
	addressSet := make(map[uint32]bool)
	for _, routine := range routines {
		addressSet[routine.PC] = true
	}
	addresses := sortedPCs(addressSet)
	ids := make(map[uint32]int, len(addresses))
	for id, address := range addresses {
		ids[address] = id
	}
	successors := make([][]int, len(addresses))
	rooted := make([][]rootedEdge, len(addresses))
	uniqueEdges := make(map[ownedRootedEdge]bool)
	open := make([]int, len(addresses))
	boundaries := make(map[uint32]map[emitter.RegionBoundary]bool)
	known := make(map[[2]int]bool)
	loops := make(map[string]map[uint32]bool)
	closedRoutines := make(map[string]map[uint32]bool)
	for _, routine := range routines {
		id := ids[routine.PC]
		if routine.Boundary != "" {
			open[id]++
		}
		if routine.Inventory == nil {
			continue
		}
		if boundaries[routine.PC] == nil {
			boundaries[routine.PC] = make(map[emitter.RegionBoundary]bool)
		}
		for _, site := range routine.Inventory.OpenSites {
			boundaries[routine.PC][site] = true
		}
		for _, edge := range routine.Inventory.References {
			target, found := ids[edge.To]
			if !found {
				target, found = ids[canonicalPC(edge.To)]
			}
			if !found {
				boundaries[routine.PC][emitter.RegionBoundary{PC: edge.From, Kind: "missing_entry"}] = true
				continue
			}
			rootEdge := rootedEdge{target: target, site: edge.From, dispatch: edge.Kind == "dispatch"}
			key := ownedRootedEdge{id, rootEdge}
			if !uniqueEdges[key] {
				uniqueEdges[key] = true
				rooted[id] = append(rooted[id], rootEdge)
			}

			pair := [2]int{id, target}
			if !known[pair] {
				known[pair] = true
				successors[id] = append(successors[id], target)
				report.KnownTransfers++
			}
		}
		recordRegionMatch(closedRoutines, routine.Inventory.ClosedRoutineFingerprint, routine.PC)
		for _, loop := range routine.Inventory.Loops {
			if loop.Fingerprint != "" {
				recordRegionMatch(loops, loop.Fingerprint, routine.Inventory.Blocks[loop.Entries[0]].PC)
			}
		}
	}
	for id, pc := range addresses {
		sort.Ints(successors[id])
		open[id] += len(boundaries[pc])
		report.OpenTransfers += open[id]
	}
	for _, component := range graph.Components(successors) {
		if len(component) == 1 && !known[[2]int{component[0], component[0]}] {
			continue
		}
		var pcs []uint32
		for _, id := range component {
			pcs = append(pcs, addresses[id])
		}
		sort.Slice(pcs, func(i, j int) bool { return pcs[i] < pcs[j] })
		report.CyclicEntries = append(report.CyclicEntries, pcs)
	}
	report.MatchingLoops = matchingRegions(loops)
	report.MatchingRoutines = matchingRegions(closedRoutines)

	byGroup := make(map[string]map[uint32]bool)
	for _, root := range roots {
		if byGroup[root.Group] == nil {
			byGroup[root.Group] = make(map[uint32]bool)
		}
		byGroup[root.Group][root.PC] = true
	}
	names := make([]string, 0, len(byGroup))
	for name := range byGroup {
		names = append(names, name)
	}
	sort.Strings(names)
	members := make(map[uint32][]string)
	for _, name := range names {
		group := regionGroup{Name: name, Roots: sortedPCs(byGroup[name])}
		allowed := make(map[uint32]map[uint32]bool)
		for _, condition := range conditions {
			if condition.Group != name {
				continue
			}
			site, target := condition.Site, canonicalPC(condition.Target)
			if allowed[site] == nil {
				allowed[site] = make(map[uint32]bool)
			}
			if !allowed[site][target] {
				allowed[site][target] = true
				group.Dispatch = append(group.Dispatch, condition)
			}
		}
		used := make(map[[2]uint32]bool)
		seen := make(map[uint32]bool)
		var pending []int
		for _, root := range group.Roots {
			id, found := ids[root]
			if !found {
				id, found = ids[canonicalPC(root)]
			}
			if found {
				pending = append(pending, id)
			} else {
				group.MissingRoots = append(group.MissingRoots, root)
			}
		}
		for i := 0; i < len(pending); i++ {
			id := pending[i]
			if seen[addresses[id]] {
				continue
			}
			seen[addresses[id]] = true
			group.OpenTransfers += open[id]
			for _, edge := range rooted[id] {
				target := addresses[edge.target]
				if edge.dispatch && allowed[edge.site] != nil {
					if !allowed[edge.site][canonicalPC(target)] {
						group.ExcludedEdges++
						continue
					}
					used[[2]uint32{edge.site, canonicalPC(target)}] = true
				}
				pending = append(pending, edge.target)
			}
		}
		for _, condition := range group.Dispatch {
			if !used[[2]uint32{condition.Site, canonicalPC(condition.Target)}] {
				group.UnusedDispatch = append(group.UnusedDispatch, condition)
			}
		}
		group.KnownEntries = sortedPCs(seen)
		report.Groups = append(report.Groups, group)
		for _, pc := range group.KnownEntries {
			members[pc] = append(members[pc], name)
		}
	}
	for _, pc := range addresses {
		if len(members[pc]) > 0 {
			report.Membership = append(report.Membership, regionMembership{PC: pc, Groups: members[pc]})
		}
	}
	return report
}

func recordRegionMatch(groups map[string]map[uint32]bool, fingerprint string, pc uint32) {
	if fingerprint == "" {
		return
	}
	if groups[fingerprint] == nil {
		groups[fingerprint] = make(map[uint32]bool)
	}
	groups[fingerprint][pc] = true
}

func matchingRegions(groups map[string]map[uint32]bool) [][]uint32 {
	var matches [][]uint32
	seen := make(map[string]bool)
	for _, set := range groups {
		if len(set) >= 2 {
			pcs := sortedPCs(set)
			key := fmt.Sprint(pcs)
			if !seen[key] {
				seen[key] = true
				matches = append(matches, pcs)
			}
		}
	}
	slices.SortFunc(matches, slices.Compare[[]uint32, uint32])
	return matches
}

func sortedPCs(set map[uint32]bool) []uint32 {
	pcs := make([]uint32, 0, len(set))
	for pc := range set {
		pcs = append(pcs, pc)
	}
	sort.Slice(pcs, func(i, j int) bool { return pcs[i] < pcs[j] })
	return pcs
}
