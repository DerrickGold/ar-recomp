package main

import (
	"encoding/xml"
	"fmt"
	"regexp"
	"strings"
)

func macOSPlist(release string) string {
	// Bundle versions are numeric; retain the complete release stamp separately.
	version := "0.0.0"
	if match := regexp.MustCompile(`^v?([0-9]+\.[0-9]+\.[0-9]+)(?:[-+].*)?$`).FindStringSubmatch(release); match != nil {
		version = match[1]
	}
	var stamp strings.Builder
	xml.EscapeText(&stamp, []byte(release))
	return fmt.Sprintf(`<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>ActRaiserRecompBuilder</string>
<key>CFBundleIdentifier</key><string>org.actraiserrecomp.builder</string>
<key>CFBundleName</key><string>ActRaiser Recomp Builder</string>
<key>CFBundleIconFile</key><string>ActRaiserRecompBuilder.icns</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleShortVersionString</key><string>%s</string>
<key>CFBundleVersion</key><string>%s</string>
<key>ActRaiserBuildVersion</key><string>%s</string>
<key>LSMinimumSystemVersion</key><string>12.0</string>
<key>NSHighResolutionCapable</key><true/>
</dict></plist>
`, version, version, stamp.String())
}
