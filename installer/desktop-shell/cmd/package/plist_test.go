package main

import (
	"encoding/xml"
	"testing"
)

func TestMacOSPlistReleaseMetadata(t *testing.T) {
	for _, tc := range []struct{ release, numeric string }{
		{"v1.0.0", "1.0.0"},
		{"v1.2.3-4-g0123abc-dirty", "1.2.3"},
		{"v1.2.3+build.4", "1.2.3"},
		{"v0970", "0.0.0"},
		{"dev<&>", "0.0.0"},
	} {
		t.Run(tc.release, func(t *testing.T) {
			var plist struct {
				Dict struct {
					Entries []struct {
						XMLName xml.Name
						Text    string `xml:",chardata"`
					} `xml:",any"`
				} `xml:"dict"`
			}
			if err := xml.Unmarshal([]byte(macOSPlist(tc.release)), &plist); err != nil {
				t.Fatal(err)
			}
			values := map[string]string{}
			entries := plist.Dict.Entries
			for i := 0; i+1 < len(entries); i += 2 {
				if entries[i].XMLName.Local != "key" {
					t.Fatalf("expected plist key, got %v", entries[i])
				}
				values[entries[i].Text] = entries[i+1].Text
			}
			for key, want := range map[string]string{
				"CFBundleShortVersionString": tc.numeric,
				"CFBundleVersion":            tc.numeric,
				"ActRaiserBuildVersion":      tc.release,
				"CFBundleIdentifier":         "org.actraiserrecomp.builder",
			} {
				if values[key] != want {
					t.Errorf("%s = %q, want %q", key, values[key], want)
				}
			}
		})
	}
}
