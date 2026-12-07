package emitter

import (
	"fmt"
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/codegen"
	"github.com/DerrickGold/snesrecomp-go/internal/config"
	"github.com/DerrickGold/snesrecomp-go/internal/cpu65816"
	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
	"github.com/DerrickGold/snesrecomp-go/internal/rom"
)

func emitTestFunction(t *testing.T, data []byte, options FunctionOptions) string {
	t.Helper()
	image := make(rom.Image, 0x8000)
	copy(image, data)
	result, err := EmitFunction(image, 0, 0x8000, 1, 1, options)
	if err != nil {
		t.Fatalf("EmitFunction: %v", err)
	}
	return result.Source
}

func TestConditionalHLEKeepsNativeFallback(t *testing.T) {
	source := emitTestFunction(t, []byte{0xA9, 0x05, 0x60}, FunctionOptions{
		Name: "Conditional",
		HLEFunctionIf: config.HLEFunctionIf{
			Function: "HostConditional", Predicate: "HostConditionalEnabled",
		},
	})
	for _, fragment := range []string{
		"if (HostConditionalEnabled(cpu))",
		"RecompReturn _r = HostConditional(cpu);",
		"RecompStackPop();\n    return cpu_finish_hle_return(cpu, _r, _entry_s, _hrv);",
		"L_8000_M1X1:",
		"uint8 _v1 = 0x5;",
	} {
		if !strings.Contains(source, fragment) {
			t.Errorf("conditional HLE source is missing %q:\n%s", fragment, source)
		}
	}
}

func TestGeneratedEntryKeepsOwnershipSeparateFromLiveHint(t *testing.T) {
	for _, source := range []string{
		emitTestFunction(t, []byte{0x60}, FunctionOptions{Name: "Continuation"}),
		EmitColdRegionEntry(0, RegionEntry{PC: 0x8000, M: 1, X: 1}, "Region", 0x8100),
	} {
		if !strings.Contains(source, "cpu_take_tailcall_entry_context(cpu, &_entry_s, &_hrv)") ||
			strings.Contains(source, "cpu_take_tailcall_return_context(&_entry_s, &_hrv)") ||
			strings.Contains(source, "cpu->host_return_valid = _hrv;") {
			t.Fatal("generated entry still overwrites independent live hint:\n" + source)
		}
	}
}

func TestLinearFunction(t *testing.T) {
	source := emitTestFunction(t, []byte{0xA9, 0x05, 0x85, 0x00, 0x60}, FunctionOptions{Name: "Linear"})
	for _, fragment := range []string{
		"RecompReturn Linear_M1X1(CpuState *cpu)",
		"L_8000_M1X1:",
		"uint8 _v1 = 0x5;",
		"cpu_write8",
		"{ return sr_return_native(cpu, _entry_s, _hrv, 0x008004u,",
		"SNESRECOMP_SEMANTIC_DISPATCH_TRACE ? SR_RETURN_TRACE_EDGE : 0u",
		"/* helper owns activation pop */",
	} {
		if !strings.Contains(source, fragment) {
			t.Errorf("source is missing %q:\n%s", fragment, source)
		}
	}
}

func TestNativeReturnHelperOwnsPop(t *testing.T) {
	for _, tt := range []struct {
		name   string
		opcode byte
		flags  string
	}{
		{"short", 0x60, "NULL, 0u |"},
		{"long", 0x6b, "NULL, SR_RETURN_LONG |"},
	} {
		t.Run(tt.name, func(t *testing.T) {
			source := emitTestFunction(t, []byte{tt.opcode}, FunctionOptions{Name: "Returner", ExitMX: &decoder.MX{M: 1, X: 0}})
			if !strings.Contains(source, `sr_return_native(cpu, _entry_s, _hrv, 0x008000u, "Returner_M1X1", 2, `+tt.flags) {
				t.Fatal(source)
			}
			// The helper must read the active generated stack, then pop it once.
			if strings.Contains(source, "RecompStackPop();\n    { return sr_return_native") {
				t.Fatal("ordinary RTS/RTL activation was popped outside its helper")
			}
		})
	}
	source := emitTestFunction(t, []byte{0x40}, FunctionOptions{Name: "Interrupt"})
	if strings.Contains(source, "sr_return_native") || !strings.Contains(source, "RTI: popped interrupt frame") {
		t.Fatal("RTI must retain its separate interrupt-frame contract")
	}
}

func TestOnlyClosedWaitLoopParks(t *testing.T) {
	for _, tt := range []struct {
		name string
		code []byte
		want bool
	}{
		{"short loop", []byte{0xcb, 0x80, 0xfd}, true},
		{"long loop", []byte{0xcb, 0x82, 0xfc, 0xff}, true},
		{"ordinary continuation", []byte{0xcb, 0x60}, false},
		{"different target", []byte{0xcb, 0x80, 0x00, 0x60}, false},
	} {
		t.Run(tt.name, func(t *testing.T) {
			legacy := emitTestFunction(t, tt.code, FunctionOptions{Name: "Wait"})
			if strings.Contains(legacy, "return RECOMP_RETURN_PARKED_WAIT;") {
				t.Fatal("default generation changed the runner return contract")
			}
			source := emitTestFunction(t, tt.code, FunctionOptions{Name: "Wait", ParkClosedWaits: true})
			if strings.Contains(source, "return RECOMP_RETURN_PARKED_WAIT;") != tt.want {
				t.Fatal(source)
			}
			if tt.want && !strings.Contains(source, "g_cpu_wait_resume_pc24 = ((uint32)cpu->PB << 16) | 0x8001u;") {
				t.Fatal(source)
			}
		})
	}
}

func TestOrdinaryWaitCannotFallIntoAnotherReachableBlock(t *testing.T) {
	// BEQ skips the WAI, so the following SEP block is decoded independently.
	// The WAI path must return; merely marking it terminated emits C fallthrough.
	for _, park := range []bool{false, true} {
		source := emitTestFunction(t, []byte{0xf0, 1, 0xcb, 0xe2, 0x20, 0x60},
			FunctionOptions{Name: "WaitJoin", ParkClosedWaits: park})
		wait := strings.Index(source, "/* WAI:")
		join := strings.Index(source, "L_8003_M1X1:")
		if wait < 0 || join <= wait || !strings.Contains(source[wait:join], "return RECOMP_RETURN_NORMAL;") {
			t.Fatal(source)
		}
	}
}

func TestSpeculativeBRKCannotPoisonWholeFunction(t *testing.T) {
	image := make(rom.Image, 0x8000)
	for i := range image {
		image[i] = 0x60
	}
	// M1 decodes an immediate byte followed by BRK; M0 spans that zero.
	// After a conditional edge this is local evidence, not entry-width proof.
	copy(image, []byte{0xd0, 1, 0x60, 0xa9, 1, 0, 0x60})
	end := uint16(0x8007)
	g, err := decoder.DecodeFunction(image, 0, 0x8000, 1, 0, decoder.Options{End: &end})
	if err != nil {
		t.Fatal(err)
	}
	if got := findGarbageEvidence(image, 0, 0x8000, 1, 0, g, &end); len(got) != 0 {
		t.Fatalf("conditional BRK poisoned entry: %+v", got)
	}
	copy(image, []byte{0xa9, 1, 0, 0x60})
	end = 0x8004
	g, err = decoder.DecodeFunction(image, 0, 0x8000, 1, 0, decoder.Options{End: &end})
	if err != nil {
		t.Fatal(err)
	}
	if got := findGarbageEvidence(image, 0, 0x8000, 1, 0, g, &end); len(got) == 0 {
		t.Fatal("lost straight-line split-immediate evidence")
	}
}

func TestConditionalBranchLabelsBothEdges(t *testing.T) {
	source := emitTestFunction(t, []byte{
		0xF0, 0x04,
		0xA9, 0x01,
		0x80, 0x02,
		0xA9, 0x02,
		0x60,
	}, FunctionOptions{Name: "Diamond"})
	if !strings.Contains(source, "if (cpu->_flag_Z == 1) { goto L_8006_M1X1; }") {
		t.Errorf("missing taken branch:\n%s", source)
	}
	if !strings.Contains(source, "goto L_8002_M1X1; /* fall-through */") {
		t.Errorf("missing fall branch:\n%s", source)
	}
}

func TestCallDemandIsCollectedPerJob(t *testing.T) {
	context := codegen.NewContext()
	source := emitTestFunction(t, []byte{0x20, 0x06, 0x80, 0x60, 0xEA, 0xEA, 0x60}, FunctionOptions{Name: "Caller", Codegen: context})
	if !strings.Contains(source, "bank_00_8006_M1X1") {
		t.Fatalf("missing emitted callee dispatch:\n%s", source)
	}
	if len(context.Demands) != 4 {
		t.Fatalf("call demands = %d, want four runtime M/X variants", len(context.Demands))
	}
}

func TestSplitImmediateGarbageTrapRequiresSurvivingSibling(t *testing.T) {
	image := make(rom.Image, 0x8000)
	copy(image, []byte{0xA9, 0x07, 0x00, 0xEA, 0x60}) // M0: LDA #$0007; M1: LDA #$07; BRK
	end := uint16(0x8005)

	withoutSurvivors, err := EmitFunction(image, 0, 0x8000, 1, 1, FunctionOptions{Name: "Split", End: &end})
	if err != nil {
		t.Fatalf("EmitFunction without survivors: %v", err)
	}
	if strings.Contains(withoutSurvivors.Source, "sr_garbage_variant_trap") {
		t.Fatalf("trap emitted before survivor map was established:\n%s", withoutSurvivors.Source)
	}
	if len(withoutSurvivors.GarbageEvidence) == 0 {
		t.Fatal("split-immediate evidence was not collected")
	}

	context := codegen.NewContext()
	context.ValidVariants[0x008000] = map[[2]uint8]struct{}{{0, 1}: {}, {1, 1}: {}}
	withSurvivor, err := EmitFunction(image, 0, 0x8000, 1, 1, FunctionOptions{Name: "Split", End: &end, Codegen: context})
	if err != nil {
		t.Fatalf("EmitFunction with survivor: %v", err)
	}
	if !strings.Contains(withSurvivor.Source, "sr_garbage_variant_trap(cpu, \"Split_M1X1\"") {
		t.Fatalf("missing split-immediate trap:\n%s", withSurvivor.Source)
	}
}

func TestEquivalentVariantCoverageIsCollected(t *testing.T) {
	image := make(rom.Image, 0x8000)
	copy(image, []byte{0xA2, 0x05, 0x60}) // X width changes; M does not.
	result, err := EmitFunction(image, 0, 0x8000, 0, 1, FunctionOptions{Name: "Equivalent"})
	if err != nil {
		t.Fatalf("EmitFunction: %v", err)
	}
	want := VariantEquivalence{Address: 0x008000, From: [2]uint8{0, 1}, To: [2]uint8{1, 1}}
	for _, got := range result.Equivalences {
		if got == want {
			return
		}
	}
	t.Fatalf("missing M-only equivalence %#v in %#v", want, result.Equivalences)
}

func TestUnresolvedIndirectJumpUsesItsOwnDiagnostic(t *testing.T) {
	// JMP ($1234) has no statically declared target set in this fixture.
	source := emitTestFunction(t, []byte{0x6c, 0x34, 0x12},
		FunctionOptions{Name: "Indirect", UnresolvedAllowed: true})
	for _, fragment := range []string{
		"uint16 _trap_address = cpu_read16_bank_wrap(cpu, 0x00, (uint16)0x1234u);",
		"uint32 _trap_target = ((uint32)cpu->PB << 16) | (uint32)_trap_address;",
		"cpu_trace_trapped_dispatch(cpu, _trap_target, 0x008000u);",
		"cpu_trace_unresolved_indirect_jump(cpu, 0x008000)",
	} {
		if !strings.Contains(source, fragment) {
			t.Fatalf("unresolved JMP (abs) is missing %q:\n%s", fragment, source)
		}
	}
	if strings.Contains(source, "0xFFFF") ||
		strings.Contains(source, "cpu_trace_dispatch_oob") {
		t.Fatalf("unresolved indirect jump still masquerades as dispatch OOB:\n%s",
			source)
	}
}

func TestUnresolvedIndexedIndirectJumpCensusUsesLiveX(t *testing.T) {
	source := emitTestFunction(t, []byte{0x7c, 0x34, 0x12},
		FunctionOptions{Name: "IndirectX", UnresolvedAllowed: true})
	for _, fragment := range []string{
		"uint16 _trap_pointer = (uint16)(0x1234u + cpu->X);",
		"uint16 _trap_address = cpu_read16_bank_wrap(cpu, cpu->PB, _trap_pointer);",
		"uint32 _trap_target = ((uint32)cpu->PB << 16) | (uint32)_trap_address;",
		"cpu_trace_trapped_dispatch(cpu, _trap_target, 0x008000u);",
	} {
		if !strings.Contains(source, fragment) {
			t.Fatalf("unresolved JMP (abs,X) is missing %q:\n%s", fragment, source)
		}
	}
}

func TestUnresolvedLongIndirectJumpCensusReadsBankZeroPointer(t *testing.T) {
	source := emitTestFunction(t, []byte{0xdc, 0x34, 0x12},
		FunctionOptions{Name: "IndirectLong", UnresolvedAllowed: true})
	for _, fragment := range []string{
		"uint16 _trap_pointer = (uint16)0x1234u;",
		"uint16 _trap_address = cpu_read16_bank_wrap(cpu, 0x00, _trap_pointer);",
		"uint8 _trap_bank = cpu_read8(cpu, 0x00, (uint16)(_trap_pointer + 2u));",
		"uint32 _trap_target = ((uint32)_trap_bank << 16) | (uint32)_trap_address;",
		"cpu_trace_trapped_dispatch(cpu, _trap_target, 0x008000u);",
	} {
		if !strings.Contains(source, fragment) {
			t.Fatalf("unresolved JML [abs] is missing %q:\n%s", fragment, source)
		}
	}
}

func TestConfiguredAbsoluteIndirectDispatchUsesArchitecturalPointerBanks(t *testing.T) {
	context := codegen.NewContext()
	jump := &cpu65816.Instruction{
		Address: 0x058000, Opcode: 0x6c, Mnemonic: "JMP", Mode: cpu65816.INDIR,
		Operand: 0x0098, DispatchEntries: []uint32{0x05c123},
		DispatchTableBase: []uint16{0x0098}, DispatchIndexReg: "X",
	}
	jumpSource := strings.Join(emitIndexedIndirectDispatch(context, jump, nil), "\n")
	if !strings.Contains(jumpSource, "uint16 _target = cpu_read16(cpu, 0x00, (uint16)0x0098);") {
		t.Fatalf("configured JMP (abs) did not read its pointer from bank zero:\n%s", jumpSource)
	}

	longJump := &cpu65816.Instruction{
		Address: 0x038000, Opcode: 0xdc, Mnemonic: "JMP", Mode: cpu65816.INDIR,
		Operand: 0x1234, DispatchKind: "long", DispatchEntries: []uint32{0x12a000},
		DispatchTableBase: []uint16{0x1234}, DispatchIndexReg: "X",
	}
	longSource := strings.Join(emitIndexedIndirectDispatch(context, longJump, nil), "\n")
	for _, fragment := range []string{
		"uint16 _target_address = cpu_read16(cpu, 0x00, _pointer);",
		"uint8 _target_bank = cpu_read8(cpu, 0x00, (uint16)(_pointer + 2u));",
		"uint32 _target = ((uint32)_target_bank << 16) | (uint32)_target_address;",
		"case 0x12a000:",
	} {
		if !strings.Contains(longSource, fragment) {
			t.Fatalf("configured JML [abs] is missing %q:\n%s", fragment, longSource)
		}
	}
}

func TestCfgDispatchInvalidTargetStillCreatesEmittedDemand(t *testing.T) {
	context := codegen.NewContext()
	instruction := &cpu65816.Instruction{
		Address:         0x008000,
		DispatchKind:    "long",
		DispatchEntries: []uint32{0x001234},
	}
	source := strings.Join(emitJSLDispatch(context, instruction), "\n")
	want := codegen.Variant{Address: 0x001234, M: 1, X: 1}
	if _, found := context.Demands[want]; !found {
		t.Fatalf("cfg dispatch target did not create emitted demand: %#v", want)
	}
	if !strings.Contains(source, "bank_00_1234_M1X1(cpu)") {
		t.Fatalf("cfg dispatch target call was not emitted:\n%s", source)
	}
}

func TestInvalidCrossBankLongJumpUsesLoudTrap(t *testing.T) {
	// JML $00:1234 is outside the supported static LoROM code window.
	source := emitTestFunction(t, []byte{0x5c, 0x34, 0x12, 0x00},
		FunctionOptions{Name: "LongJump", UnresolvedAllowed: true})
	if !strings.Contains(source,
		"cpu_trace_unresolved_stub_trap(cpu, 0x001234") {
		t.Fatalf("invalid cross-bank JML remained silent:\n%s", source)
	}
}

func TestCrossBankLongJumpUsesPostPLPLiveWidths(t *testing.T) {
	image := make(rom.Image, 0x10000)
	copy(image, []byte{
		0x08,       // PHP: save entry M0X0
		0xe2, 0x30, // SEP #$30: block is now M1X1
		0x80, 0x00, // BRA to a new block at $8005
		0x28,                   // PLP: restore M0X0
		0x5c, 0x00, 0x80, 0x01, // JML $01:8000
	})
	image[0x8000] = 0x60 // valid target in LoROM bank $01
	context := codegen.NewContext()
	result, err := EmitFunction(image, 0, 0x8000, 0, 0, FunctionOptions{
		Name: "RestoreThenJump", Codegen: context, UnresolvedAllowed: true,
	})
	if err != nil {
		t.Fatalf("EmitFunction: %v", err)
	}
	if !strings.Contains(result.Source, "bank_01_8000_M0X0(cpu)") ||
		strings.Contains(result.Source, "bank_01_8000_M1X1(cpu)") {
		t.Fatalf("cross-bank JML did not use post-PLP M/X:\n%s", result.Source)
	}
	if _, found := context.Demands[codegen.Variant{
		Address: 0x018000, M: 0, X: 0,
	}]; !found {
		t.Fatalf("post-PLP JML demand = %+v", context.Demands)
	}
}

func TestConditionalHLESourceUsesCompiledEntryFacts(t *testing.T) {
	for m := uint8(0); m < 2; m++ {
		for x := uint8(0); x < 2; x++ {
			options := FunctionOptions{
				HLEFunctionIf: config.HLEFunctionIf{
					Function: "Hook", Predicate: "Admit", SourceAware: true,
				},
			}
			lines := emitFunctionEntry("NamedAlias", 0x018123, m, x, options, nil, true)
			source := strings.Join(lines, "\n")
			for _, fragment := range []string{
				fmt.Sprintf("const RecompCompiledEntry _compiled_entry = {0x018123u, %d, %d};", m, x),
				"extern RecompReturn Hook(CpuState *cpu, RecompCompiledEntry source);",
				"extern bool Admit(CpuState *cpu, RecompCompiledEntry source);",
				"if (Admit(cpu, _compiled_entry))",
				"RecompReturn _r = Hook(cpu, _compiled_entry);",
			} {
				if !strings.Contains(source, fragment) {
					t.Fatalf("missing %q in %s", fragment, source)
				}
			}
			if strings.Index(source, "g_cpu_entry_s[") > strings.Index(source, "_compiled_entry =") {
				t.Fatal("source hook precedes original return capture")
			}
		}
	}
}

// A family wrapper is the ordinary source-aware wrapper plus exactly the
// #if shim after the hook declarations and the #endif before the closing
// brace; every other byte, including the signature line, is unchanged.
func TestNativeFamilySplitInsertsOnlyTheShim(t *testing.T) {
	// LDA $00; BEQ +1; NOP; RTS decodes alike at every width into three
	// blocks, so the #endif must follow the last one, not an earlier block.
	image := make(rom.Image, 0x8000)
	copy(image, []byte{0xA5, 0x00, 0xF0, 0x01, 0xEA, 0x60})
	hook := config.HLEFunctionIf{Function: "Hook", Predicate: "Admit", SourceAware: true}
	shim := "#if SNESRECOMP_NATIVE_FAMILY_GAME_RANDOM\n" +
		"  RecompReturn _r = Hook(cpu, _compiled_entry);\n" +
		"  RecompStackPop();\n" +
		"  return cpu_finish_hle_return(cpu, _r, _entry_s, _hrv);\n" +
		"#else\n"
	const declaration = "  extern bool Admit(CpuState *cpu, RecompCompiledEntry source);\n"
	const tail = "  RecompStackPop();\n  return RECOMP_RETURN_NORMAL;\n}\n"
	for m := uint8(0); m < 2; m++ {
		for x := uint8(0); x < 2; x++ {
			base, err := EmitFunction(image, 0, 0x8000, m, x, FunctionOptions{HLEFunctionIf: hook})
			if err != nil {
				t.Fatal(err)
			}
			familyHook := hook
			familyHook.Family = "game_random"
			family, err := EmitFunction(image, 0, 0x8000, m, x, FunctionOptions{HLEFunctionIf: familyHook})
			if err != nil {
				t.Fatal(err)
			}
			if strings.Count(base.Source, declaration) != 1 || !strings.HasSuffix(base.Source, tail) {
				t.Fatalf("fixture shape changed:\n%s", base.Source)
			}
			want := strings.Replace(base.Source, declaration, declaration+shim, 1)
			want = strings.TrimSuffix(want, "}\n") + "#endif\n}\n"
			if family.Source != want {
				t.Fatalf("M%dX%d family split differs from the base plus the shim:\n--- got\n%s--- want\n%s", m, x, family.Source, want)
			}
			last := strings.LastIndex(family.Source, "cpu_trace_block(cpu, 0x")
			if last < 0 || strings.Index(family.Source, "#endif") < last || strings.Count(family.Source, "cpu_trace_block(") != 3 {
				t.Fatalf("decoded body is not wholly inside the #else branch:\n%s", family.Source)
			}
			signature := fmt.Sprintf("RecompReturn bank_00_8000_M%dX%d(CpuState *cpu) {\n", m, x)
			if !strings.HasPrefix(family.Source, signature) {
				t.Fatalf("signature line changed:\n%s", family.Source)
			}
		}
	}
}

// Decision 6: a family entry whose body code would be emitted outside its own
// wrapper is an error naming the entry, never a partial split.
func TestNativeFamilyRefusesBodyOutsideItsWrapper(t *testing.T) {
	image := make(rom.Image, 0x8000)
	copy(image, []byte{0xA9, 0x05, 0x60})
	hook := config.HLEFunctionIf{Function: "Hook", Predicate: "Admit", SourceAware: true, Family: "game_random"}
	for _, tc := range []struct {
		name    string
		options FunctionOptions
		want    string
	}{
		{"region body", FunctionOptions{HLEFunctionIf: hook, RegionBody: &RegionBodyOptions{HelperName: "Region", OwnerPC: 0x8000}}, "owns resumable-region body code"},
		{"region wrapper", FunctionOptions{HLEFunctionIf: hook, RegionWrapper: &RegionWrapperOptions{HelperName: "Region", OwnerPC: 0x8100, Selector: 1}}, "enters resumable-region body code"},
		{"replaced stub", FunctionOptions{HLEFunctionIf: hook, HLEFunction: "Replaced"}, "unconditional HLE entry"},
		{"without source", FunctionOptions{HLEFunctionIf: config.HLEFunctionIf{Function: "Hook", Predicate: "Admit", Family: "game_random"}}, "requires a source-aware hook"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			_, err := EmitFunction(image, 0, 0x8000, 1, 1, tc.options)
			if err == nil || !strings.Contains(err.Error(), tc.want) || !strings.Contains(err.Error(), "$008000") {
				t.Fatalf("error = %v, want %q naming $008000", err, tc.want)
			}
		})
	}
}
