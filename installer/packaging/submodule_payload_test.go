package packaging_test

import (
	"bytes"
	"io/fs"
	"os"
	"os/exec"
	"path/filepath"
	"testing"
)

func TestUtilsPayloadIncludesPinnedSDKWithoutNDS(t *testing.T) {
	cmake := releaseCMake(t)
	root, err := filepath.Abs("../..")
	if err != nil {
		t.Fatal(err)
	}
	tmp := t.TempDir()
	build, payload := filepath.Join(tmp, "build"), filepath.Join(tmp, "payload")
	for _, args := range [][]string{
		{"-S", filepath.Join(root, "installer/packaging/android-utils"), "-B", build, "-DCMAKE_INSTALL_PREFIX=" + payload},
		{"--install", build},
	} {
		if out, err := exec.Command(cmake, args...).CombinedOutput(); err != nil {
			t.Fatalf("stage shared installer payload: %v\n%s", err, out)
		}
	}
	runtime := filepath.Join(root, "snesrecomp-go/runtime")
	files := []string{"LICENSE", "NOTICE.md", "PROVENANCE.md", "licenses/Snaggletooth-LICENSE.txt"}
	err = fs.WalkDir(os.DirFS(runtime), "include", func(path string, entry fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if !entry.IsDir() && entry.Name() != ".DS_Store" {
			files = append(files, path)
		}
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
	if len(files) <= 4 {
		t.Fatal("pinned runtime has no public SDK headers")
	}
	for _, name := range files {
		want, err := os.ReadFile(filepath.Join(runtime, filepath.FromSlash(name)))
		if err != nil {
			t.Fatal(err)
		}
		got, err := os.ReadFile(filepath.Join(payload, "utils/snesrecomp-go/runtime", filepath.FromSlash(name)))
		if err != nil || !bytes.Equal(got, want) {
			t.Errorf("SDK file missing or differs from pinned checkout: %s (%v)", name, err)
		}
	}
	for _, name := range []string{
		"utils/platforms/nds", "utils/snesrecomp-nds", "utils/snesrecomp-go/.git",
		"utils/snesrecomp-go/runtime/src", "utils/snesrecomp-go/runtime/runner.cmake",
	} {
		if _, err := os.Stat(filepath.Join(payload, name)); !os.IsNotExist(err) {
			t.Errorf("unexpected source-only installer entry: %s (%v)", name, err)
		}
	}
}
