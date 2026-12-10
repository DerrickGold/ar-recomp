// Package upd77c25 translates a NEC uPD77C25 program image into C.
//
// The chip is the processor inside the DSP-1 family of SNES cartridges. Its
// program has no computed jumps: control leaves an instruction for the next
// word, a jump target in the word itself, or a return address a call pushed.
// The whole control flow is therefore known ahead of time, and the program
// becomes one C function with a label per reachable instruction.
//
// The function keeps the interpreter's contract exactly: the same state, the
// same instruction order and the same stopping point, a jump-on-RQM that goes
// backward or to itself while RQM is set. What it leaves out is work nothing
// can observe: an accumulator's flag byte is only formed where some later
// instruction, a return or a wait can read it.
package upd77c25

import (
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"sort"
	"strings"
)

const (
	CodeWords  = 2048
	DataWords  = 1024
	ImageBytes = CodeWords*3 + DataWords*2

	pcMask = CodeWords - 1
)

// Program is the instruction ROM and the data ROM as values.
type Program struct {
	Code [CodeWords]uint32
	Data [DataWords]uint16
}

// Decode reads an 8192-byte image: 2048 words of 24 bits, then 1024 of 16.
func Decode(image []byte, bigEndian bool) (*Program, error) {
	if len(image) != ImageBytes {
		return nil, fmt.Errorf("a uPD77C25 image is %d bytes, not %d", ImageBytes, len(image))
	}
	p := &Program{}
	for i := range p.Code {
		w := image[i*3:]
		if bigEndian {
			p.Code[i] = uint32(w[0])<<16 | uint32(w[1])<<8 | uint32(w[2])
		} else {
			p.Code[i] = uint32(w[2])<<16 | uint32(w[1])<<8 | uint32(w[0])
		}
	}
	for i := range p.Data {
		w := image[CodeWords*3+i*2:]
		if bigEndian {
			p.Data[i] = uint16(w[0])<<8 | uint16(w[1])
		} else {
			p.Data[i] = uint16(w[1])<<8 | uint16(w[0])
		}
	}
	return p, nil
}

// DecodeDetect picks the byte order whose program reads as code: the one that
// reaches a wait for the host without meeting a jump code the chip does not
// define. Both orders failing, or both passing, is an error.
func DecodeDetect(image []byte) (*Program, bool, error) {
	var found *Program
	bigEndian := false
	for _, order := range []bool{false, true} {
		p, err := Decode(image, order)
		if err != nil {
			return nil, false, err
		}
		a := analyze(p)
		if a.undefinedJumps == 0 && len(a.waits) != 0 {
			if found != nil {
				return nil, false, fmt.Errorf("the image reads as a program in both byte orders: name one")
			}
			found, bigEndian = p, order
		}
	}
	if found == nil {
		return nil, false, fmt.Errorf("the image reads as a uPD77C25 program in neither byte order")
	}
	return found, bigEndian, nil
}

// Instruction fields.
func form(w uint32) uint32      { return w >> 22 & 3 }
func returns(w uint32) bool     { return w>>22&1 != 0 }
func operand(w uint32) uint32   { return w >> 20 & 3 }
func aluOp(w uint32) uint32     { return w >> 16 & 15 }
func accB(w uint32) bool        { return w>>15&1 != 0 }
func dpl(w uint32) uint32       { return w >> 13 & 3 }
func dph(w uint32) uint32       { return w >> 9 & 15 }
func rpDec(w uint32) bool       { return w>>8&1 != 0 }
func source(w uint32) uint32    { return w >> 4 & 15 }
func dest(w uint32) uint32      { return w & 15 }
func branch(w uint32) uint32    { return w >> 13 & 0x1ff }
func target(w uint32) int       { return int(w >> 2 & pcMask) }
func immediate(w uint32) uint32 { return w >> 6 & 0xffff }

const (
	formJump = 2
	formLoad = 3

	brJmp    = 0x100
	brCall   = 0x140
	brJnrqm  = 0x0bc
	brJrqm   = 0x0be
	brJnova0 = 0x090

	opNop  = 0x0
	opOr   = 0x1
	opAnd  = 0x2
	opXor  = 0x3
	opSub  = 0x4
	opAdd  = 0x5
	opSbb  = 0x6
	opAdc  = 0x7
	opDec  = 0x8
	opInc  = 0x9
	opNot  = 0xa
	opSar1 = 0xb
	opRcl1 = 0xc
	opSll2 = 0xd
	opSll4 = 0xe
	opXchg = 0xf

	srcSgn = 0x7
	srcDr  = 0x8

	// Flag bits of one accumulator; B's sit six bits up in a liveness set.
	flagS1  = 0x20
	flagS0  = 0x10
	flagC   = 0x08
	flagZ   = 0x04
	flagOv1 = 0x02
	flagOv0 = 0x01
	flagAll = 0x3f
)

func arithmetic(op uint32) bool { return op >= opSub && op <= opInc }

// flagTest returns the flag a conditional jump tests, as a liveness bit, and
// the sense it jumps on. ok is false for every other jump code.
func flagTest(code uint32) (bit uint16, set, ok bool) {
	if code < 0x080 || code > 0x0ae || code&1 != 0 {
		return 0, false, false
	}
	flags := [...]uint16{flagC, flagZ, flagOv0, flagOv1, flagS0, flagS1}
	bit = flags[(code-0x080)>>3]
	if code&4 != 0 {
		bit <<= 6
	}
	return bit, code&2 != 0, true
}

// definedJump reports whether the chip defines a jump code.
func definedJump(code uint32) bool {
	if _, _, ok := flagTest(code); ok {
		return true
	}
	switch code {
	case brJmp, brCall, 0x0b0, 0x0b1, 0x0b2, 0x0b3, 0x0b4, 0x0b6, 0x0b8, 0x0ba, brJnrqm, brJrqm:
		return true
	}
	return false
}

// waitsForHost reports whether the word at pc is where a run stops: a
// jump-on-RQM whose target is not ahead of it.
func waitsForHost(w uint32, pc int) bool {
	return form(w) == formJump && branch(w) == brJrqm && target(w) <= pc
}

type analysis struct {
	reachable      [CodeWords]bool
	leader         [CodeWords]bool // needs a label
	entry          [CodeWords]bool // can be resumed at or returned to
	live           [CodeWords]uint16
	waits          []int
	undefinedJumps int
}

// successors lists where control can go after the word at pc, other than
// through a return. A wait counts as going on to the next word.
func successors(p *Program, pc int) []int {
	w := p.Code[pc]
	next := (pc + 1) & pcMask
	switch form(w) {
	case formJump:
		code := branch(w)
		switch {
		case code == brJmp:
			return []int{target(w)}
		case code == brCall:
			return []int{target(w), next} // the callee, and where its return lands
		case waitsForHost(w, pc):
			return []int{next}
		case !definedJump(code), code == 0x0b6, code == 0x0ba:
			return []int{next} // never taken
		case code == 0x0b4, code == 0x0b8:
			return []int{target(w)} // always taken on a SNES board
		}
		return []int{next, target(w)}
	case formLoad:
		return []int{next}
	}
	if returns(w) {
		return nil
	}
	return []int{next}
}

func analyze(p *Program) *analysis {
	a := &analysis{}
	work := []int{0}
	a.reachable[0], a.leader[0], a.entry[0] = true, true, true
	for len(work) != 0 {
		pc := work[len(work)-1]
		work = work[:len(work)-1]
		w := p.Code[pc]
		next := (pc + 1) & pcMask
		if form(w) == formJump {
			code := branch(w)
			if !definedJump(code) {
				a.undefinedJumps++
			}
			if code == brCall {
				a.entry[next] = true
			}
			if waitsForHost(w, pc) {
				a.waits = append(a.waits, pc)
				a.entry[pc] = true
			}
			if code == brJmp || code == brCall || !waitsForHost(w, pc) {
				a.leader[target(w)] = true
			}
		}
		for _, s := range successors(p, pc) {
			if !a.reachable[s] {
				a.reachable[s] = true
				work = append(work, s)
			}
		}
	}
	for pc := range a.entry {
		if a.entry[pc] {
			a.leader[pc] = true
		}
	}
	sort.Ints(a.waits)
	a.liveness(p)
	return a
}

// liveness computes, for every reachable word, the flag bits that something
// can still read once the word has run. A return and a wait make every bit
// live: the next reader is not known at a return, and at a wait the state is
// what a snapshot or the interpreter would see.
func (a *analysis) liveness(p *Program) {
	const all = flagAll | flagAll<<6
	liveIn := func(pc int, out uint16) uint16 {
		w := p.Code[pc]
		switch form(w) {
		case formJump:
			if waitsForHost(w, pc) {
				return all
			}
			if bit, _, ok := flagTest(branch(w)); ok {
				return out | bit
			}
			return out
		case formLoad:
			return out
		}
		in := out
		shift := uint(0)
		other := uint(6)
		if accB(w) {
			shift, other = 6, 0
		}
		op := aluOp(w)
		switch {
		case op == opNop:
		case arithmetic(op):
			// S0, C, Z and OV0 are formed afresh. S1 and OV1 carry over from
			// before unless the operation overflows, so they stay live.
			in &^= (flagS0 | flagC | flagZ | flagOv0) << shift
		default:
			in &^= flagAll << shift
		}
		if op == opSbb || op == opAdc || op == opRcl1 {
			in |= flagC << other
		}
		if source(w) == srcSgn {
			in |= flagS1
		}
		return in
	}
	in := [CodeWords]uint16{}
	for changed := true; changed; {
		changed = false
		for pc := CodeWords - 1; pc >= 0; pc-- {
			if !a.reachable[pc] {
				continue
			}
			w := p.Code[pc]
			out := uint16(0)
			if form(w) != formJump && form(w) != formLoad && returns(w) {
				out = all
			}
			for _, s := range successors(p, pc) {
				out |= in[s]
			}
			if next := liveIn(pc, out); next != in[pc] || out != a.live[pc] {
				in[pc], a.live[pc] = next, out
				changed = true
			}
		}
	}
}

// Summary describes a translation for the generator's log.
type Summary struct {
	Reachable    int
	Waits        int
	Entries      int
	AluWords     int
	FlagsSkipped int
	ImageSHA256  string
	NativePhases int
}

// Translate returns the C source of the program and what it found. image is
// the file the program was decoded from, for the digest the source carries.
func Translate(p *Program, image []byte) (string, Summary) {
	return TranslateWithOptions(p, image, TranslateOptions{})
}

// TranslateOptions selects optional specializations of the firmware.
type TranslateOptions struct {
	NativeCommands bool
}

// TranslateWithOptions emits the generic translation and any proven native phases.
func TranslateWithOptions(p *Program, image []byte, options TranslateOptions) (string, Summary) {
	a := analyze(p)
	for pc := range p.Code {
		if a.reachable[pc] && doublesUntilOverflow(p, pc) {
			a.leader[(pc+2)&pcMask] = true
		}
	}
	digest := sha256.Sum256(image)
	summary := Summary{Waits: len(a.waits), ImageSHA256: hex.EncodeToString(digest[:])}
	var b strings.Builder
	fmt.Fprintf(&b, `/* Generated by v2regen dsp1 from a uPD77C25 program image.
 * Image SHA-256 %s.
 * This file is a translation of that image: keep it with the image, out of
 * anything shared. */
#include "snesrecomp/dsp1_program.h"

`, summary.ImageSHA256)
	b.WriteString("static const uint16_t kData[1024] = {")
	for i, word := range p.Data {
		if i%12 == 0 {
			b.WriteString("\n   ")
		}
		fmt.Fprintf(&b, " 0x%04x,", word)
	}
	b.WriteString("\n};\n\n")
	b.WriteString(`/* The registers live in locals while the program runs and return to the state
 * wherever it stops. */
#define SAVE(at) do { \
    s->product = product; s->pc = (at); s->rp = rp; s->k = k; s->l = l; \
    s->acc_a = a; s->acc_b = b; s->tr = tr; s->trb = trb; s->sr = sr; s->dr = dr; \
    s->dp = dp; s->sp = sp; s->flag_a = fa; s->flag_b = fb; s->cycles += cycles; \
} while (0)
#define TRANSFER(at) do { if (!--budget) { SAVE(at); s->stalled = 1; return; } } while (0)
#define PUSH(address) do { s->stack[sp & 3] = (address); sp = (uint8_t)((sp + 1) & 3); } while (0)
#define POP() (sp = (uint8_t)((sp - 1) & 3), (uint16_t)(s->stack[sp] & 0x7ff))

static void RunWork(SrUpd77c25State *s) {
    uint32_t product = s->product;
    uint16_t pc = s->pc, rp = s->rp, k = s->k, l = s->l, a = s->acc_a, b = s->acc_b;
    uint16_t tr = s->tr, trb = s->trb, sr = s->sr, dr = s->dr;
    uint8_t dp = s->dp, sp = s->sp, fa = s->flag_a, fb = s->flag_b;
    uint16_t *const ram = s->ram;
    uint32_t budget = SR_UPD77C25_TRANSFER_BUDGET;
    uint32_t cycles = 0;
dispatch:
    switch (pc) {
`)
	for pc := 0; pc < CodeWords; pc++ {
		if a.reachable[pc] && a.entry[pc] {
			fmt.Fprintf(&b, "    case 0x%03x: goto L%03x;\n", pc, pc)
			summary.Entries++
		}
	}
	b.WriteString("    default: SAVE(pc); s->stalled = 1; return; /* not a place this program resumes */\n    }\n")

	pending := 0 // instructions run since the cycle count was last brought up to date
	flush := func() {
		if pending != 0 {
			fmt.Fprintf(&b, "    cycles += %d;\n", pending)
			pending = 0
		}
	}
	for pc := 0; pc < CodeWords; pc++ {
		if !a.reachable[pc] {
			continue
		}
		summary.Reachable++
		w := p.Code[pc]
		next := (pc + 1) & pcMask
		if a.leader[pc] {
			flush()
			fmt.Fprintf(&b, "L%03x:\n", pc)
		}
		if doublesUntilOverflow(p, pc) {
			emitNormalize(&b, (pc+2)&pcMask)
		}
		switch form(w) {
		case formJump:
			emitJump(&b, a, w, pc, next, &pending, flush)
		case formLoad:
			fmt.Fprintf(&b, "    /* %03x: load */ { const uint16_t bus = 0x%04x;%s }\n", pc, immediate(w), destination(dest(w)))
			pending++
		default:
			summary.AluWords++
			if emitAlu(&b, a, w, pc) {
				summary.FlagsSkipped++
			}
			pending++
			if returns(w) {
				flush()
				fmt.Fprintf(&b, "    pc = POP(); TRANSFER(pc); goto dispatch;\n")
			}
		}
		// Control that runs off this word into one that is not emitted next.
		if falls := fallsThrough(p, pc); falls && (!a.reachable[next] || next != pc+1) {
			flush()
			fmt.Fprintf(&b, "    goto L%03x;\n", next)
		}
	}
	flush()
	b.WriteString("}\n\n")
	if len(a.waits) != 0 {
		var mask [CodeWords / 32]uint32
		for _, pc := range a.waits {
			mask[pc/32] |= 1 << (pc % 32)
		}
		fmt.Fprintf(&b, "static const uint32_t kWaitPC[%d] = {", len(mask))
		for i, bits := range mask {
			if i%8 == 0 {
				b.WriteString("\n   ")
			}
			fmt.Fprintf(&b, " 0x%08x,", bits)
		}
		b.WriteString("\n};\n\n")
	}
	var phases []nativePhase
	if options.NativeCommands {
		phases = nativeCommandPhases(p, a, summary.ImageSHA256)
		for _, phase := range phases {
			phase.emit(&b, p, a)
		}
		summary.NativePhases = len(phases)
	}
	b.WriteString("static void Run(SrUpd77c25State *s) {\n")
	if len(a.waits) != 0 {
		fmt.Fprintf(&b, `    /* A partial host access can leave the program at the same wait. */
    if (s->sr & SR_UPD77C25_SR_RQM) {
        const unsigned pc = s->pc;
        if (pc < %d && ((kWaitPC[pc >> 5] >> (pc & 31)) & 1u)) return;
    }
`, CodeWords)
	}
	if len(phases) != 0 {
		fmt.Fprintf(&b, "    if (!(s->sr & SR_UPD77C25_SR_RQM) && s->pc - 0x%03xu <= %du) {\n", phases[0].start, phases[len(phases)-1].start-phases[0].start)
		b.WriteString("        switch (s->pc) {\n")
		for _, phase := range phases {
			fmt.Fprintf(&b, "        case 0x%03x: NativePhase%03x(s); return;\n", phase.start, phase.start)
		}
		b.WriteString("        }\n    }\n")
	}
	b.WriteString(`    RunWork(s);
}

const SrDsp1Program g_sr_dsp1_program = {
    sizeof(SrDsp1Program), Run,
`)
	fmt.Fprintf(&b, "    \"%s\",\n};\n", summary.ImageSHA256)
	return b.String(), summary
}

// doublesUntilOverflow recognizes ADD A,A with A also moved to L and
// a low-nibble DP increment, followed by a branch back on no overflow.
func doublesUntilOverflow(p *Program, pc int) bool {
	w := p.Code[pc]
	if form(w) != 0 || operand(w) != 1 || aluOp(w) != opAdd || accB(w) ||
		source(w) != 1 || dest(w) != 0xd || dpl(w) != 1 || dph(w) != 0 || rpDec(w) {
		return false
	}
	jump := p.Code[(pc+1)&pcMask]
	return form(jump) == formJump && branch(jump) == brJnova0 && target(jump) == pc
}

func emitNormalize(b *strings.Builder, next int) {
	fmt.Fprintf(b, `#if defined(__GNUC__) || defined(__clang__)
    /* Nonzero A reaches signed overflow after 1 to 16 doublings. */
    if (a != 0) {
        const uint32_t magnitude = (a & 0x8000u) ? (a ^ 0xffffu) : a;
        const unsigned steps = (unsigned)__builtin_clz((magnitude << 1) | 1u) - 15u;
        /* There are steps - 1 taken back edges before the overflow. */
        if (budget >= steps) {
            l = (uint16_t)((uint32_t)a << (steps - 1u));
            a = sr_upd77c25_add(l, l, 0u, &fa);
            product = sr_upd77c25_product(k, l);
            dp = (uint8_t)((dp & 0xf0u) | ((dp + steps) & 15u));
            budget -= steps - 1u;
            cycles += 2u * steps;
            goto L%03x;
        }
    }
#endif
`, next)
}

// fallsThrough reports whether the word at pc can go on to the next word.
func fallsThrough(p *Program, pc int) bool {
	next := (pc + 1) & pcMask
	w := p.Code[pc]
	if form(w) == formJump && branch(w) == brCall {
		return false // the return dispatches there; the call itself jumps away
	}
	for _, s := range successors(p, pc) {
		if s == next {
			return true
		}
	}
	return false
}

func emitJump(b *strings.Builder, a *analysis, w uint32, pc, next int, pending *int, flush func()) {
	code, to := branch(w), target(w)
	// A jump that is not ahead can close a loop: it draws on the budget.
	transfer := ""
	if to <= pc {
		transfer = fmt.Sprintf("TRANSFER(0x%03x); ", to)
	}
	jump := func(condition string) {
		*pending++
		flush()
		if condition == "" {
			fmt.Fprintf(b, "    /* %03x */ %sgoto L%03x;\n", pc, transfer, to)
			return
		}
		fmt.Fprintf(b, "    /* %03x */ if (%s) { %sgoto L%03x; }\n", pc, condition, transfer, to)
	}
	switch {
	case code == brJmp:
		jump("")
	case code == brCall:
		*pending++
		flush()
		fmt.Fprintf(b, "    /* %03x: call */ PUSH(0x%03x); TRANSFER(0x%03x); goto L%03x;\n", pc, next, to, to)
	case waitsForHost(w, pc):
		// The run stops here with the jump not yet executed. Resumed with RQM
		// clear, the jump is not taken.
		flush()
		fmt.Fprintf(b, "    /* %03x: wait for the host */ if (sr & SR_UPD77C25_SR_RQM) { SAVE(0x%03x); return; }\n", pc, pc)
		*pending++
	case code == 0x0b4, code == 0x0b8:
		jump("") // a serial acknowledge that is never raised
	default:
		if condition := jumpCondition(code); condition != "" {
			jump(condition)
			return
		}
		fmt.Fprintf(b, "    /* %03x: a jump that is never taken */\n", pc)
		*pending++
	}
}

// jumpCondition returns the C expression for a conditional jump.
func jumpCondition(code uint32) string {
	switch code {
	case brJrqm:
		return "sr & SR_UPD77C25_SR_RQM"
	case brJnrqm:
		return "!(sr & SR_UPD77C25_SR_RQM)"
	case 0x0b0:
		return "(dp & 0x0f) == 0x00"
	case 0x0b1:
		return "(dp & 0x0f) != 0x00"
	case 0x0b2:
		return "(dp & 0x0f) == 0x0f"
	case 0x0b3:
		return "(dp & 0x0f) != 0x0f"
	}
	if bit, set, ok := flagTest(code); ok {
		flags := "fa"
		if bit > flagAll {
			flags, bit = "fb", bit>>6
		}
		sense := "!"
		if set {
			sense = ""
		}
		return fmt.Sprintf("%s(%s & 0x%02x)", sense, flags, bit)
	}
	return ""
}

var sources = [...]string{
	"trb", "a", "b", "tr", "dp", "rp", "kData[rp]",
	"(uint16_t)((fa & SR_UPD77C25_FLAG_S1) ? 0x7fff : 0x8000)",
	"dr", "dr", "sr", "0", "0", "k", "l", "ram[dp]",
}

// destination returns the statements that move bus to a destination.
func destination(d uint32) string {
	switch d {
	case 0x1:
		return " a = bus;"
	case 0x2:
		return " b = bus;"
	case 0x3:
		return " tr = bus;"
	case 0x4:
		return " dp = (uint8_t)bus;"
	case 0x5:
		return " rp = (uint16_t)(bus & 0x3ff);"
	case 0x6:
		return " dr = bus; sr = (uint16_t)((sr | SR_UPD77C25_SR_RQM) & ~SR_UPD77C25_SR_DRS);"
	case 0x7:
		return " sr = (uint16_t)((bus & SR_UPD77C25_SR_WRITABLE) | (sr & (SR_UPD77C25_SR_RQM | SR_UPD77C25_SR_DRS)));"
	case 0xa:
		return " k = bus; product = sr_upd77c25_product(k, l);"
	case 0xb:
		return " k = bus; l = kData[rp]; product = sr_upd77c25_product(k, l);"
	case 0xc:
		return " l = bus; k = ram[dp | 0x40]; product = sr_upd77c25_product(k, l);"
	case 0xd:
		return " l = bus; product = sr_upd77c25_product(k, l);"
	case 0xe:
		return " trb = bus;"
	case 0xf:
		return " ram[dp] = bus;"
	}
	return "" // none, or a serial output nothing is wired to
}

// emitAlu writes one ALU word and reports whether its flag byte was left out.
func emitAlu(b *strings.Builder, a *analysis, w uint32, pc int) bool {
	fmt.Fprintf(b, "    /* %03x */ {", pc)
	fmt.Fprintf(b, " const uint16_t bus = %s;", sources[source(w)])
	if source(w) == srcDr {
		b.WriteString(" sr = (uint16_t)((sr | SR_UPD77C25_SR_RQM) & ~SR_UPD77C25_SR_DRS);")
	}
	op := aluOp(w)
	acc, flags, otherFlags, shift := "a", "fa", "fb", uint(0)
	if accB(w) {
		acc, flags, otherFlags, shift = "b", "fb", "fa", 6
	}
	skipped := false
	if op != opNop {
		p := [...]string{"ram[dp]", "bus", "(uint16_t)(product >> 16)", "(uint16_t)product"}[operand(w)]
		carry := fmt.Sprintf("((%s & SR_UPD77C25_FLAG_C) != 0)", otherFlags)
		wanted := a.live[pc]>>shift&flagAll != 0
		skipped = !wanted
		logical := func(value, carryOut string) {
			if wanted {
				fmt.Fprintf(b, " { const uint16_t r = (uint16_t)(%s); %s = sr_upd77c25_logical_flags(r, %s); %s = r; }", value, flags, carryOut, acc)
			} else {
				fmt.Fprintf(b, " %s = (uint16_t)(%s);", acc, value)
			}
		}
		sum := func(helper, sign, rhs, carryIn string) {
			if wanted {
				fmt.Fprintf(b, " %s = %s(%s, %s, %s, &%s);", acc, helper, acc, rhs, carryIn, flags)
			} else {
				fmt.Fprintf(b, " %s = (uint16_t)(%s %s %s %s %s);", acc, acc, sign, rhs, sign, carryIn)
			}
		}
		switch op {
		case opOr:
			logical(acc+" | "+p, "0")
		case opAnd:
			logical(acc+" & "+p, "0")
		case opXor:
			logical(acc+" ^ "+p, "0")
		case opSub:
			sum("sr_upd77c25_subtract", "-", p, "0u")
		case opAdd:
			sum("sr_upd77c25_add", "+", p, "0u")
		case opSbb:
			sum("sr_upd77c25_subtract", "-", p, carry)
		case opAdc:
			sum("sr_upd77c25_add", "+", p, carry)
		case opDec:
			sum("sr_upd77c25_subtract", "-", "1", "0u")
		case opInc:
			sum("sr_upd77c25_add", "+", "1", "0u")
		case opNot:
			logical(acc+" ^ 0xffff", "0")
		case opSar1:
			if wanted {
				fmt.Fprintf(b, " { const uint16_t r = (uint16_t)((%s >> 1) | (%s & 0x8000)); %s = sr_upd77c25_logical_flags(r, %s & 1); %s = r; }", acc, acc, flags, acc, acc)
			} else {
				fmt.Fprintf(b, " %s = (uint16_t)((%s >> 1) | (%s & 0x8000));", acc, acc, acc)
			}
		case opRcl1:
			if wanted {
				fmt.Fprintf(b, " { const uint16_t r = (uint16_t)((%s << 1) | %s); %s = sr_upd77c25_logical_flags(r, %s & 0x8000); %s = r; }", acc, carry, flags, acc, acc)
			} else {
				fmt.Fprintf(b, " %s = (uint16_t)((%s << 1) | %s);", acc, acc, carry)
			}
		case opSll2:
			logical("("+acc+" << 2) | 0x0003", "0")
		case opSll4:
			logical("("+acc+" << 4) | 0x000f", "0")
		case opXchg:
			logical("("+acc+" << 8) | ("+acc+" >> 8)", "0")
		}
	}
	b.WriteString(destination(dest(w)))
	// DP and RP move after the destination is written, so a word that loads
	// either one also steps what it loaded.
	high := dph(w) << 4
	switch dpl(w) {
	case 1:
		fmt.Fprintf(b, " dp = (uint8_t)(((dp ^ 0x%02x) & 0xf0) | ((dp + 1) & 0x0f));", high)
	case 2:
		fmt.Fprintf(b, " dp = (uint8_t)(((dp ^ 0x%02x) & 0xf0) | ((dp - 1) & 0x0f));", high)
	case 3:
		fmt.Fprintf(b, " dp = (uint8_t)((dp ^ 0x%02x) & 0xf0);", high)
	default:
		if high != 0 {
			fmt.Fprintf(b, " dp = (uint8_t)(dp ^ 0x%02x);", high)
		}
	}
	if rpDec(w) {
		b.WriteString(" rp = (uint16_t)((rp - 1) & 0x3ff);")
	}
	b.WriteString(" }\n")
	return skipped
}
