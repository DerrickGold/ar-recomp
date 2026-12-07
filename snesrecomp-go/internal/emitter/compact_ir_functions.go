package emitter

import (
	"fmt"
	"regexp"
	"strconv"
	"strings"
)

// Relative site operands are restricted to the standalone block trace and
// normal return helper. Equal numbers anywhere else retain their meaning.
var compactRoutineSite = regexp.MustCompile(
	`(?m)(?:^    cpu_trace_block\(cpu, |^    \{ return sr_return_native\(cpu, _entry_s, _hrv, )(0x[0-9a-fA-F]{6})u?(,|\);[ \t]*$)`)

type compactRoutineShape struct {
	exact, template string
}

// CompactRoutineIndex maps emitted entries to their pre-C shapes.
type CompactRoutineIndex map[string]compactRoutineShape

func IndexClosedRoutines(index CompactRoutineIndex, results []*FunctionResult) CompactRoutineIndex {
	for _, result := range results {
		if result.ClosedRoutineShape.exact == "" {
			continue
		}
		match := compactFunction.FindStringSubmatch(result.Source)
		if match == nil {
			continue
		}
		if index == nil {
			index = make(CompactRoutineIndex)
		}
		index[match[1]] = result.ClosedRoutineShape
	}
	return index
}

func relocateCompactFunction(body, entry string) (string, bool) {
	word, err := strconv.ParseUint(strings.TrimSuffix(entry, "u"), 0, 32)
	if err != nil {
		return "", false
	}
	origin := int(word & 0xffffff)
	var relocated strings.Builder
	cursor := 0
	for _, match := range compactRoutineSite.FindAllStringSubmatchIndex(body, -1) {
		start, end := match[2], match[3]
		site, err := strconv.ParseUint(body[start:end], 0, 24)
		if err != nil || int(site)>>16 != origin>>16 {
			return "", false
		}
		relocated.WriteString(body[cursor:start])
		relocated.WriteString("(owner_entry & 0xFFFFFFu)")
		delta := int(site) - origin
		if delta > 0 {
			fmt.Fprintf(&relocated, " + 0x%xu", delta)
		} else if delta < 0 {
			fmt.Fprintf(&relocated, " - 0x%xu", -delta)
		}
		cursor = end
		if cursor < len(body) && body[cursor] == 'u' {
			cursor++
		}
	}
	if cursor == 0 {
		return "", false
	}
	relocated.WriteString(body[cursor:])
	return relocated.String(), true
}

var compactRoutineLiteral = regexp.MustCompile(`^    uint(?:8|16|32) _value[0-9]+ = 0x[0-9a-fA-F]+u?;$`)

// Reuse the compact block operand layout on each eligible value line. The
// casts preserve the type of the original literal after record narrowing.
func bindCompactRoutineOperands(body string) (string, []string) {
	var values []string
	lines := strings.Split(body, "\n")
	for i, line := range lines {
		if !compactRoutineLiteral.MatchString(line) && !strings.Contains(line, "cpu_read") &&
			!strings.Contains(line, "cpu_write") && !strings.Contains(line, "sr_compact_op_") &&
			!strings.Contains(line, "sr_read_wram") && !strings.Contains(line, "sr_write_wram") {
			continue
		}
		lines[i] = compactIntegerToken.ReplaceAllStringFunc(line, func(token string) string {
			if !strings.HasPrefix(token, "0x") {
				return token
			}
			raw := strings.TrimSuffix(token, "u")
			value, err := strconv.ParseUint(raw, 0, 32)
			if err != nil {
				return token
			}
			cType := "int"
			if raw != token || value > 0x7fffffff {
				cType = "unsigned int"
			}
			operand := fmt.Sprintf("((%s)__operand%d__)", cType, len(values))
			values = append(values, token)
			return operand
		})
	}
	return strings.Join(lines, "\n"), values
}
