#!/usr/bin/env bash
# Create the Android Builder's release signing key, once, on the machine that
# will sign releases:
#
#   tools/android/create-release-key.sh [--dir DIR]
#
# Writes DIR/release.p12 (default ~/.config/actraiser-recomp/android) and the
# private env file sign-release-apk.sh reads, then prints the certificate
# digest to pin in tools/android/release-certificate.sha256.
#
# This key is the app's identity for its whole life: every update must be
# signed with it, and Android's developer verification registers it. Back up
# the keystore and its password somewhere offline. Losing it means players must
# uninstall (and lose their Builder data) to move to a new key.
set -euo pipefail

DIR=$HOME/.config/actraiser-recomp/android
while [[ $# -gt 0 ]]; do
  case "$1" in
    --dir) DIR=$2; shift 2 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done
ALIAS=actraiser-builder
KEYSTORE=$DIR/release.p12
ENV_FILE=${ACTRAISER_ANDROID_SIGNING_ENV:-$(dirname "$DIR")/android-signing.env}
# A working keytool: $JAVA_HOME's, Homebrew's JDK 17, then PATH (macOS's
# /usr/bin/keytool is a stub that fails without a system Java).
KEYTOOL=""
for candidate in "${JAVA_HOME:+$JAVA_HOME/bin/keytool}" /opt/homebrew/opt/openjdk@17/bin/keytool \
                 "$(command -v keytool || true)"; do
  if [[ -n "$candidate" && -x "$candidate" ]] && "$candidate" -help >/dev/null 2>&1; then
    KEYTOOL=$candidate
    break
  fi
done
[[ -n "$KEYTOOL" ]] || { echo "keytool (from a JDK 17+) is required" >&2; exit 2; }
[[ ! -e "$KEYSTORE" ]] || { echo "refusing to replace the existing key: $KEYSTORE" >&2; exit 2; }
[[ ! -e "$ENV_FILE" ]] || { echo "refusing to replace $ENV_FILE" >&2; exit 2; }

if [[ -z "${ACTRAISER_ANDROID_KEYSTORE_PASS:-}" ]]; then
  read -r -s -p "New keystore password (12+ characters): " ACTRAISER_ANDROID_KEYSTORE_PASS; echo
  read -r -s -p "Again: " again; echo
  [[ "$ACTRAISER_ANDROID_KEYSTORE_PASS" == "$again" ]] || { echo "passwords differ" >&2; exit 2; }
fi
[[ ${#ACTRAISER_ANDROID_KEYSTORE_PASS} -ge 12 ]] || { echo "use at least 12 characters" >&2; exit 2; }
export ACTRAISER_ANDROID_KEYSTORE_PASS

umask 077
mkdir -p "$DIR"
# RSA 4096, valid for 50 years: the certificate must outlive every release.
# PKCS#12 keeps one password for the store and the key.
"$KEYTOOL" -genkeypair -keystore "$KEYSTORE" -storetype PKCS12 -alias "$ALIAS" \
  -keyalg RSA -keysize 4096 -sigalg SHA256withRSA -validity 18262 \
  -dname "CN=ActRaiser Recomp Builder" \
  -storepass:env ACTRAISER_ANDROID_KEYSTORE_PASS -keypass:env ACTRAISER_ANDROID_KEYSTORE_PASS
{
  echo "# Android Builder release signing (tools/android/sign-release-apk.sh)."
  printf 'ACTRAISER_ANDROID_KEYSTORE=%q\n' "$KEYSTORE"
  printf 'ACTRAISER_ANDROID_KEY_ALIAS=%q\n' "$ALIAS"
  printf 'ACTRAISER_ANDROID_KEYSTORE_PASS=%q\n' "$ACTRAISER_ANDROID_KEYSTORE_PASS"
} > "$ENV_FILE"
chmod 600 "$ENV_FILE" "$KEYSTORE"

DIGEST=$("$KEYTOOL" -exportcert -keystore "$KEYSTORE" -storetype PKCS12 -alias "$ALIAS" \
  -storepass:env ACTRAISER_ANDROID_KEYSTORE_PASS | \
  { if command -v sha256sum >/dev/null; then sha256sum; else shasum -a 256; fi; } | cut -c1-64)
cat <<EOF
Created $KEYSTORE (alias $ALIAS) and $ENV_FILE.

Certificate SHA-256: $DIGEST

Next:
  1. Pin it:  echo $DIGEST > tools/android/release-certificate.sha256
     and commit that file. Releases refuse any other key.
  2. Back up $KEYSTORE and its password offline, now.
EOF
