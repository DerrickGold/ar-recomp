package codegen

import (
	"strings"
	"testing"
)

func TestCompactRoutesBorrowOnlyIdenticalRegistrySlots(t *testing.T) {
	catalog := NewCompactCatalog()
	vector := [4]string{"f00", "", "f10", "f11"}
	route := compactRoute{address: 0x9ce380, slots: vector, missing: [4]string{"", "f01", "", ""}}
	catalog.routes["sr_borrowed"] = route
	route.slots[1] = "f11"
	catalog.routes["sr_private"] = route
	header, source := catalog.SourcesWithRegistry(nil, []DispatchRow{{Address: 0x1ce380, Slots: vector}})
	if !strings.Contains(header, "typedef SrCallRoute SrCompactRoute;") ||
		!strings.Contains(source, "sr_borrowed = {0x9ce380u, g_dispatch_table[0].variant, sr_borrowed_missing}") ||
		!strings.Contains(source, "sr_private = {0x9ce380u, sr_private_slots, NULL}") {
		t.Fatalf("unexpected compact route selection: %s\n%s", header, source)
	}
}
