package config

import (
	"os"
	"path/filepath"
	"testing"
)

func TestSPCUploadReturnConvention(t *testing.T) {
	for _, tc := range []struct {
		name, directives string
		want             SPCUploadReturn
		invalid          bool
	}{
		{"legacy", "hle_spc_upload 9964", "", false},
		{"short", "hle_spc_upload 9964 short", SPCUploadReturnShort, false},
		{"long", "hle_spc_upload 9964 long", SPCUploadReturnLong, false},
		{"unknown", "hle_spc_upload 9964 guessed", "", true},
		{"extra", "hle_spc_upload 9964 short long", "", true},
		{"conflict", "hle_spc_upload 9964 short\nhle_spc_upload 9964 long", "", true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			path := filepath.Join(t.TempDir(), "bank02.cfg")
			if err := os.WriteFile(path, []byte("bank = 02\n"+tc.directives+"\n"), 0600); err != nil {
				t.Fatal(err)
			}
			cfg, err := Load(path)
			if tc.invalid {
				if err == nil {
					t.Fatal("accepted invalid SPC return convention")
				}
				return
			}
			if err != nil {
				t.Fatal(err)
			}
			if len(cfg.HLESPCUpload) != 1 || cfg.HLESPCUpload[0] != 0x9964 || cfg.HLESPCUploadReturns[0x9964] != tc.want {
				t.Fatalf("upload configuration = %#v", cfg)
			}
		})
	}
}
