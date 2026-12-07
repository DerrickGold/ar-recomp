package project

import (
	"bufio"
	"bytes"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"time"

	"github.com/DerrickGold/snesrecomp-go/internal/regen"
	"github.com/DerrickGold/snesrecomp-go/internal/subprocess"
	"github.com/DerrickGold/snesrecomp-go/internal/tooling"
)

type RegenOptions struct {
	Paths
	AnalysisDBPath             string
	ExperimentalProvenAnalysis bool
	// Independent of loading proven entry/dispatch facts. The historical
	// database path also enabled globally inferred direct-call widths; retain
	// that experimental behavior only when explicitly requested.
	ExperimentalExactDirectCallMX                        bool
	OutlineTailTransfers                                 bool
	RdnmiReadSites                                       bool
	ShipHooks                                            bool
	CompactCode                                          bool
	ShareReturnBlocks                                    bool
	OutlineFunctionEntry                                 bool
	PruneProvenCallMX                                    bool
	ExperimentalStoredTargets, ExperimentalInternalTails bool
	Jobs                                                 int
	AllowStubs                                           bool
	RunTests                                             bool
	GoCommand                                            string
	Stdout                                               io.Writer
	Stderr                                               io.Writer
	// MaxUnitBytes is regen.Options.MaxUnitBytes: zero is the default soft
	// limit on a generated unit's function source, negative disables it.
	MaxUnitBytes int
}

type RegenReport struct {
	Generation  regen.Report
	Stubs       tooling.StubCensusReport
	NewRTSLines []string
}

type StubGateError struct {
	RawMarkers   int
	LogicalSites int
}

func (err *StubGateError) Error() string {
	return fmt.Sprintf("hard stub gate failed: %d raw marker(s), %d logical trap(s)", err.RawMarkers, err.LogicalSites)
}

func Regenerate(options RegenOptions) (RegenReport, error) {
	paths, err := options.Paths.Resolve()
	if err != nil {
		return RegenReport{}, err
	}
	options.Paths = paths
	if (options.ExperimentalProvenAnalysis || options.ExperimentalExactDirectCallMX || options.ExperimentalStoredTargets || options.ExperimentalInternalTails) && filepath.Base(paths.GeneratedDir) == "gen" && filepath.Base(filepath.Dir(paths.GeneratedDir)) == "src" {
		return RegenReport{}, errors.New("experimental generation requires an isolated --out-dir; refusing to replace src/gen")
	}
	if options.Jobs <= 0 {
		options.Jobs = runtime.NumCPU()
	}
	if options.GoCommand == "" {
		options.GoCommand = "go"
	}
	stdout := options.Stdout
	if stdout == nil {
		stdout = io.Discard
	}
	stderr := options.Stderr
	if stderr == nil {
		stderr = io.Discard
	}
	if info, statErr := os.Stat(paths.ROM); statErr != nil || info.IsDir() {
		if statErr == nil {
			statErr = errors.New("path is a directory")
		}
		return RegenReport{}, fmt.Errorf("ROM %s is unavailable: %w", paths.ROM, statErr)
	}
	var database tooling.StaticAnalysisDatabase
	if options.ExperimentalProvenAnalysis {
		if strings.TrimSpace(options.AnalysisDBPath) != "" {
			return RegenReport{}, errors.New("experimental proven analysis and analysis-db are mutually exclusive")
		}
		shadow, err := tooling.AnalyzeAuthoredShadow(tooling.ShadowAnalysisOptions{
			ROMPath: paths.ROM, CFGDir: paths.ConfigDir, Jobs: options.Jobs,
		})
		if err != nil {
			return RegenReport{}, err
		}
		if shadow.Summary.Conflicts > 0 {
			return RegenReport{}, fmt.Errorf("experimental analysis conflicts: %s", tooling.FormatShadowConflicts(shadow))
		}
		database.DispatchFacts, _ = tooling.SelectStaticProvenAutomaticDispatchFacts(shadow)
		database.EntryFacts = append(tooling.SelectStaticProvenRoutineEntryFacts(shadow),
			tooling.SelectStaticProvenContinuationEntryFacts(shadow)...)
	}
	if strings.TrimSpace(options.AnalysisDBPath) != "" {
		analysisPath := resolveUnder(paths.Root, options.AnalysisDBPath)
		database, err = tooling.LoadStaticAnalysisDatabaseFile(analysisPath, paths.ROM)
		if err != nil {
			return RegenReport{}, err
		}
		fmt.Fprintf(stdout, "analysis-db: loaded %d dispatch and %d entry fact(s) from %s\n",
			len(database.DispatchFacts), len(database.EntryFacts), displayPath(paths.Root, analysisPath))
	}

	if options.CompactCode {
		fmt.Fprintln(stdout, "compact code enabled (opcode helpers, shared dispatch and operand records)")
	}
	if options.ExperimentalExactDirectCallMX {
		fmt.Fprintln(stdout, "direct-call M/X: experimental global inference (not per-site proof)")
	} else if options.PruneProvenCallMX {
		fmt.Fprintln(stdout, "direct-call M/X: block-local status proofs with live-state fallback")
	} else {
		fmt.Fprintln(stdout, "direct-call M/X: live-state dispatch (authored force_variant_at overrides retained)")
	}
	step(stdout, fmt.Sprintf("Regenerating banks (%d workers)", options.Jobs))
	generation, err := regen.Run(regen.Options{
		ROMPath: paths.ROM, ConfigDir: paths.ConfigDir, OutputDir: paths.GeneratedDir,
		Jobs: options.Jobs, AllowStubs: true, MaxUnitBytes: options.MaxUnitBytes,
		ProvenDispatchFacts: database.DispatchFacts, ProvenEntryFacts: database.EntryFacts,
		ProvenEntryTemplates:          database.EntryTemplates,
		AllowMatchingAuthoredFacts:    strings.TrimSpace(options.AnalysisDBPath) != "",
		ExperimentalExactDirectCallMX: options.ExperimentalExactDirectCallMX,
		CompactCode:                   options.CompactCode,
		OutlineTailTransfers:          options.OutlineTailTransfers,
		RdnmiReadSites:                options.RdnmiReadSites,
		ShipHooks:                     options.ShipHooks,
		ShareReturnBlocks:             options.ShareReturnBlocks,
		OutlineFunctionEntry:          options.OutlineFunctionEntry,
		PruneProvenCallMX:             options.PruneProvenCallMX,
		ExperimentalStoredTargets:     options.ExperimentalStoredTargets, ExperimentalInternalTails: options.ExperimentalInternalTails,
		Progress: func(format string, values ...any) {
			fmt.Fprintf(stdout, "v2regen: "+format+"\n", values...)
		},
	})
	fmt.Fprintf(stdout, "v2regen: %d banks, %d -> %d variants, %d files (%d changed), %s\n",
		generation.Banks, generation.InitialEntries, generation.FinalEntries,
		generation.Files, generation.ChangedFiles, generation.Elapsed.Round(time.Millisecond))
	if generation.UnresolvedIndirects > 0 {
		fmt.Fprintf(stdout, "v2regen: %d unresolved indirect sites emitted as traps\n", generation.UnresolvedIndirects)
	}
	if generation.StubHits > 0 {
		fmt.Fprintf(stdout, "v2regen: STUB LINT: %d marker(s)\n", generation.StubHits)
	}
	if err != nil {
		return RegenReport{Generation: generation}, err
	}

	step(stdout, "Syncing funcs.h")
	functionCount, err := tooling.SyncFuncsWithGeneratedSources(paths.ConfigDir, paths.FuncsHeader,
		database.EntryFacts, paths.GeneratedDir)
	if err != nil {
		return RegenReport{Generation: generation}, err
	}
	fmt.Fprintf(stdout, "sync-funcs: wrote %d function declarations to %s\n", functionCount, displayPath(paths.Root, paths.FuncsHeader))

	step(stdout, "Refreshing generated-code metadata")
	metadataStarted := time.Now()
	metadata, err := tooling.GenerateMetadata(paths.GeneratedDir, paths.ConfigDir, paths.Metadata, metadataStarted)
	if err != nil {
		return RegenReport{Generation: generation}, err
	}
	fmt.Fprintln(stdout, tooling.FormatMetadataReport(metadata, displayPath(paths.Root, paths.Metadata), time.Since(metadataStarted)))

	step(stdout, "RTS-web census")
	newRTSLines, err := refreshRTSReport(paths, stdout)
	if err != nil {
		return RegenReport{Generation: generation}, err
	}

	step(stdout, "Hard stub census")
	stubs, err := tooling.CensusStubs(paths.GeneratedDir, false, stdout)
	if err != nil {
		return RegenReport{Generation: generation, NewRTSLines: newRTSLines}, err
	}
	report := RegenReport{Generation: generation, Stubs: stubs, NewRTSLines: newRTSLines}

	if options.RunTests {
		step(stdout, "Go recomp toolchain tests")
		if err := runGoTests(options.GoCommand, paths.ToolchainDir, stdout, stderr); err != nil {
			return report, err
		}
	}

	logicalSites := stubs.LogicalTotal()
	if !options.AllowStubs && (generation.StubHits > 0 || logicalSites > 0) {
		return report, &StubGateError{RawMarkers: generation.StubHits, LogicalSites: logicalSites}
	}
	step(stdout, "Regeneration complete")
	return report, nil
}

func refreshRTSReport(paths Paths, output io.Writer) ([]string, error) {
	var current bytes.Buffer
	if _, err := tooling.CensusRTSWebs(tooling.RTSCensusOptions{
		ROMPath: paths.ROM, CFGDir: paths.ConfigDir, Output: &current,
	}); err != nil {
		return nil, err
	}
	if err := writeFile(paths.RTSReport, current.Bytes()); err != nil {
		return nil, fmt.Errorf("write RTS census: %w", err)
	}
	currentLines := uncoveredLines(current.Bytes())
	previousData, err := os.ReadFile(paths.RTSPrevious)
	if err != nil && !os.IsNotExist(err) {
		return nil, fmt.Errorf("read previous RTS census: %w", err)
	}
	var newLines []string
	if os.IsNotExist(err) {
		fmt.Fprintf(output, "first census run — baseline written; full UNC list in %s\n", displayPath(paths.Root, paths.RTSReport))
	} else {
		seen := make(map[string]struct{})
		for _, line := range uncoveredLines(previousData) {
			seen[line] = struct{}{}
		}
		for _, line := range currentLines {
			if _, found := seen[line]; !found {
				newLines = append(newLines, line)
			}
		}
		if len(newLines) == 0 {
			fmt.Fprintln(output, "no new uncovered continuations since last regen")
		} else {
			fmt.Fprintln(output, "!! NEW uncovered continuations since last regen (triage before next play):")
			for _, line := range newLines {
				fmt.Fprintf(output, "  %s\n", line)
			}
		}
	}
	if err := writeFile(paths.RTSPrevious, current.Bytes()); err != nil {
		return nil, fmt.Errorf("write previous RTS census: %w", err)
	}
	return newLines, nil
}

func uncoveredLines(data []byte) []string {
	var lines []string
	scanner := bufio.NewScanner(bytes.NewReader(data))
	for scanner.Scan() {
		line := scanner.Text()
		if strings.Contains(line, "[UNC]") {
			lines = append(lines, line)
		}
	}
	return lines
}

func runGoTests(goCommand, toolchainDir string, stdout, stderr io.Writer) error {
	command := subprocess.Command(goCommand, "test", "./...")
	command.Dir = toolchainDir
	command.Stdout = stdout
	command.Stderr = stderr
	if err := command.Run(); err != nil {
		return fmt.Errorf("Go toolchain tests: %w", err)
	}
	return nil
}

func writeFile(path string, data []byte) error {
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		return err
	}
	return os.WriteFile(path, data, 0o644)
}

func displayPath(root, path string) string {
	relative, err := filepath.Rel(root, path)
	if err == nil && relative != "." && !strings.HasPrefix(relative, ".."+string(filepath.Separator)) {
		return filepath.ToSlash(relative)
	}
	return path
}

func step(output io.Writer, title string) {
	fmt.Fprintf(output, "\n=== %s ===\n", title)
}
