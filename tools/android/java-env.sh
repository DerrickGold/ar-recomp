# shellcheck shell=bash
# Sourced by the Android build scripts: export JAVA_HOME as a JDK that the
# pinned Gradle 8.12 / Android Gradle Plugin 8.7 can run on (JDK 17-23).
#
# A shell-wide JAVA_HOME is kept only when it is such a JDK. One left over for
# an older JDK, or for a JDK since removed, would otherwise fail the build, so
# a supported installed JDK is used instead and the switch is printed.
#
#   source tools/android/java-env.sh && ar_select_jdk build-apk

AR_JDK_MINIMUM=17
AR_JDK_MAXIMUM=23

# Major version of the JDK at $1, or nothing when $1 holds no working java.
ar_jdk_major() {
  [[ -n "$1" && -x "$1/bin/java" ]] || return 0
  local version
  version=$({ "$1/bin/java" -version 2>&1 || true; } | sed -n 's/.* version "\([^"]*\)".*/\1/p' | head -n 1)
  if [[ $version == 1.* ]]; then version=${version#1.}; fi   # 1.8.0_92 -> 8
  version=${version%%[!0-9]*}
  echo "$version"
}

ar_jdk_supported() {
  local major
  major=$(ar_jdk_major "$1")
  [[ -n "$major" ]] && (( major >= AR_JDK_MINIMUM && major <= AR_JDK_MAXIMUM ))
}

# $1 names the calling script in messages.
ar_select_jdk() {
  local tool=$1 candidate version
  if [[ -n "${JAVA_HOME:-}" ]] && ar_jdk_supported "$JAVA_HOME"; then
    export JAVA_HOME
    return 0
  fi
  local candidates=()
  for (( version = AR_JDK_MINIMUM; version <= AR_JDK_MAXIMUM; version++ )); do
    if [[ -x /usr/libexec/java_home ]]; then
      candidates+=("$(/usr/libexec/java_home -v "$version" 2>/dev/null || true)")
    fi
    candidates+=("/opt/homebrew/opt/openjdk@$version/libexec/openjdk.jdk/Contents/Home"
                 "/usr/local/opt/openjdk@$version/libexec/openjdk.jdk/Contents/Home"
                 "/usr/lib/jvm/java-$version-openjdk" "/usr/lib/jvm/java-$version-openjdk-amd64"
                 "/usr/lib/jvm/java-$version-openjdk-arm64" "/usr/lib/jvm/temurin-$version-jdk")
  done
  candidates+=("/Applications/Android Studio.app/Contents/jbr/Contents/Home"
               "$HOME/Applications/Android Studio.app/Contents/jbr/Contents/Home"
               /usr/lib/jvm/*)
  if command -v java >/dev/null 2>&1; then
    candidates+=("$(cd "$(dirname "$(readlink -f "$(command -v java)" 2>/dev/null || command -v java)")/.." 2>/dev/null && pwd || true)")
  fi
  for candidate in "${candidates[@]}"; do
    if ar_jdk_supported "$candidate"; then
      if [[ -n "${JAVA_HOME:-}" ]]; then
        local found
        found=$(ar_jdk_major "$JAVA_HOME")
        echo "$tool: JAVA_HOME ($JAVA_HOME) is ${found:+Java $found, }not a JDK $AR_JDK_MINIMUM-$AR_JDK_MAXIMUM; using $candidate" >&2
      fi
      export JAVA_HOME=$candidate
      return 0
    fi
  done
  echo "$tool: needs a JDK $AR_JDK_MINIMUM-$AR_JDK_MAXIMUM for Gradle; ${JAVA_HOME:+JAVA_HOME ($JAVA_HOME) is not one, and }none was found." >&2
  echo "$tool: install one (macOS: brew install openjdk@17; Debian/Ubuntu: apt install openjdk-17-jdk) or set JAVA_HOME to it." >&2
  return 1
}
