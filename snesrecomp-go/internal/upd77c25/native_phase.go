package upd77c25

import (
	"fmt"
	"strings"
)

const maxNativePhaseNodes = 128

// phaseState describes control that a resumed wait phase can know without
// inspecting any arithmetic registers or its caller's hardware stack.
type phaseState struct {
	pc    int
	stack [4]int
	depth int
	ready bool
}

type phaseNode struct {
	state     phaseState
	edges     []int // fallthrough first on conditional jumps
	condition string
}

type nativePhase struct {
	start int
	nodes []phaseNode
}

func nativeCommandPhases(p *Program, a *analysis, imageSHA string) []nativePhase {
	// DSP-1 firmware as validated by the port-byte lockstep checks. These
	// addresses identify command $04 only in this firmware revision.
	if imageSHA != "91e87d11e1c30d172556bed2211cce2efa94ba595f58c5d264809ef4d363a97b" {
		return nil
	}
	var phases []nativePhase
	for _, pair := range [][2]int{{0x1f3, 0x1f7}, {0x1f7, 0x1fc}, {0x1fc, 0x000}} {
		if phase, ok := proveNativePhase(p, a, pair[0], pair[1]); ok {
			phases = append(phases, phase)
		}
	}
	return phases
}

// proveNativePhase accepts a bounded, acyclic graph from a wait resumed
// with RQM clear to one known wait with RQM set. Every return must pop a
// call made within the phase, and every exit must restore the stack depth.
// With fewer nodes than the generic transfer budget, no edge can stall.
func proveNativePhase(p *Program, a *analysis, start, end int) (nativePhase, bool) {
	phase := nativePhase{start: start}
	if !waitsForHost(p.Code[start], start) {
		return phase, false
	}
	seen := make(map[phaseState]int)
	active := make(map[phaseState]bool)
	var visit func(phaseState) (int, bool)
	visit = func(state phaseState) (int, bool) {
		if id, ok := seen[state]; ok {
			return id, !active[state]
		}
		if !a.reachable[state.pc] || len(phase.nodes) == maxNativePhaseNodes {
			return 0, false
		}
		id := len(phase.nodes)
		seen[state], active[state] = id, true
		phase.nodes = append(phase.nodes, phaseNode{state: state})
		word := p.Code[state.pc]
		if state.ready && waitsForHost(word, state.pc) {
			delete(active, state)
			return id, state.pc == end && state.depth == 0
		}
		next := state
		next.pc = (state.pc + 1) & pcMask
		var condition string
		var successors []phaseState
		switch form(word) {
		case formJump:
			code := branch(word)
			switch {
			case !definedJump(code):
				return 0, false
			case code == brCall:
				if state.depth == len(state.stack) {
					return 0, false
				}
				next.stack[state.depth] = next.pc
				next.depth++
				next.pc = target(word)
			case code == brJmp, code == 0x0b4, code == 0x0b8,
				code == brJrqm && state.ready, code == brJnrqm && !state.ready:
				next.pc = target(word)
			case code != brJrqm && code != brJnrqm:
				if condition = jumpCondition(code); condition != "" {
					taken := next
					taken.pc = target(word)
					successors = append(successors, taken)
				}
			}
		default:
			next.ready = state.ready || dest(word) == 0x6 ||
				(form(word) != formLoad && source(word) == srcDr)
			if form(word) != formLoad && returns(word) {
				if state.depth == 0 {
					return 0, false
				}
				next.depth--
				next.pc = next.stack[next.depth]
				next.stack[next.depth] = 0
			}
		}
		for _, successor := range append([]phaseState{next}, successors...) {
			to, ok := visit(successor)
			if !ok {
				return 0, false
			}
			phase.nodes[id].edges = append(phase.nodes[id].edges, to)
		}
		phase.nodes[id].condition = condition
		delete(active, state)
		return id, true
	}
	_, ok := visit(phaseState{pc: start})
	return phase, ok
}

func (phase nativePhase) emit(b *strings.Builder, p *Program, a *analysis) {
	fmt.Fprintf(b, `#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static void NativePhase%03x(SrUpd77c25State *s) {
    uint32_t product = s->product;
    uint16_t rp = s->rp, k = s->k, l = s->l, a = s->acc_a, b = s->acc_b;
    uint16_t tr = s->tr, trb = s->trb, sr = s->sr, dr = s->dr;
    uint8_t dp = s->dp, sp = s->sp, fa = s->flag_a, fb = s->flag_b;
    uint16_t *const ram = s->ram;
    uint32_t cycles = 0;
    (void)ram;
    goto N0;
`, phase.start)
	for id, node := range phase.nodes {
		pc := node.state.pc
		word := p.Code[pc]
		fmt.Fprintf(b, "N%d:\n", id)
		if len(node.edges) == 0 {
			fmt.Fprintf(b, "    SAVE(0x%03x); return;\n", pc)
			continue
		}
		b.WriteString("    ++cycles;\n")
		switch form(word) {
		case formJump:
			if branch(word) == brCall {
				fmt.Fprintf(b, "    PUSH(0x%03x);\n", (pc+1)&pcMask)
			}
		case formLoad:
			fmt.Fprintf(b, "    { const uint16_t bus = 0x%04x;%s }\n", immediate(word), destination(dest(word)))
		default:
			emitAlu(b, a, word, pc)
			if returns(word) {
				b.WriteString("    (void)POP();\n")
			}
		}
		if node.condition != "" {
			fmt.Fprintf(b, "    if (%s) goto N%d;\n", node.condition, node.edges[1])
		}
		fmt.Fprintf(b, "    goto N%d;\n", node.edges[0])
	}
	b.WriteString("}\n\n")
}
