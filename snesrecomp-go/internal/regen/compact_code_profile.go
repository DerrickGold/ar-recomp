package regen

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
)

func loadCompactShipping(configDir string) (bool, error) {
	path := filepath.Join(configDir, "compact-code.json")
	data, err := os.ReadFile(path)
	if errors.Is(err, os.ErrNotExist) {
		return false, nil
	}
	if err != nil {
		return false, err
	}
	var profile string
	if err := json.Unmarshal(data, &profile); err != nil {
		return false, fmt.Errorf("%s: %w", path, err)
	}
	if profile != "shipping" {
		return false, fmt.Errorf("%s: unknown compact code profile %q", path, profile)
	}
	return true, nil
}
