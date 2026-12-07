package regen

import (
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/emitter"
)

func TestRegionReportAppliesConditionsOnlyToNamedGroup(t *testing.T) {
	routines := []regionRoutine{
		{PC: 0x008000, Inventory: &emitter.RegionInventory{References: []emitter.RegionTransfer{
			{From: 0x008005, To: 0x008100, Kind: "dispatch"},
			{From: 0x008005, To: 0x008200, Kind: "dispatch"},
			{From: 0x008008, To: 0x808300, Kind: "call"},
			{From: 0x008009, To: 0x008400, Kind: "call"},
		}}},
		{PC: 0x008100, Boundary: "conditional_native_entry"},
		{PC: 0x008200, Inventory: &emitter.RegionInventory{References: []emitter.RegionTransfer{
			{From: 0x008204, To: 0x008000, Kind: "call"},
		}}},
		{PC: 0x008300},
	}
	report := buildRegionReport(routines, nil, []RegionRoot{
		{Group: "all", PC: 0x008000},
		{Group: "one", PC: 0x008000},
		{Group: "one", PC: 0x008500},
	}, []RegionDispatch{
		{Group: "one", Site: 0x008005, Target: 0x008100},
		{Group: "one", Site: 0x008010, Target: 0x008200},
	}, func(pc uint32) uint32 { return pc &^ 0x800000 })
	if len(report.Groups) != 2 || len(report.Groups[0].KnownEntries) != 4 {
		t.Fatalf("unconditional group lost an edge: %+v", report.Groups)
	}
	one := report.Groups[1]
	if len(one.KnownEntries) != 3 || one.KnownEntries[2] != 0x008300 ||
		len(one.MissingRoots) != 1 || len(one.UnusedDispatch) != 1 || one.ExcludedEdges != 1 || one.OpenTransfers != 2 {
		t.Fatalf("conditional group lost a call or hid a boundary: %+v", one)
	}
	if len(report.CyclicEntries) != 1 || len(report.CyclicEntries[0]) != 2 {
		t.Fatalf("expected a two-routine cycle: %v", report.CyclicEntries)
	}
}
