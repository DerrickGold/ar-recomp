package emitter

import (
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
)

func TestMatchBranchRegionPreservesTraceOrderAndRejectsSharedFallthrough(t *testing.T) {
	taken := decoder.DecodeKey{PC: 0x808050}
	fallKey := decoder.DecodeKey{PC: 0x808008}
	next := decoder.DecodeKey{PC: 0x808020}
	owner := &intersectionOwner{blocks: make(map[string]*intersectionBlock)}
	head := &intersectionBlock{
		owner: owner, guests: []decoder.DecodeKey{fallKey, taken},
		body: "    cpu_trace_block(cpu, 0x808000);\n    WatchdogCheck();\n" +
			"    uint8 _v1 = 2;\n    cpu->A = _v1;\n" +
			"    if (cpu->_flag_C == 1) { goto L_8050_M0X0; }\n" +
			"    goto L_8008_M0X0; /* fall-through */\n",
	}
	fall := &intersectionBlock{
		owner: owner, guests: []decoder.DecodeKey{next}, transfers: []string{label(next)},
		predecessors: []*intersectionBlock{head},
		body: "    sr_compact_run_block(cpu, sr_compact_record_example, 0x808008u);\n" +
			"    goto L_8020_M0X0; /* implicit fall-through */\n",
	}
	owner.blocks[label(fallKey)] = fall
	body, site, ok := matchBranchRegion("bank80.c", head)
	if !ok || site.taken != label(taken) || site.next != label(next) ||
		site.trace != [2]string{"0x808000", "0x808008"} ||
		!strings.Contains(body, "cpu_trace_block(cpu, head_pc);\n    WatchdogCheck();") ||
		!strings.Contains(body, "if (cpu->_flag_C == 1) { return 1u; }\n    {\n    sr_compact_run_block(cpu, sr_compact_record_example, fall_pc);") {
		t.Fatalf("branch outline lost its execution or trace contract: %v, %#v\n%s", ok, site, body)
	}
	original := head.body
	head.body = strings.ReplaceAll(head.body, "    uint8 _v1 = 2;\n    cpu->A = _v1;\n", "")
	if _, _, ok := matchBranchRegion("bank80.c", head); ok {
		t.Fatal("outlined a branch with too little guest work")
	}
	head.body = original
	fall.predecessors = append(fall.predecessors, &intersectionBlock{})
	if _, _, ok := matchBranchRegion("bank80.c", head); ok {
		t.Fatal("outlined a fall-through block reachable from another edge")
	}
}
