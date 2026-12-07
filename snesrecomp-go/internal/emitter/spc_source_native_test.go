package emitter

import (
	"fmt"
	"os"
	"os/exec"
	"strings"
	"testing"

	"github.com/DerrickGold/snesrecomp-go/internal/config"
	"github.com/DerrickGold/snesrecomp-go/internal/rom"
)

func TestSPCUploadCompiledSource(t *testing.T) {
	image := make(rom.Image, 0x18000)
	for _, convention := range []config.SPCUploadReturn{"", config.SPCUploadReturnShort, config.SPCUploadReturnLong} {
		for m := uint8(0); m < 2; m++ {
			for x := uint8(0); x < 2; x++ {
				result, err := EmitFunction(image, 2, 0x9964, m, x, FunctionOptions{
					Name: "UnrelatedName", HLESPCUpload: true, SPCUploadReturn: convention,
				})
				if err != nil {
					t.Fatal(err)
				}
				if convention == "" {
					if strings.Contains(result.Source, "RecompCompiledEntry") || !strings.Contains(result.Source, "if (!RtlUploadSpcImageFromDp(cpu))") {
						t.Fatal("legacy SPC directive changed its upload contract")
					}
					continue
				}
				returnBytes := 2
				if convention == config.SPCUploadReturnLong {
					returnBytes = 3
				}
				for _, required := range []string{
					fmt.Sprintf("const RecompCompiledEntry _compiled_entry = {0x029964u, %d, %d};", m, x),
					fmt.Sprintf("RtlUploadSpcImageFromEntry(cpu, _compiled_entry, %du)", returnBytes),
				} {
					if !strings.Contains(result.Source, required) {
						t.Fatalf("missing %q:\n%s", required, result.Source)
					}
				}
			}
		}
	}
	if _, err := EmitFunction(image, 2, 0x9964, 0, 0, FunctionOptions{
		HLESPCUpload: true, SPCUploadReturn: "guessed",
	}); err == nil {
		t.Fatal("emitter accepted an invalid physical return")
	}
}

func TestSPCUploadSourceNative(t *testing.T) {
	if testing.Short() {
		t.Skip("native SPC source contract")
	}
	cmake, err := exec.LookPath("cmake")
	if err != nil {
		t.Skip("native SPC source contract needs CMake")
	}
	var entries []config.Entry
	for _, entry := range []struct {
		name string
		pc   uint16
	}{{"ShortUpload", 0x9a56}, {"LongUpload", 0x9964}} {
		for m := uint8(0); m < 2; m++ {
			for x := uint8(0); x < 2; x++ {
				entries = append(entries, config.Entry{Name: entry.name, Start: entry.pc, EntryMX: config.MX{M: m, X: x}})
			}
		}
	}
	source, err := EmitBank(make(rom.Image, 0x18000), 2, entries, BankOptions{
		HLESPCUpload: map[uint16]struct{}{0x9964: {}, 0x9a56: {}},
		HLESPCUploadReturns: map[uint16]config.SPCUploadReturn{
			0x9964: config.SPCUploadReturnLong, 0x9a56: config.SPCUploadReturnShort,
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	fixture, err := os.ReadFile("testdata/spc_upload_source.c")
	if err != nil {
		t.Fatal(err)
	}
	runNativeContract(t, cmake, map[string]string{
		"generated.c": source,
		"fixture.c":   string(fixture),
		"CMakeLists.txt": `cmake_minimum_required(VERSION 3.20)
project(SPCSourceContract LANGUAGES C CXX)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(SNESRECOMP_ENABLE_IPO OFF CACHE BOOL "" FORCE)
add_subdirectory("${SNESRECOMP_RUNTIME_ROOT}" runtime)
add_executable(spc_source_contract fixture.c)
target_link_libraries(spc_source_contract PRIVATE snesrecomp_runtime)
set_property(TARGET spc_source_contract PROPERTY LINKER_LANGUAGE CXX)
`,
	}, "spc_source_contract")
}
