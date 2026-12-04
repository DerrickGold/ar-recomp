package project

import (
	"slices"
	"testing"
)

func TestAndroidLinkNamesEachLibraryAfterItsFile(t *testing.T) {
	for _, soname := range []string{androidLibraryName, nativeModuleName("actraiser2-native", TargetOS("aarch64-linux-android.29"))} {
		args := androidLinkArgs("/crt", soname)
		for _, want := range []string{"-shared", "-Wl,-soname," + soname, "-Wl,-z,max-page-size=16384", "-ldl"} {
			if !slices.Contains(args, want) {
				t.Fatalf("%s link lacks %s: %v", soname, want, args)
			}
		}
	}
	if got := nativeModuleName("actraiser2-native", TargetOS("aarch64-linux-android.29")); got != "actraiser2-native.so" {
		t.Fatalf("Android module name %s", got)
	}
}
