package emitter

import (
	"fmt"
	"regexp"
	"sort"
	"strconv"
	"strings"

	"github.com/DerrickGold/snesrecomp-go/internal/cfg"
	"github.com/DerrickGold/snesrecomp-go/internal/decoder"
)

type returnBlock struct {
	offset int
	source string
	body   string
}

type returnBlocks map[string][]returnBlock

// IndexReturnBlocks records the terminal blocks that belong to ordinary
// compiled functions. Sharing happens after unit partitioning so its
// helpers can stay private and unit boundaries remain stable.
func IndexReturnBlocks(results []*FunctionResult) returnBlocks {
	index := make(returnBlocks)
	for _, result := range results {
		if len(result.returnBlocks) > 0 {
			index[result.returnBlockFunction] = result.returnBlocks
		}
	}
	return index
}

var returnBlockToken = regexp.MustCompile("(?s)\"(?:\\\\.|[^\"\\\\])*\"|/\\*.*?\\*/|//[^\\n]*|\\b_v[0-9]+\\b")
var returnBlockBoundary = regexp.MustCompile("(?m)^RecompReturn ([A-Za-z_][A-Za-z0-9_]*)\\(CpuState \\*cpu\\) \\{")

func (result *FunctionResult) collectReturnBlocks(function string, order []decoder.DecodeKey, graph *cfg.Graph, blockLines map[decoder.DecodeKey][]string) {
	result.returnBlockFunction = function
	if len(order) == 0 {
		return
	}
	start := strings.Index(result.Source, "\n  "+label(order[0])+":\n")
	if start < 0 {
		return
	}
	offset := start + 1
	for _, key := range order {
		lines := blockLines[key]
		offset += len("  " + label(key) + ":\n")
		source := strings.Join(emitBlockStatements(key, lines), "\n") + "\n"
		block := graph.Blocks[key]
		last := block.Last().Instruction
		// A native return owns the existing activation pop. Never extract
		// a block requiring a local goto, a C local from its owner, or an
		// address-dependent call/return continuation.
		if len(source) >= 400 && len(block.Successors) == 0 &&
			(last.Mnemonic == "RTS" || last.Mnemonic == "RTL") &&
			strings.HasPrefix(lines[len(lines)-1], "{ return sr_return_native(") &&
			!strings.Contains(source, "goto ") && !strings.Contains(source, "_pending_skip") {
			result.returnBlocks = append(result.returnBlocks, returnBlock{
				offset: offset, source: source, body: normalizeReturnBlock(source, function),
			})
		}
		offset += len(source)
	}
}

func normalizeReturnBlock(source, function string) string {
	name := strconv.Quote(function)
	values := make(map[string]string)
	return returnBlockToken.ReplaceAllStringFunc(source, func(token string) string {
		switch {
		case token == name:
			return "_owner_name"
		case strings.HasPrefix(token, "_v"):
			// SSA value IDs are local to each emitted instruction. The
			// complete block carries their definitions and their uses.
			if values[token] == "" {
				values[token] = fmt.Sprintf("_v%d", len(values)+1)
			}
			return values[token]
		default:
			return token
		}
	})
}

type returnBlockSite struct {
	begin, end int
	function   string
}

func (blocks returnBlocks) Share(source string) string {
	entries := returnBlockBoundary.FindAllStringSubmatchIndex(source, -1)
	var bodies []string
	sites := make(map[string][]returnBlockSite)
	for _, entry := range entries {
		function := source[entry[2]:entry[3]]
		close := strings.Index(source[entry[1]:], "\n}\n")
		if close < 0 {
			continue
		}
		limit := entry[1] + close + 1
		for _, block := range blocks[function] {
			begin := entry[0] + block.offset
			end := begin + len(block.source)
			if end > limit || source[begin:end] != block.source {
				continue
			}
			if len(sites[block.body]) == 0 {
				bodies = append(bodies, block.body)
			}
			sites[block.body] = append(sites[block.body], returnBlockSite{begin, end, function})
		}
	}

	type edit struct {
		returnBlockSite
		text string
	}
	var helpers strings.Builder
	var edits []edit
	for _, body := range bodies {
		group := sites[body]
		if len(group) < 2 {
			continue
		}
		name := fmt.Sprintf("sr_shared_return_%d", group[0].begin)
		fmt.Fprintf(&helpers, "static NOINLINE RecompReturn %s(CpuState *cpu, uint16 _entry_s, uint8 _hrv, const char *_owner_name) {\n%s}\n\n", name, body)
		for _, site := range group {
			call := fmt.Sprintf("    return %s(cpu, _entry_s, _hrv, %q);\n", name, site.function)
			edits = append(edits, edit{site, call})
		}
	}
	if len(edits) == 0 {
		return source
	}
	sort.Slice(edits, func(i, j int) bool { return edits[i].begin < edits[j].begin })
	var output strings.Builder
	first := entries[0][0]
	output.WriteString(source[:first])
	output.WriteString(helpers.String())
	for _, edit := range edits {
		output.WriteString(source[first:edit.begin])
		output.WriteString(edit.text)
		first = edit.end
	}
	output.WriteString(source[first:])
	return output.String()
}
