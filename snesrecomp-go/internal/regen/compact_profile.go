package regen

import (
	"bufio"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

// The optional profile lists guest block PCs observed during representative
// replay sessions. It affects representation only, never variant discovery.
func loadCompactProfile(configDir string) (map[uint32]struct{}, error) {
	path := filepath.Join(configDir, "compact-hot-pcs.txt")
	file, err := os.Open(path)
	if errors.Is(err, os.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, err
	}
	defer file.Close()

	hot := make(map[uint32]struct{})
	lines := bufio.NewScanner(file)
	for line := 1; lines.Scan(); line++ {
		text, _, _ := strings.Cut(lines.Text(), "#")
		text = strings.TrimSpace(text)
		if text == "" {
			continue
		}
		pc, err := strconv.ParseUint(text, 16, 24)
		if err != nil || len(text) != 6 {
			return nil, fmt.Errorf("%s:%d: expected a six-digit hexadecimal guest block PC", path, line)
		}
		hot[uint32(pc)] = struct{}{}
	}
	if err := lines.Err(); err != nil {
		return nil, fmt.Errorf("read %s: %w", path, err)
	}
	if len(hot) == 0 {
		return nil, fmt.Errorf("%s: expected at least one profiled block PC", path)
	}
	return hot, nil
}
