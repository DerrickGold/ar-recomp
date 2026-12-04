#!/usr/bin/env bash
# Sign a release Android Builder APK with the project's release key and check
# the result before it can be published:
#
#   tools/android/sign-release-apk.sh UNSIGNED.apk SIGNED.apk VERSION VERSION_CODE
#
# Everyone who sideloads the Builder trusts this key: Android installs an
# update only when it is signed by the same certificate, so a release signed
# with any other key could not update anyone's copy. The certificate's SHA-256
# is therefore pinned in release-certificate.sha256 beside this script, and a
# mismatch stops the release.
#
# The key comes from the environment, or from a private env file
# ($ACTRAISER_ANDROID_SIGNING_ENV, default
# ~/.config/actraiser-recomp/android-signing.env, readable only by you) that
# release-remote's non-interactive SSH sessions can also see:
#
#   ACTRAISER_ANDROID_KEYSTORE        path to the keystore (.p12 or .jks)
#   ACTRAISER_ANDROID_KEY_ALIAS       the key's alias in it
#   ACTRAISER_ANDROID_KEYSTORE_PASS   the keystore password
#   ACTRAISER_ANDROID_KEY_PASS        the key password, if it differs
#
# Passwords reach apksigner by variable name (env:), never on a command line.
# create-release-key.sh makes the key and the env file.
set -euo pipefail

[[ $# -eq 4 ]] || { echo "usage: $0 UNSIGNED.apk SIGNED.apk VERSION VERSION_CODE" >&2; exit 2; }
UNSIGNED=$1
SIGNED=$2
VERSION=$3
VERSION_CODE=$4
HERE=$(cd "$(dirname "$0")" && pwd)
PIN_FILE=$HERE/release-certificate.sha256
BUILD_TOOLS_VERSION=35.0.0
die() { echo "sign-release-apk: $*" >&2; exit 2; }

case "$(uname -s)" in
  Darwin) DEFAULT_SDK=$HOME/Library/Android/sdk ;;
  *) DEFAULT_SDK=$HOME/Android/Sdk ;;
esac
ANDROID_HOME=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$DEFAULT_SDK}}
BUILD_TOOLS=$ANDROID_HOME/build-tools/$BUILD_TOOLS_VERSION
if [[ -z "${JAVA_HOME:-}" && -d /opt/homebrew/opt/openjdk@17 ]]; then
  export JAVA_HOME=/opt/homebrew/opt/openjdk@17/libexec/openjdk.jdk/Contents/Home
fi
for tool in apksigner zipalign aapt2; do
  [[ -x "$BUILD_TOOLS/$tool" ]] || die "build-tools $BUILD_TOOLS_VERSION ($tool) not found under $ANDROID_HOME"
done

if [[ -z "${ACTRAISER_ANDROID_KEYSTORE:-}" ]]; then
  ENV_FILE=${ACTRAISER_ANDROID_SIGNING_ENV:-$HOME/.config/actraiser-recomp/android-signing.env}
  if [[ -f "$ENV_FILE" ]]; then
    [[ -O "$ENV_FILE" ]] || die "$ENV_FILE is not owned by you"
    [[ -z "$(find "$ENV_FILE" -perm -004 -o -perm -040)" ]] || \
      die "$ENV_FILE is readable by others; run: chmod 600 '$ENV_FILE'"
    set -a
    # shellcheck source=/dev/null
    . "$ENV_FILE"
    set +a
  fi
fi
for name in ACTRAISER_ANDROID_KEYSTORE ACTRAISER_ANDROID_KEY_ALIAS ACTRAISER_ANDROID_KEYSTORE_PASS; do
  [[ -n "${!name:-}" ]] || die "no release key: set $name (docs/android.md, \"Releasing the Android Builder\")"
done
[[ -f "$ACTRAISER_ANDROID_KEYSTORE" ]] || die "keystore not found: $ACTRAISER_ANDROID_KEYSTORE"
[[ -f "$PIN_FILE" ]] || die "no pinned release certificate: $PIN_FILE is missing"
PINNED=$(grep -v '^#' "$PIN_FILE" | tr -d ' \t\r\n:' | tr 'A-F' 'a-f')
[[ "$PINNED" =~ ^[0-9a-f]{64}$ ]] || die "$PIN_FILE must hold one SHA-256 certificate digest"

ALIGNED=$SIGNED.aligned
rm -f "$SIGNED" "$ALIGNED" "$SIGNED.idsig"
# 16 KiB alignment for any stored .so, the current Android requirement.
"$BUILD_TOOLS/zipalign" -f -P 16 4 "$UNSIGNED" "$ALIGNED"
KEY_PASS=()
[[ -z "${ACTRAISER_ANDROID_KEY_PASS:-}" ]] || KEY_PASS=(--key-pass env:ACTRAISER_ANDROID_KEY_PASS)
# v2 + v3 (minSdk 29 needs no v1 JAR signature; v3 allows a later key
# rotation without breaking updates). No v4 .idsig: that is for adb streaming.
"$BUILD_TOOLS/apksigner" sign \
  --ks "$ACTRAISER_ANDROID_KEYSTORE" --ks-key-alias "$ACTRAISER_ANDROID_KEY_ALIAS" \
  --ks-pass env:ACTRAISER_ANDROID_KEYSTORE_PASS "${KEY_PASS[@]}" \
  --v1-signing-enabled false --v2-signing-enabled true --v3-signing-enabled true \
  --v4-signing-enabled false \
  --out "$SIGNED" "$ALIGNED"
rm -f "$ALIGNED"

# --- Checks: anything wrong here stops the release -----------------------------
fail() { rm -f "$SIGNED"; die "$*"; }
"$BUILD_TOOLS/zipalign" -c -P 16 4 "$SIGNED" >/dev/null || fail "signed APK is not aligned"
REPORT=$("$BUILD_TOOLS/apksigner" verify --verbose --print-certs "$SIGNED") || fail "apksigner verify failed"
# For minSdk 29 apksigner checks only the v3 block, the one every supported
# Android version reads (the v2 block is still written for older verifiers).
grep -q '^Verified using v3 scheme (APK Signature Scheme v3): true' <<<"$REPORT" || fail "no v3 signature"
[[ $(grep -c '^Signer #[0-9]* certificate SHA-256 digest:' <<<"$REPORT") -eq 1 ]] || fail "expected exactly one signer"
ACTUAL=$(sed -n 's/^Signer #1 certificate SHA-256 digest: //p' <<<"$REPORT" | tr -d ' :' | tr 'A-F' 'a-f')
if [[ "$ACTUAL" != "$PINNED" ]]; then
  fail "signed with certificate $ACTUAL, but $PIN_FILE pins $PINNED. Releases must use the pinned key, or installed copies cannot update."
fi
BADGING=$("$BUILD_TOOLS/aapt2" dump badging "$SIGNED")
grep -q "^package: name='io.github.derrickgold.arrecomp.builder' versionCode='$VERSION_CODE' versionName='$VERSION'" <<<"$BADGING" || \
  fail "package name or version is not what was asked for: $(head -1 <<<"$BADGING")"
! grep -q '^application-debuggable' <<<"$BADGING" || fail "release APK is debuggable"
echo "signed: $SIGNED (certificate SHA-256 $ACTUAL)"
