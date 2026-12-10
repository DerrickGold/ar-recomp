package upd77c25

import (
	"context"
	"fmt"
	"math/rand"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// Word builders for test programs.
func aluWord(p, op uint32, b bool, dplField, dphField uint32, rpDecrement bool, src, dst uint32, ret bool) uint32 {
	w := p<<20 | op<<16 | dplField<<13 | dphField<<9 | src<<4 | dst
	if b {
		w |= 1 << 15
	}
	if rpDecrement {
		w |= 1 << 8
	}
	if ret {
		w |= 1 << 22
	}
	return w
}
func jumpWord(code uint32, to int) uint32 { return 2<<22 | code<<13 | uint32(to)<<2 }
func loadWord(value, dst uint32) uint32   { return 3<<22 | value<<6 | dst }

// randomProgram builds a program that takes a word from the host, runs a
// stretch of random instructions on it and hands two results back, forever.
// The stretch has forward conditional jumps on every flag, loads, and calls
// into subroutines of more random instructions.
func randomProgram(seed int64) *Program {
	r := rand.New(rand.NewSource(seed))
	p := &Program{}
	for i := range p.Data {
		p.Data[i] = uint16(r.Intn(0x10000))
	}
	random := func(ret bool) uint32 {
		if r.Intn(8) == 0 && !ret {
			return loadWord(uint32(r.Intn(0x10000)), uint32(r.Intn(16)))
		}
		return aluWord(uint32(r.Intn(4)), uint32(r.Intn(16)), r.Intn(2) == 0, uint32(r.Intn(4)), uint32(r.Intn(16)),
			r.Intn(4) == 0, uint32(r.Intn(16)), uint32(r.Intn(16)), ret)
	}
	// Subroutines at $400: a run of words, the last one returning.
	var subroutines []int
	at := 0x400
	for n := 0; n < 6; n++ {
		subroutines = append(subroutines, at)
		for length := 2 + r.Intn(8); length > 1; length-- {
			p.Code[at] = random(false)
			at++
		}
		p.Code[at] = random(true)
		at++
	}
	conditions := []uint32{0x080, 0x082, 0x084, 0x086, 0x088, 0x08a, 0x08c, 0x08e, 0x090, 0x092, 0x094, 0x096,
		0x098, 0x09a, 0x09c, 0x09e, 0x0a0, 0x0a2, 0x0a4, 0x0a6, 0x0a8, 0x0aa, 0x0ac, 0x0ae,
		0x0b0, 0x0b1, 0x0b2, 0x0b3, 0x0b4, 0x0b6, 0x0b8, 0x0ba, 0x0bc, 0x0be, 0x100, 0x000 /* undefined */}
	pc := 0
	emit := func(w uint32) { p.Code[pc] = w; pc++ }
	emit(aluWord(0, opNop, false, 0, 0, false, srcDr, 0x1, false)) // A <- DR, asking the host
	emit(jumpWord(brJrqm, pc))                                     // wait for its word
	emit(aluWord(0, opNop, false, 0, 0, false, 0x9, 0x2, false))   // B <- DR
	for pc < 0x300 {
		switch r.Intn(10) {
		case 0:
			emit(jumpWord(conditions[r.Intn(len(conditions))], pc+2+r.Intn(3)))
		case 1:
			emit(jumpWord(brCall, subroutines[r.Intn(len(subroutines))]))
		default:
			emit(random(false))
		}
	}
	for pc < 0x308 { // landing strip for the last forward jumps
		emit(aluWord(0, opNop, false, 0, 0, false, 0, 0, false))
	}
	emit(aluWord(0, opNop, false, 0, 0, false, 0x1, 0x6, false)) // DR <- A
	emit(jumpWord(brJrqm, pc))
	emit(aluWord(0, opNop, false, 0, 0, false, 0x2, 0x6, false)) // DR <- B
	emit(jumpWord(brJrqm, pc))
	emit(jumpWord(brJmp, 0))
	return p
}

// normalizeProgram uses the same two-word loop across successive inputs.
func normalizeProgram() *Program {
	p := &Program{}
	p.Code[0] = loadWord(0xa55a, 0xa) // K
	p.Code[1] = loadWord(0x008d, 0x4) // DP, with a nonzero high nibble
	p.Code[2] = loadWord(0, 0x6)      // DR, asking the host
	p.Code[3] = jumpWord(brJrqm, 3)
	p.Code[4] = aluWord(0, opNop, false, 0, 0, false, srcDr, 0x1, false)
	p.Code[5] = aluWord(1, opAdd, false, 1, 0, false, 1, 0xd, false)
	p.Code[6] = jumpWord(brJnova0, 5)
	p.Code[7] = jumpWord(brJmp, 3)
	return p
}

func (p *Program) image() []byte {
	image := make([]byte, 0, ImageBytes)
	for _, w := range p.Code {
		image = append(image, byte(w), byte(w>>8), byte(w>>16))
	}
	for _, w := range p.Data {
		image = append(image, byte(w), byte(w>>8))
	}
	return image
}

func TestDecode(t *testing.T) {
	p := randomProgram(1)
	image := p.image()
	if _, err := Decode(image[:ImageBytes-1], false); err == nil {
		t.Fatal("a short image decoded")
	}
	little, err := Decode(image, false)
	if err != nil || *little != *p {
		t.Fatal("little-endian words did not round-trip")
	}
	swapped := make([]byte, 0, ImageBytes)
	for _, w := range p.Code {
		swapped = append(swapped, byte(w>>16), byte(w>>8), byte(w))
	}
	for _, w := range p.Data {
		swapped = append(swapped, byte(w>>8), byte(w))
	}
	if big, err := Decode(swapped, true); err != nil || *big != *p {
		t.Fatal("big-endian words did not round-trip")
	}
}

// Flags nothing reads are not formed; a wait, a return and each reader keep
// theirs.
func TestFlagLiveness(t *testing.T) {
	p := &Program{}
	add := func(b bool, ret bool) uint32 { return aluWord(1, opAdd, b, 0, 0, false, 0x3, 0, ret) }
	p.Code[0] = aluWord(0, opNop, false, 0, 0, false, srcDr, 0x1, false)
	p.Code[1] = jumpWord(brJrqm, 1)
	p.Code[2] = add(false, false)                                  // overwritten by the next add: only S1/OV1 pass through
	p.Code[3] = aluWord(1, opXor, false, 0, 0, false, 0, 0, false) // forms every flag of A afresh: word 2 forms none
	p.Code[4] = add(true, false)                                   // B's carry is read by the ADC below
	p.Code[5] = aluWord(1, opAdc, false, 0, 0, false, 0, 0, false) // keeps the XOR's S1 and OV1 unless it overflows
	p.Code[6] = jumpWord(0x08a, 8)                                 // JZA reads A's zero flag
	p.Code[7] = add(true, false)                                   // B's flags are next read at the wait
	p.Code[8] = jumpWord(brJmp, 0)
	a := analyze(p)
	for pc, want := range map[int]bool{2: false, 3: true, 4: true, 5: true, 7: true} {
		shift := uint(0)
		if accB(p.Code[pc]) {
			shift = 6
		}
		if got := a.live[pc]>>shift&flagAll != 0; got != want {
			t.Errorf("word %d: flags formed = %v, want %v (live %03x)", pc, got, want, a.live[pc])
		}
	}
	if len(a.waits) != 1 || a.waits[0] != 1 || !a.entry[1] || !a.entry[0] {
		t.Errorf("waits %v", a.waits)
	}
	source, summary := Translate(p, p.image())
	if summary.FlagsSkipped != 1 || !strings.Contains(source, "case 0x001: goto L001;") {
		t.Errorf("summary %+v", summary)
	}
}

// The translation and the interpreter agree on the whole chip, access by
// access, for random programs under random host traffic.
func TestTranslationMatchesInterpreter(t *testing.T) {
	if testing.Short() {
		t.Skip("builds the runtime")
	}
	cmake, err := exec.LookPath("cmake")
	if err != nil {
		t.Skip("native conformance needs CMake")
	}
	const programs = 7
	dir := t.TempDir()
	runtimeRoot, err := filepath.Abs("../../runtime")
	if err != nil {
		t.Fatal(err)
	}
	var fixture, sources strings.Builder
	fixture.WriteString(`#include <stdio.h>
#include <stdint.h>
#include "snes/dsp1.h"
#include "snesrecomp/dsp1_program.h"
#include "snesrecomp/game/cpu.h"
const DispatchEntry g_dispatch_table[] = {{0}};
const unsigned g_dispatch_table_count = 0;
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}
`)
	skipped := 0
	for n := 0; n < programs; n++ {
		p := randomProgram(int64(100 + n))
		if n == programs-1 {
			p = normalizeProgram()
		}
		source, summary := Translate(p, p.image())
		if n == programs-1 && !strings.Contains(source, "__builtin_clz") {
			t.Fatal("normalization fixture did not emit the folded loop")
		}
		skipped += summary.FlagsSkipped
		name := fmt.Sprintf("program_%d", n)
		file := name + ".c"
		if err := os.WriteFile(filepath.Join(dir, file), []byte(strings.ReplaceAll(source, "g_sr_dsp1_program", name)), 0600); err != nil {
			t.Fatal(err)
		}
		sources.WriteString(" " + file)
		fmt.Fprintf(&fixture, "extern const SrDsp1Program %s;\nstatic const uint8_t image_%d[%d] = {", name, n, ImageBytes)
		for i, b := range p.image() {
			if i%32 == 0 {
				fixture.WriteString("\n")
			}
			fmt.Fprintf(&fixture, "%d,", b)
		}
		fixture.WriteString("};\n")
	}
	if skipped == 0 {
		t.Fatal("no program left a flag byte out: the fixture would not test liveness")
	}
	fmt.Fprintf(&fixture, `
static uint32_t state = 0x2545f491u;
static uint32_t next(void) { state ^= state << 13; state ^= state >> 17; state ^= state << 5; return state; }
int main(void) {
    const SrDsp1Program *const programs[] = {`)
	for n := 0; n < programs; n++ {
		fmt.Fprintf(&fixture, "&program_%d,", n)
	}
	fixture.WriteString("};\n    const uint8_t *const images[] = {")
	for n := 0; n < programs; n++ {
		fmt.Fprintf(&fixture, "image_%d,", n)
	}
	fmt.Fprintf(&fixture, `};
    unsigned long long total = 0;
    for (unsigned n = 0; n < %d; ++n) {
        Dsp1 *dsp = dsp1_create_translated(programs[n], images[n], %d, SR_DSP1_FIRMWARE_LITTLE_ENDIAN);
        if (!dsp) { fprintf(stderr, "program %%u was refused\n", n); return 1; }
        if (n == %d - 1) {
            /* Each overflow toggles OV1. The second pass tests the other incoming
               value of the flag for each nonzero 16-bit input. */
            for (unsigned pass = 0; pass < 2; ++pass)
                for (unsigned input = 1; input <= UINT16_MAX; ++input) {
                    dsp1_write(dsp, 0, (uint8_t)input);
                    dsp1_write(dsp, 0, (uint8_t)(input >> 8));
                    if (dsp1_diverged(dsp) || dsp1_stalled(dsp)) {
                        fprintf(stderr, "normalization diverged for %%04X\n", input);
                        return 1;
                    }
                }
            total += dsp1_checked_accesses(dsp);
            dsp1_free(dsp);
            continue;
        }
        for (unsigned i = 0; i < 400000; ++i) {
            const uint32_t r = next();
            if ((r & 0xff) < 150) dsp1_write(dsp, 0, (uint8_t)(r >> 8));
            else if ((r & 0xff) < 240) (void)dsp1_read(dsp, 0);
            else if ((r & 0xff) < 254) (void)dsp1_read(dsp, 1);
            else dsp1_reset(dsp);
            if (dsp1_diverged(dsp)) { fprintf(stderr, "program %%u diverged at access %%u\n", n, i); return 1; }
        }
        if (dsp1_stalled(dsp)) { fprintf(stderr, "program %%u stalled\n", n); return 1; }
        if (dsp1_cycle_count(dsp) < 1000000u) { fprintf(stderr, "program %%u barely ran\n", n); return 1; }
        total += dsp1_checked_accesses(dsp);
        dsp1_free(dsp);
    }
    printf("%%llu accesses: the translation and the interpreter agree\n", total);
    return 0;
}
`, programs, ImageBytes, programs)
	files := map[string]string{
		"fixture.c": fixture.String(),
		"CMakeLists.txt": `cmake_minimum_required(VERSION 3.20)
project(Upd77c25Translation LANGUAGES C CXX)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(SNESRECOMP_ENABLE_IPO OFF CACHE BOOL "" FORCE)
add_subdirectory("${SNESRECOMP_RUNTIME_ROOT}" runtime)
add_executable(translation fixture.c` + sources.String() + `)
target_include_directories(translation PRIVATE "${SNESRECOMP_RUNTIME_ROOT}/src")
target_link_libraries(translation PRIVATE snesrecomp_runtime)
set_property(TARGET translation PROPERTY LINKER_LANGUAGE CXX)
`,
	}
	for name, contents := range files {
		if err := os.WriteFile(filepath.Join(dir, name), []byte(contents), 0600); err != nil {
			t.Fatal(err)
		}
	}
	deadline, cancel := context.WithTimeout(context.Background(), 5*time.Minute)
	defer cancel()
	for _, args := range [][]string{
		{"-S", dir, "-B", filepath.Join(dir, "build"), "-DCMAKE_BUILD_TYPE=Release", "-DSNESRECOMP_RUNTIME_ROOT=" + filepath.ToSlash(runtimeRoot)},
		{"--build", filepath.Join(dir, "build"), "--config", "Release", "--target", "translation", "--parallel", "4"},
	} {
		if out, err := exec.CommandContext(deadline, cmake, args...).CombinedOutput(); err != nil {
			t.Fatalf("native fixture build: %v\n%s", err, out)
		}
	}
	binary := ""
	for _, candidate := range []string{"translation", "translation.exe", "Release/translation.exe"} {
		if path := filepath.Join(dir, "build", filepath.FromSlash(candidate)); fileExists(path) {
			binary = path
			break
		}
	}
	if binary == "" {
		t.Fatal("native fixture executable not found")
	}
	out, err := exec.CommandContext(deadline, binary).CombinedOutput()
	if err != nil {
		t.Fatalf("native fixture execution: %v\n%s", err, out)
	}
	t.Log(strings.TrimSpace(string(out)))
}

func fileExists(path string) bool {
	_, err := os.Stat(path)
	return err == nil
}

func TestProveNativePhase(t *testing.T) {
	p := &Program{}
	p.Code[0] = loadWord(0, 0x6)
	p.Code[1] = jumpWord(brJrqm, 1)
	p.Code[2] = jumpWord(brCall, 0x10)
	p.Code[3] = jumpWord(brJnova0, 5)
	p.Code[4] = loadWord(1, 0x2)
	p.Code[5] = loadWord(2, 0x6)
	p.Code[6] = jumpWord(brJrqm, 6)
	p.Code[7] = jumpWord(brJmp, 0)
	p.Code[0x10] = aluWord(0, opNop, false, 0, 0, false, srcDr, 1, true)

	phase, ok := proveNativePhase(p, analyze(p), 1, 6)
	if !ok || len(phase.nodes) != 7 {
		t.Fatalf("bounded wait phase with a local return: proved=%t, nodes=%d", ok, len(phase.nodes))
	}
	if _, ok := proveNativePhase(p, analyze(p), 1, 1); ok {
		t.Fatal("accepted a phase ending at the wrong wait")
	}
	if _, summary := TranslateWithOptions(p, p.image(), TranslateOptions{NativeCommands: true}); summary.NativePhases != 0 {
		t.Fatal("an unknown firmware revision should use the generic translation")
	}

	t.Run("possible loop", func(t *testing.T) {
		loop := *p
		loop.Code[3] = jumpWord(brJnova0, 3)
		if _, ok := proveNativePhase(&loop, analyze(&loop), 1, 6); ok {
			t.Fatal("accepted a phase with a possible cycle")
		}
	})
	t.Run("return through caller stack", func(t *testing.T) {
		escape := *p
		escape.Code[2] = jumpWord(brJmp, 0x10)
		if _, ok := proveNativePhase(&escape, analyze(&escape), 1, 6); ok {
			t.Fatal("accepted a return whose destination is unknown")
		}
	})
}
