#!/bin/sh
# Airside's installer and updater (https://airside.run/install, docs/install.md).
#
#   curl -fsSL https://airside.run/install | sh                  install, or update
#   curl -fsSL https://airside.run/install | sh -s -- --beta     the beta channel
#
#   sh install.sh [install] [--beta|--stable] [--version=X.Y.Z] [--force]
#                 [--app-dir=DIR] [--system]
#   sh install.sh update [--check] [--json] [--beta|--stable] [--version=X.Y.Z]
#   sh install.sh uninstall [--keep-data] [--yes]
#
# A Mac (Apple silicon) gets Airside.app, with the server inside it; Airside
# installs the server and the `airside` command on its first launch. Linux
# (x64) gets the server only, in ~/.local/share/airside. Every download is
# checked against its SHA-256 and our signature (the key below) before
# anything is installed. A Mac signs the app with its own local identity, so
# macOS sees each update as the same app (keychain items and permissions
# stay).
#
# The same file ships inside each release (Airside Server.app's Resources;
# beside airside on Linux): `airside update` and `airside uninstall` run it.
# An update never closes tabs on its own: the new version installs beside
# the old one, and the server moves onto it once it has no tabs, or when you
# say so. It never uses sudo unless you pass --system.
#
# Test-only switches (environment): AIRSIDE_RELEASES (where the releases are),
# AIRSIDE_LOGIN_KEYCHAIN (the keychain that keeps the signing keychain's
# password, instead of the login keychain), AIRSIDE_INSTALL_BUNDLE_ID (another
# bundle id for the app), AIRSIDE_HOME and AIRSIDE_USER_HOME (passed to
# Airside: a test home).
set -eu

RELEASES=${AIRSIDE_RELEASES:-https://airside.run/releases}
# Our release key (src/airside/release-key.pub; docs/release.md).
KEY='-----BEGIN PUBLIC KEY-----
MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEjNsRW2f9RtfztuGB2WtVybF/jGud
tXAPPMWnZyQUSkLz4p1xMqNiKVs/T5/kxSZtUVgv/EOzh/pHnLGabqQT/Q==
-----END PUBLIC KEY-----'
# The Mac's own signing identity (app/scripts/signing.sh makes the same one).
SIGN_NAME="Airside Local Signing"
SIGN_ACCOUNT="keychain"
RC_MARK="# added by Airside's installer"

# ---- output ------------------------------------------------------------------

if [ -t 1 ]; then
  B=$(printf '\033[1m'); D=$(printf '\033[2m'); G=$(printf '\033[32m'); R=$(printf '\033[31m'); N=$(printf '\033[0m')
else
  B=; D=; G=; R=; N=
fi
say() { printf '%s\n' "$*"; }
step() { printf '%s==>%s %s\n' "$B" "$N" "$*"; }
done_() { printf '  %s✓%s %s\n' "$G" "$N" "$*"; }
note() { printf '  %s%s%s\n' "$D" "$*" "$N"; }
die() { printf '%sairside:%s %s\n' "$R" "$N" "$*" >&2; exit 1; }
need() { command -v "$1" >/dev/null 2>&1 || die "$2"; }

# ---- arguments ---------------------------------------------------------------

COMMAND=install
CHANNEL=
VERSION=
FORCE=0
CHECK=0
JSON=0
KEEP_DATA=0
YES=0
SYSTEM=0
APP_DIR=
usage() {
  cat <<'HELP'
Airside's installer (https://airside.run/install):
  curl -fsSL https://airside.run/install | sh [-s -- <options>]
  sh install.sh [install] [--beta|--stable] [--version=X.Y.Z] [--force]
                [--app-dir=DIR] [--system]
  sh install.sh update [--check] [--json] [--beta|--stable] [--version=X.Y.Z]
  sh install.sh uninstall [--keep-data] [--yes]
Once installed: airside update [--check], airside uninstall [--keep-data].
HELP
  exit "${1:-0}"
}
while [ $# -gt 0 ]; do
  case "$1" in
    install|update|uninstall) COMMAND=$1 ;;
    --beta) CHANNEL=beta ;;
    --stable) CHANNEL=stable ;;
    --version=*) VERSION=${1#--version=} ;;
    --version) [ $# -ge 2 ] || die "--version needs a version (0.1.0)"; VERSION=$2; shift ;;
    --force|--reinstall) FORCE=1 ;;
    --check) CHECK=1 ;;
    --json) JSON=1 ;;
    --keep-data) KEEP_DATA=1 ;;
    --yes|-y) YES=1 ;;
    --system) SYSTEM=1 ;;
    --app-dir=*) APP_DIR=${1#--app-dir=} ;;
    --app-dir) [ $# -ge 2 ] || die "--app-dir needs a folder"; APP_DIR=$2; shift ;;
    -h|--help|help) usage 0 ;;
    *) die "unknown option $1 (see https://airside.run/install)" ;;
  esac
  shift
done
case "$VERSION" in ''|[0-9]*.[0-9]*.[0-9]*) ;; *) die "--version wants X.Y.Z, not $VERSION" ;; esac

# ---- the machine -------------------------------------------------------------

OS=$(uname -s)
case "$OS" in
  Darwin)
    # uname -m says x86_64 under Rosetta too; ask the hardware.
    [ "$(sysctl -n hw.optional.arm64 2>/dev/null || echo 0)" = 1 ] ||
      die "Airside needs a Mac with Apple silicon (M1 or later). Intel Macs aren't supported."
    PLATFORM=macos-arm64
    ;;
  Linux)
    case "$(uname -m)" in
      x86_64|amd64) PLATFORM=linux-x64 ;;
      *) die "Airside's Linux server runs on x64 only, not $(uname -m)." ;;
    esac
    ;;
  *) die "Airside runs on macOS (Apple silicon) and Linux (x64), not $OS." ;;
esac

[ -n "${HOME:-}" ] || die "HOME isn't set"
if [ "$OS" = Darwin ]; then
  AIRSIDE_DATA="${AIRSIDE_HOME:-$HOME/Library/Application Support/Airside}"
  STATE="$AIRSIDE_DATA/install.conf"
else
  SHARE="${XDG_DATA_HOME:-$HOME/.local/share}/airside"
  [ $SYSTEM = 1 ] && SHARE=/opt/airside
  CONFIG="${XDG_CONFIG_HOME:-$HOME/.config}"
  AIRSIDE_DATA="${AIRSIDE_HOME:-$CONFIG/airside}"
  STATE="$SHARE/install.conf"
fi
BIN_DIR="$HOME/.local/bin"
[ "$OS" = Linux ] && [ $SYSTEM = 1 ] && BIN_DIR=/usr/local/bin

# install.conf: what an earlier run did (channel, where the app went, the rc
# line), for updates and uninstall.
state_get() { [ -f "$STATE" ] && sed -n "s/^$1=//p" "$STATE" | tail -n 1 || true; }
state_set() {
  mkdir -p "$(dirname "$STATE")"
  { [ -f "$STATE" ] && grep -v "^$1=" "$STATE" || true; printf '%s=%s\n' "$1" "$2"; } > "$STATE.new"
  mv "$STATE.new" "$STATE"
}

TMP=
cleanup() { [ -z "$TMP" ] || rm -rf "$TMP"; }
trap cleanup EXIT
trap 'exit 130' INT TERM
work() { [ -n "$TMP" ] || TMP=$(mktemp -d "${TMPDIR:-/tmp}/airside-install.XXXXXX"); }

# The tty, for questions (stdin is the script under curl | sh). No tty (run
# by Airside, or by an agent): no.
ask_tty() {
  ( : < /dev/tty ) 2>/dev/null || return 1
  printf '%s [y/N] ' "$1" > /dev/tty
  read -r answer < /dev/tty || return 1
  case "$answer" in y|Y|yes|Yes) return 0 ;; *) return 1 ;; esac
}
ask() { [ $YES = 1 ] && return 0; ask_tty "$1"; }

# a >= b, as dotted versions.
version_ge() {
  awk -v a="$1" -v b="$2" 'BEGIN {
    n = split(a, x, "."); m = split(b, y, "."); if (m > n) n = m
    for (i = 1; i <= n; i++) { if (x[i] + 0 > y[i] + 0) exit 0; if (x[i] + 0 < y[i] + 0) exit 1 }
    exit 0 }'
}

# json_get FILE PATH: the value at PATH (a.b.c) in a JSON file, strings
# unescaped (JSON_RAW=1: as written). Enough for our release files.
json_get() {
  awk -v want="$2" -v raw="${JSON_RAW:-0}" '
    function path(   p, j) { p = key[1]; for (j = 2; j <= d; j++) p = p "." key[j]; return p }
    { text = text $0 "\n" }
    END {
      n = length(text); i = 1; d = 0
      while (i <= n) {
        c = substr(text, i, 1)
        if (c == "{" || c == "[") {
          d++; kind[d] = c; expect[d] = (c == "{"); idx[d] = 0; key[d] = (c == "[" ? "0" : ""); i++; continue
        }
        if (c == "}" || c == "]") { d--; i++; continue }
        if (c == ",") { if (kind[d] == "{") expect[d] = 1; else key[d] = ++idx[d]; i++; continue }
        if (c == ":" || c == " " || c == "\t" || c == "\r" || c == "\n") { i++; continue }
        if (c == "\"") {
          s = ""; r = "\""; i++
          while (i <= n) {
            c = substr(text, i, 1)
            if (c == "\\") {
              e = substr(text, i + 1, 1); r = r c e; i += 2
              if (e == "n") s = s "\n"; else if (e == "t") s = s "\t"; else if (e == "r") s = s "\r"
              else if (e == "u") { s = s "?"; r = r substr(text, i, 4); i += 4 }
              else s = s e
              continue
            }
            i++
            if (c == "\"") break
            s = s c; r = r c
          }
          r = r "\""
          if (kind[d] == "{" && expect[d]) { key[d] = s; expect[d] = 0; continue }
          if (path() == want) { print (raw ? r : s); exit 0 }
          continue
        }
        s = ""
        while (i <= n && index(",}] \t\r\n", substr(text, i, 1)) == 0) { s = s substr(text, i, 1); i++ }
        if (path() == want) { print s; exit 0 }
      }
      exit 1
    }' "$1"
}

sha256() {
  if command -v shasum >/dev/null 2>&1; then shasum -a 256 "$1" | awk '{print $1}'
  else sha256sum "$1" | awk '{print $1}'; fi
}

OPENSSL=/usr/bin/openssl
[ -x "$OPENSSL" ] || OPENSSL=$(command -v openssl || true)

# verify FILE SIG: SIG is a DER signature of FILE by our key.
verify() {
  work
  printf '%s\n' "$KEY" > "$TMP/key.pub"
  "$OPENSSL" dgst -sha256 -verify "$TMP/key.pub" -signature "$2" "$1" >/dev/null 2>&1
}

fetch() {  # fetch URL FILE
  curl -fsSL --retry 3 --connect-timeout 15 -o "$2" "$1" || die "couldn't download $1"
}

# ---- what's out there --------------------------------------------------------

# Reads the release to install into $TMP/release.json (signed by our key):
# the version the channel names, or --version's. Sets REL_VERSION, REL_BUILD.
read_release() {
  work
  need curl "curl is needed (apt install curl)"
  [ -n "$OPENSSL" ] || die "openssl is needed to check Airside's signature (apt install openssl)"
  channel=${CHANNEL:-$(state_get channel)}
  channel=${channel:-stable}
  if [ -n "$VERSION" ]; then
    REL_VERSION=$VERSION
  else
    file=latest.json
    [ "$channel" = beta ] && file=beta.json
    fetch "$RELEASES/$file" "$TMP/channel.json"
    REL_VERSION=$(json_get "$TMP/channel.json" version) || die "$RELEASES/$file names no version"
  fi
  fetch "$RELEASES/$REL_VERSION/release.json" "$TMP/release.json"
  fetch "$RELEASES/$REL_VERSION/release.json.sig" "$TMP/release.json.sig"
  verify "$TMP/release.json" "$TMP/release.json.sig" ||
    die "$RELEASES/$REL_VERSION/release.json isn't signed by Airside's key: not installing it"
  [ "$(json_get "$TMP/release.json" version)" = "$REL_VERSION" ] || die "release $REL_VERSION names another version"
  REL_BUILD=$(json_get "$TMP/release.json" build)
  CHANNEL=$channel
}

# Downloads the platform's file into $TMP and checks its size, SHA-256 and
# signature. Sets DOWNLOAD.
download() {
  r="$TMP/release.json"
  url=$(json_get "$r" "platforms.$PLATFORM.url") || die "release $REL_VERSION has nothing for $PLATFORM"
  size=$(json_get "$r" "platforms.$PLATFORM.size")
  sum=$(json_get "$r" "platforms.$PLATFORM.sha256")
  sig=$(json_get "$r" "platforms.$PLATFORM.signature")
  DOWNLOAD="$TMP/$(basename "$url")"
  step "Downloading Airside $REL_VERSION ($(awk -v s="$size" 'BEGIN { printf "%.0f MB", s / 1e6 }'))"
  if [ -t 2 ]; then
    curl -fL# --retry 3 --connect-timeout 15 -o "$DOWNLOAD" "$url" || die "couldn't download $url"
  else
    fetch "$url" "$DOWNLOAD"
  fi
  [ "$(wc -c < "$DOWNLOAD" | tr -d ' ')" = "$size" ] || die "$url: wrong size (try again)"
  [ "$(sha256 "$DOWNLOAD")" = "$sum" ] || die "$url: wrong SHA-256 (try again)"
  printf %s "$sig" | "$OPENSSL" base64 -d -A > "$DOWNLOAD.sig"
  verify "$DOWNLOAD" "$DOWNLOAD.sig" || die "$url isn't signed by Airside's key: not installing it"
  done_ "checked: SHA-256 and Airside's signature"
}

# ==== macOS ===================================================================

APP_NAME="Airside.app"

plist_get() { /usr/libexec/PlistBuddy -c "Print :$2" "$1/Contents/Info.plist" 2>/dev/null; }

# The installed Airside.app, if any. A test home (AIRSIDE_HOME) has only the
# one its install.conf names, never the person's own.
installed_app() {
  set -- "$(state_get app)"
  [ -n "${AIRSIDE_HOME:-}" ] || set -- "$@" "/Applications/$APP_NAME" "$HOME/Applications/$APP_NAME"
  for a in "$@"; do
    [ -n "$a" ] && [ -d "$a/Contents/MacOS" ] && { echo "$a"; return 0; }
  done
  return 1
}

# Makes "Airside Local Signing" if this Mac doesn't have it, unlocks its
# keychain and sets IDENTITY, SIGN_KEYCHAIN. As app/scripts/signing.sh: a
# self-signed code-signing certificate in a keychain of its own (kept out of
# the search list), whose random password is in the login keychain, where
# /usr/bin/security made it and reads it back without asking. The key's
# partition list lets codesign use it without a prompt.
signing_identity() {
  SIGN_KEYCHAIN="$HOME/Library/Keychains/airside-signing.keychain-db"
  # The login keychain (a test may name another).
  set -- ${AIRSIDE_LOGIN_KEYCHAIN:+"$AIRSIDE_LOGIN_KEYCHAIN"}
  found=0
  pass=$(security find-generic-password -s "$SIGN_NAME" -a "$SIGN_ACCOUNT" -w "$@" 2>/dev/null) || found=$?
  # 44: no such item. Anything else (a locked login keychain, over SSH): don't make a new
  # identity, which macOS would take for another app.
  if [ $found != 0 ] && [ $found != 44 ]; then
    die "couldn't read \"$SIGN_NAME\"'s password from your login keychain (is it locked?
  Over SSH: security unlock-keychain). Then run this again."
  fi
  if [ ! -f "$SIGN_KEYCHAIN" ] || [ -z "$pass" ]; then
    [ -f "$SIGN_KEYCHAIN" ] && die "$SIGN_KEYCHAIN is there but its password isn't in your login keychain.
  Move it away (or: security delete-keychain \"$SIGN_KEYCHAIN\") and run this again."
    work
    pass=$(/usr/bin/openssl rand -hex 24)
    cat > "$TMP/cert.cnf" <<CNF
[req]
distinguished_name = dn
prompt = no
x509_extensions = ext
[dn]
CN = $SIGN_NAME
[ext]
basicConstraints = critical, CA:false
keyUsage = critical, digitalSignature
extendedKeyUsage = critical, codeSigning
subjectKeyIdentifier = hash
CNF
    /usr/bin/openssl req -x509 -newkey rsa:2048 -nodes -days 7300 -sha256 \
      -config "$TMP/cert.cnf" -keyout "$TMP/key.pem" -out "$TMP/cert.pem" 2>/dev/null
    /usr/bin/openssl pkcs12 -export -inkey "$TMP/key.pem" -in "$TMP/cert.pem" \
      -name "$SIGN_NAME" -passout "pass:$pass" -out "$TMP/cert.p12"
    rm -f "$TMP/key.pem"
    mkdir -p "$(dirname "$SIGN_KEYCHAIN")"
    # create-keychain adds it to the search list: put the list back as it was.
    security list-keychains -d user | sed 's/^ *"//; s/"$//' > "$TMP/keychains"
    security create-keychain -p "$pass" "$SIGN_KEYCHAIN"
    if [ -s "$TMP/keychains" ]; then
      tr '\n' '\0' < "$TMP/keychains" | xargs -0 security list-keychains -d user -s
    fi
    security set-keychain-settings "$SIGN_KEYCHAIN"   # no auto-lock
    security unlock-keychain -p "$pass" "$SIGN_KEYCHAIN"
    security import "$TMP/cert.p12" -k "$SIGN_KEYCHAIN" -P "$pass" -T /usr/bin/codesign >/dev/null
    security set-key-partition-list -S apple-tool:,apple:,codesign: -s -k "$pass" "$SIGN_KEYCHAIN" >/dev/null
    security add-generic-password -U -s "$SIGN_NAME" -a "$SIGN_ACCOUNT" -w "$pass" \
      -j "The password of ~/Library/Keychains/airside-signing (Airside's installer)" "$@"
    rm -f "$TMP/cert.p12"
    MADE_IDENTITY=1
  fi
  security unlock-keychain -p "$pass" "$SIGN_KEYCHAIN"
  IDENTITY=$(security find-certificate -c "$SIGN_NAME" -Z "$SIGN_KEYCHAIN" 2>/dev/null | awk '/^SHA-1 hash:/ {print $3; exit}')
  [ -n "$IDENTITY" ] || die "no \"$SIGN_NAME\" certificate in $SIGN_KEYCHAIN"
}

# Signs APP with the identity, inner code first: loose dylibs and executables,
# then the bundles inside, deepest first, then the app.
sign_app() {
  app=$1
  sg() { codesign --force --sign "$IDENTITY" --keychain "$SIGN_KEYCHAIN" --timestamp=none \
           --preserve-metadata=entitlements "$1" 2>"$TMP/codesign.log" ||
           die "couldn't sign $1: $(cat "$TMP/codesign.log")"; }
  depth_sorted() { awk '{ print gsub("/", "/"), $0 }' | sort -rn | cut -d' ' -f2-; }
  # Loose code: dylibs, and executables in a bundle's MacOS other than its own.
  find "$app" -type f \( -name '*.dylib' -o -perm -u+x \) | while IFS= read -r f; do
    case "$f" in
      *.dylib) ;;
      */Contents/MacOS/*)
        bundle=${f%/Contents/MacOS/*}
        [ "$(plist_get "$bundle" CFBundleExecutable)" = "$(basename "$f")" ] && continue ;;
      *) continue ;;
    esac
    echo "$f"
  done | depth_sorted > "$TMP/loose"
  find "$app" -mindepth 1 -type d \( -name '*.app' -o -name '*.framework' -o -name '*.airside' \
    -o -name '*.xpc' -o -name '*.appex' -o -name '*.bundle' \) | depth_sorted > "$TMP/bundles"
  while IFS= read -r f; do sg "$f"; done < "$TMP/loose"
  while IFS= read -r f; do sg "$f"; done < "$TMP/bundles"
  sg "$app"
  codesign --verify --deep --strict "$app" 2>"$TMP/codesign.log" || die "the signed app doesn't verify: $(cat "$TMP/codesign.log")"
}

# The pids of Airside processes run from APP (processes show its real path:
# /private/tmp for /tmp).
app_pids() {
  real=$(cd -P "$1" 2>/dev/null && pwd || echo "$1")
  { pgrep -f "^$1/Contents/MacOS/Airside( |\$)"
    [ "$real" = "$1" ] || pgrep -f "^$real/Contents/MacOS/Airside( |\$)"; } 2>/dev/null || true
}

# Puts Airside.app (from $TMP) at TARGET: beside it first, then two renames.
swap_app() {
  new=$1 target=$2
  dir=$(dirname "$target")
  as=
  if [ ! -w "$dir" ] || { [ -e "$target" ] && [ ! -w "$target" ]; }; then
    [ $SYSTEM = 1 ] || die "can't write to $dir (pass --system to use sudo, or --app-dir=~/Applications)"
    as=sudo
  fi
  $as mkdir -p "$dir"
  staged="$dir/.Airside.app.new"
  old="$dir/.Airside.app.old"
  $as rm -rf "$staged" "$old"
  $as mv "$new" "$staged"
  if [ -e "$target" ]; then
    $as mv "$target" "$old"
  fi
  $as mv "$staged" "$target"
  $as rm -rf "$old" &
  /System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "$target" 2>/dev/null || true
}

# The server version inside an app (Airside installs it as Versions/<it>).
server_version() { /usr/libexec/PlistBuddy -c "Print :AirsideServerVersion" "$1/Contents/Helpers/Airside Server.airside/Contents/Info.plist" 2>/dev/null; }

# Opens Airside (with a test home's variables) and waits until it has
# installed its server: Versions/Current is the app's version.
launch_and_wait() {
  app=$1; shift
  set -- "$@" -a "$app"
  for var in AIRSIDE_HOME AIRSIDE_USER_HOME AIRSIDE_OLD_SERVER_APP; do
    eval "val=\${$var:-}"
    [ -n "$val" ] && set -- --env "$var=$val" "$@"
  done
  [ "$FIRST" = 1 ] && set -- "$@" --args --dashboard
  # open passes this environment on. A dev Airside's AIRSIDE_SERVER_APP (when its Install
  # runs this) would keep the new app from installing its own server.
  env -u AIRSIDE_SERVER_APP open "$@" || die "couldn't open $app"
  want=$(server_version "$app")
  current="$AIRSIDE_DATA/Server/Versions/Current"
  i=0
  while [ $i -lt 90 ]; do
    [ "$(readlink "$current" 2>/dev/null)" = "$want" ] && [ -x "$current/Airside Server.app/Contents/MacOS/airside" ] && return 0
    sleep 1; i=$((i + 1))
  done
  die "Airside didn't install its server within 90 s (look in $AIRSIDE_DATA/Server/Versions)"
}

# ~/.local/bin on the PATH: one line in the shell's rc file, if it isn't.
path_line() {
  case ":$PATH:" in *":$BIN_DIR:"*) return 0 ;; esac
  shell=$(basename "${SHELL:-sh}")
  case "$shell" in
    zsh) rc="${ZDOTDIR:-$HOME}/.zshrc"; line="export PATH=\"\$HOME/.local/bin:\$PATH\"" ;;
    bash) if [ "$OS" = Darwin ]; then rc="$HOME/.bash_profile"; else rc="$HOME/.bashrc"; fi
          line="export PATH=\"\$HOME/.local/bin:\$PATH\"" ;;
    fish) rc="${XDG_CONFIG_HOME:-$HOME/.config}/fish/config.fish"; line="fish_add_path -g \$HOME/.local/bin" ;;
    *) rc="$HOME/.profile"; line="export PATH=\"\$HOME/.local/bin:\$PATH\"" ;;
  esac
  [ "$BIN_DIR" = "$HOME/.local/bin" ] || return 0
  if [ -f "$rc" ] && grep -qF "$RC_MARK" "$rc"; then
    return 0
  fi
  mkdir -p "$(dirname "$rc")"
  printf '\n%s %s\n' "$line" "$RC_MARK" >> "$rc"
  state_set rc "$rc"
  RC_ADDED=$rc
}

mac_install() {
  APP=$(installed_app || true)
  FIRST=0
  [ -n "$APP" ] || FIRST=1
  if [ -n "$APP_DIR" ]; then
    APP="$APP_DIR/$APP_NAME"
  elif [ -z "$APP" ]; then
    [ -z "${AIRSIDE_HOME:-}" ] || [ "$COMMAND" = update ] ||
      die "with AIRSIDE_HOME (a test home), say where the app goes: --app-dir=DIR"
    if [ -w /Applications ] || [ $SYSTEM = 1 ]; then APP="/Applications/$APP_NAME"; else APP="$HOME/Applications/$APP_NAME"; fi
  fi
  [ -d "$APP/Contents/MacOS" ] || FIRST=1
  have_version=; have_build=0
  if [ $FIRST = 0 ]; then
    have_version=$(plist_get "$APP" CFBundleShortVersionString || true)
    have_build=$(plist_get "$APP" CFBundleVersion || echo 0)
    case "$have_build" in ''|*[!0-9]*) have_build=0 ;; esac
  fi
  [ "$COMMAND" = update ] && [ $FIRST = 1 ] && die "Airside isn't installed: curl -fsSL https://airside.run/install | sh"

  read_release
  if [ $CHECK = 1 ]; then report_check "$have_version" "$have_build"; return; fi
  if [ $FIRST = 0 ] && [ $FORCE = 0 ]; then
    if [ "$REL_BUILD" -eq "$have_build" ]; then
      say "Airside $have_version is installed ($APP) and up to date."
      # Airside installs its server when it opens: if it hasn't yet, open it.
      if [ "$(readlink "$AIRSIDE_DATA/Server/Versions/Current" 2>/dev/null)" != "$(server_version "$APP")" ]; then
        step "Installing its server (Airside opens in the menu bar)"
        launch_and_wait "$APP" -g
        server_after_update "$AIRSIDE_DATA/Server/Versions/Current/Airside Server.app/Contents/MacOS/airside"
      fi
      finish_mac "up to date"
      return
    fi
    [ "$REL_BUILD" -gt "$have_build" ] ||
      die "$APP is $have_version (build $have_build), newer than $REL_VERSION (build $REL_BUILD): not going back (--force does)"
  fi
  min=$(json_get "$TMP/release.json" minimum_macos || echo 0)
  os_version=$(sw_vers -productVersion)
  version_ge "$os_version" "$min" ||
    die "Airside $REL_VERSION needs macOS $min or later; this Mac has $os_version."

  download
  step "Unpacking"
  mkdir "$TMP/app"
  tar -xJf "$DOWNLOAD" -C "$TMP/app" || die "couldn't unpack $DOWNLOAD"
  rm -f "$DOWNLOAD"
  new="$TMP/app/$APP_NAME"
  [ -d "$new/Contents/MacOS" ] || die "the download has no $APP_NAME"
  xattr -dr com.apple.quarantine "$new" 2>/dev/null || true
  if [ -n "${AIRSIDE_INSTALL_BUNDLE_ID:-}" ]; then
    /usr/libexec/PlistBuddy -c "Set :CFBundleIdentifier $AIRSIDE_INSTALL_BUNDLE_ID" "$new/Contents/Info.plist"
  fi

  step "Signing it with this Mac's own identity"
  MADE_IDENTITY=0
  signing_identity
  sign_app "$new"
  if [ $MADE_IDENTITY = 1 ]; then
    done_ "made \"$SIGN_NAME\" ($IDENTITY), in ~/Library/Keychains/airside-signing.keychain-db"
  else
    done_ "signed with \"$SIGN_NAME\" ($IDENTITY)"
  fi

  pids=$(app_pids "$APP")
  if [ -n "$pids" ]; then
    step "Quitting Airside (its tabs keep running in the server)"
    kill $pids 2>/dev/null || true
    i=0; while [ -n "$(app_pids "$APP")" ] && [ $i -lt 20 ]; do sleep 0.5; i=$((i + 1)); done
  fi
  step "Installing $APP"
  swap_app "$new" "$APP"
  state_set app "$APP"
  state_set channel "$CHANNEL"
  done_ "Airside $REL_VERSION"

  if [ $FIRST = 1 ]; then
    step "Opening Airside (it installs the server and the airside command)"
    launch_and_wait "$APP"
  elif [ -n "$pids" ]; then
    step "Opening Airside again"
    launch_and_wait "$APP" -g
  else
    step "Updating the server (Airside opens in the menu bar)"
    launch_and_wait "$APP" -g
  fi
  done_ "the server: $AIRSIDE_DATA/Server/Versions/Current"
  [ $FIRST = 1 ] || server_after_update "$AIRSIDE_DATA/Server/Versions/Current/Airside Server.app/Contents/MacOS/airside"
  finish_mac installed
}

# How to update and undo: `airside update` once the installed airside has
# this script inside it, else this script again.
how_to() {
  if [ -f "$1" ]; then
    say "Update: airside update        Undo all of it: airside uninstall"
  else
    say "Update: curl -fsSL https://airside.run/install | sh"
    say "Undo all of it: curl -fsSL https://airside.run/install | sh -s -- uninstall"
  fi
}

# The link, the PATH, the skill, and what happened.
finish_mac() {
  cli="$AIRSIDE_DATA/Server/Versions/Current/Airside Server.app/Contents/MacOS/airside"
  RC_ADDED=
  if [ -z "${AIRSIDE_HOME:-}" ] || [ -n "${AIRSIDE_USER_HOME:-}" ]; then
    link="$BIN_DIR/airside"
    # Airside made it; make it if it's off (only ever over a link of ours).
    if [ -x "$cli" ] && [ ! -e "$link" ] && [ ! -L "$link" ]; then
      mkdir -p "$BIN_DIR" && ln -s "$cli" "$link"
    fi
    path_line
  fi
  [ "$1" = installed ] || return 0
  say ""
  say "${B}Airside $REL_VERSION is installed.${N}"
  say "  $APP"
  say "  the server and the airside command: $AIRSIDE_DATA/Server"
  [ -L "$BIN_DIR/airside" ] && say "  $BIN_DIR/airside -> the server's airside"
  for skills in "$HOME/.agents/skills" "$HOME/.claude/skills"; do
    [ -f "$skills/airside/SKILL.md" ] && say "  the agent skill: $skills/airside"
  done
  if [ -n "$RC_ADDED" ]; then
    say "  added $BIN_DIR to your PATH in $RC_ADDED (open a new terminal, or: export PATH=\"$BIN_DIR:\$PATH\")"
  fi
  if [ $FIRST = 1 ]; then
    say ""
    say "macOS may ask a few things once (later updates keep your answers):"
    say "  - to let \"Airside Server\" find devices on your local network, when a page wants to;"
    say "  - for Chrome's \"Safe Storage\" keychain item, if you bring your logins along: choose Always Allow;"
    say "  - a notification that \"airside\" can run in the background, if you start the server at login."
    say ""
    say "Try: airside open https://example.com   (or ask your agent: \"Use Airside to ...\")"
  fi
  say ""
  how_to "$AIRSIDE_DATA/Server/Versions/Current/Airside Server.app/Contents/Resources/install.sh"
}

# ==== Linux ===================================================================

linux_cli() { echo "$SHARE/Versions/Current/airside/airside"; }

linux_installed() {
  [ -x "$(linux_cli)" ] || return 1
  "$(linux_cli)" version 2>/dev/null | awk 'NR == 1 { gsub(/[()]/, ""); print $2, $4 }'
}

linux_install() {
  have=$(linux_installed || true)
  have_version=${have% *}; have_build=${have#* }
  [ -n "$have" ] || { have_version=; have_build=0; }
  FIRST=0; [ -n "$have" ] || FIRST=1
  [ "$COMMAND" = update ] && [ $FIRST = 1 ] && die "Airside isn't installed: curl -fsSL https://airside.run/install | sh"
  read_release
  if [ $CHECK = 1 ]; then report_check "$have_version" "$have_build"; return; fi
  if [ $FIRST = 0 ] && [ $FORCE = 0 ]; then
    if [ "$REL_BUILD" -eq "$have_build" ]; then
      say "Airside $have_version is installed ($SHARE) and up to date."
      # A server an earlier update left on its old version (it had tabs).
      server_after_update "$(linux_cli)"
      return
    fi
    [ "$REL_BUILD" -gt "$have_build" ] ||
      die "$have_version (build $have_build) is installed, newer than $REL_VERSION: not going back (--force does)"
  fi
  min=$(json_get "$TMP/release.json" "platforms.$PLATFORM.minimum_glibc" || echo 0)
  glibc=$(getconf GNU_LIBC_VERSION 2>/dev/null | awk '{print $2}')
  [ -n "$glibc" ] || die "Airside's Linux server needs glibc $min or later (this system has none: musl?)"
  version_ge "$glibc" "$min" || die "Airside $REL_VERSION needs glibc $min or later; this system has $glibc."
  need xz "xz is needed to unpack Airside (apt install xz-utils)"
  need tar "tar is needed"

  as=
  if [ $SYSTEM = 1 ] && [ "$(id -u)" != 0 ]; then as=sudo; fi
  download
  step "Installing $SHARE"
  name="$REL_VERSION-$REL_BUILD"
  versions="$SHARE/Versions"
  $as mkdir -p "$versions"
  partial="$versions/.$name.partial"
  $as rm -rf "$partial"
  $as mkdir -p "$partial"
  # 0.1.0's tarball carries macOS attributes GNU tar warns about.
  if tar --version 2>/dev/null | grep -q GNU; then
    $as tar --warning=no-unknown-keyword -xJf "$DOWNLOAD" -C "$partial" || die "couldn't unpack $DOWNLOAD"
  else
    $as tar -xJf "$DOWNLOAD" -C "$partial" || die "couldn't unpack $DOWNLOAD"
  fi
  rm -f "$DOWNLOAD"
  [ -x "$partial/airside/airside" ] || die "the download has no airside/airside"
  $as rm -rf "$versions/$name"
  $as mv "$partial" "$versions/$name"
  $as ln -sfn "$name" "$versions/.Current.new"
  $as mv -T "$versions/.Current.new" "$versions/Current"
  [ $SYSTEM = 1 ] || state_set channel "$CHANNEL"
  done_ "Airside $REL_VERSION in $versions/$name"

  cli=$(linux_cli)
  # The server: at login (systemd's user unit), and onto the new version.
  unit="$CONFIG/systemd/user/airside.service"
  if [ $SYSTEM = 1 ] || ! command -v systemctl >/dev/null 2>&1 ||
     ! systemctl --user show-environment >/dev/null 2>&1; then
    [ $FIRST = 1 ] && note "no systemd user session: start the server with: airside server start"
  elif [ $FIRST = 1 ] && [ ! -f "$unit" ]; then
    if server_status "$cli"; then
      note "a server is already running here: to start this one at login instead (its tabs close):"
      note "  airside server install"
    else
      step "Starting the server at login (systemd user unit)"
      "$cli" server install || die "airside server install failed"
    fi
  fi
  # Older airsides wrote their real folder in the unit, not Current.
  if [ -f "$unit" ] && ! grep -q "Versions/Current/airside/airside" "$unit"; then
    sed -i "s|^ExecStart=\"[^\"]*/airside\"|ExecStart=\"$cli\"|" "$unit"
    systemctl --user daemon-reload 2>/dev/null || true
  fi
  [ $FIRST = 1 ] || server_after_update "$cli"

  # After `server install`: older airsides linked their real folder.
  link="$BIN_DIR/airside"
  if [ ! -e "$link" ] || [ -L "$link" ]; then
    $as mkdir -p "$BIN_DIR"
    $as ln -sfn "$cli" "$link"
    done_ "$link -> $cli"
  else
    note "$link is a file, not ours: left alone"
  fi
  linux_prune "$versions" "$name"

  RC_ADDED=
  path_line
  say ""
  say "${B}Airside $REL_VERSION is installed.${N}"
  say "  the server and the airside command: $SHARE"
  say "  its data: $AIRSIDE_DATA"
  [ -n "$RC_ADDED" ] && say "  added $BIN_DIR to your PATH in $RC_ADDED (log in again, or: export PATH=\"$BIN_DIR:\$PATH\")"
  say ""
  how_to "$SHARE/Versions/Current/airside/install.sh"
}

# Keeps Current, the running server's version and one more.
linux_prune() {
  versions=$1 current=$2
  running=
  if server_status "$(linux_cli)"; then
    running=$(readlink "/proc/$(json_get "$TMP/status.json" pid)/exe" 2>/dev/null || true)
  fi
  kept=0
  for v in $(ls -t "$versions"); do
    [ "$v" = Current ] || [ "$v" = "$current" ] && continue
    case "$running" in "$versions/$v/"*) continue ;; esac
    kept=$((kept + 1))
    [ $kept -le 1 ] || $as rm -rf "${versions:?}/$v"
  done
}

# ==== the server, after an update =============================================

# server_status CLI: the server answers; its `server status --json` is in
# $TMP/status.json.
server_status() {
  work
  [ -x "$1" ] && "$1" server status --json > "$TMP/status.json" 2>/dev/null &&
    [ "$(json_get "$TMP/status.json" running)" = true ]
}

# Whether the running server is the release's build.
server_is_new() {
  server_status "$1" && [ "$(json_get "$TMP/status.json" build || echo 0)" = "$REL_BUILD" ]
}

# Stops the server and starts it again, from Current.
restart_server() {
  cli=$1
  step "Restarting the server on $REL_VERSION"
  # `start` goes through the login item if there is one (it names Current).
  "$cli" server stop >/dev/null || die "airside server stop failed"
  "$cli" server start >/dev/null || die "airside server start failed"
  i=0
  while [ $i -lt 60 ]; do server_is_new "$cli" && break; sleep 1; i=$((i + 1)); done
  server_is_new "$cli" || die "the server didn't come back on $REL_VERSION (airside server status)"
  done_ "the server runs $REL_VERSION"
}

# CLI is Current's airside. The new version is installed beside the running
# server's, which keeps its tabs: it moves now if it has none (on a Mac,
# Airside does that) or if the person says so here, and otherwise later.
server_after_update() {
  cli=$1
  server_status "$cli" || return 0
  if server_is_new "$cli"; then
    done_ "the server runs $REL_VERSION"
    return 0
  fi
  old=$(json_get "$TMP/status.json" version || echo "the old version")
  tabs=$(json_get "$TMP/status.json" tabs || echo 0)
  if [ "$tabs" = 0 ]; then
    if [ "$OS" = Darwin ]; then
      # Airside restarts it once it sees no tabs.
      i=0
      while [ $i -lt 30 ]; do server_is_new "$cli" && break; sleep 1; i=$((i + 1)); done
      if server_is_new "$cli"; then done_ "the server runs $REL_VERSION"; return 0; fi
      server_status "$cli" || return 0
      tabs=$(json_get "$TMP/status.json" tabs || echo 0)
      [ "$tabs" = 0 ] && { restart_server "$cli"; return 0; }
    else
      restart_server "$cli"
      return 0
    fi
  fi
  t="$tabs tabs"; [ "$tabs" = 1 ] && t="1 tab"
  if ask_tty "The server still runs $old, with $t open. Restart it on $REL_VERSION now (its tabs close; saved profiles stay)?"; then
    restart_server "$cli"
    return 0
  fi
  note "the server keeps running $old while it has $t open."
  if [ "$OS" = Darwin ]; then
    note "It moves to $REL_VERSION once they're closed, or now with Restart Server to Update"
    note "in Airside's menu (its tabs close)."
  else
    note "To move it to $REL_VERSION (its tabs close): airside server stop && airside server start"
  fi
}

# ==== update --check ==========================================================

report_check() {
  have_version=$1 have_build=$2
  newer=false
  [ "$REL_BUILD" -gt "${have_build:-0}" ] && newer=true
  if [ $JSON = 1 ]; then
    notes=$(JSON_RAW=1 json_get "$TMP/release.json" notes || echo '""')
    printf '{"installed": "%s", "installed_build": %s, "available": "%s", "build": %s, "channel": "%s", "update": %s, "notes": %s}\n' \
      "$have_version" "${have_build:-0}" "$REL_VERSION" "$REL_BUILD" "$CHANNEL" "$newer" "$notes"
  elif [ $newer = true ]; then
    say "Airside $REL_VERSION is available ($CHANNEL; you have ${have_version:-none})."
    json_get "$TMP/release.json" notes | sed 's/^/  /'
    say "Update: airside update"
  else
    say "Airside ${have_version:-} is up to date ($CHANNEL: $REL_VERSION)."
  fi
}

# ==== uninstall ===============================================================

uninstall() {
  if [ "$OS" = Darwin ]; then
    APP=$(installed_app || true)
    cli="$AIRSIDE_DATA/Server/Versions/Current/Airside Server.app/Contents/MacOS/airside"
  else
    APP=
    cli=$(linux_cli)
  fi
  say "This removes Airside:"
  [ -n "$APP" ] && say "  $APP"
  say "  the server, its login item and the airside command"
  if [ $KEEP_DATA = 1 ]; then
    say "  (your profiles and settings stay: $AIRSIDE_DATA)"
  else
    say "  ${B}your profiles, their logins and settings${N}: $AIRSIDE_DATA"
  fi
  if [ $YES = 0 ]; then
    ask "Go ahead?" || die "nothing removed (--yes to skip this question)"
  fi
  # Airside first: it would start the server again.
  if [ -n "$APP" ]; then
    pids=$(app_pids "$APP")
    if [ -n "$pids" ]; then
      step "Quitting Airside"
      kill $pids 2>/dev/null || true
      sleep 1
    fi
  fi
  if [ -x "$cli" ]; then
    step "Stopping the server"
    "$cli" server uninstall >/dev/null 2>&1 || true
    "$cli" server stop >/dev/null 2>&1 || true
  fi
  if [ "$OS" = Darwin ]; then
    if [ -n "$APP" ]; then
      rm -rf "$APP" 2>/dev/null || { [ $SYSTEM = 1 ] && sudo rm -rf "$APP"; } || note "couldn't remove $APP"
      done_ "removed $APP"
    fi
    rm -rf "$AIRSIDE_DATA/Server"
    done_ "removed the server ($AIRSIDE_DATA/Server)"
  else
    as=
    [ $SYSTEM = 1 ] && [ "$(id -u)" != 0 ] && as=sudo
    $as rm -rf "$SHARE"
    done_ "removed $SHARE"
  fi
  link="$BIN_DIR/airside"
  if [ -L "$link" ]; then
    case "$(readlink "$link")" in
      *"/Airside Server.app/Contents/MacOS/airside"|*/Versions/*/airside/airside)
        rm -f "$link" 2>/dev/null || sudo rm -f "$link"; done_ "removed $link" ;;
    esac
  fi
  if [ -z "${AIRSIDE_HOME:-}" ] || [ -n "${AIRSIDE_USER_HOME:-}" ]; then
    home=${AIRSIDE_USER_HOME:-$HOME}
    for skills in "$home/.agents/skills" "$home/.claude/skills"; do
      if [ -f "$skills/airside/.installed-by-airside-app" ]; then
        rm -rf "$skills/airside"
        done_ "removed the agent skill in $skills"
      fi
    done
  fi
  rc=$(state_get rc)
  if [ -n "$rc" ] && [ -f "$rc" ] && grep -qF "$RC_MARK" "$rc"; then
    grep -vF "$RC_MARK" "$rc" > "$rc.airside-tmp" && cat "$rc.airside-tmp" > "$rc" && rm -f "$rc.airside-tmp"
    done_ "removed the PATH line from $rc"
  fi
  if [ $KEEP_DATA = 0 ]; then
    rm -rf "$AIRSIDE_DATA"
    if [ "$OS" = Darwin ]; then
      [ -n "${AIRSIDE_HOME:-}" ] || rm -rf "$HOME/Library/Caches/Airside"
      if [ -z "${AIRSIDE_HOME:-}" ]; then
        defaults delete run.airside.app >/dev/null 2>&1 || true
        # Proxy passwords the server kept.
        while security delete-generic-password -s "Airside Proxy" >/dev/null 2>&1; do :; done
      fi
    else
      rm -rf "${XDG_CACHE_HOME:-$HOME/.cache}/airside"
    fi
    done_ "removed your data ($AIRSIDE_DATA)"
  else
    rm -f "$STATE"
  fi
  if [ "$OS" = Darwin ]; then
    keychain="$HOME/Library/Keychains/airside-signing.keychain-db"
    if [ -f "$keychain" ]; then
      say ""
      say "This Mac's signing identity, \"$SIGN_NAME\", stays unless you remove it. Keep it if"
      say "you may install Airside again: macOS then remembers what you allowed it."
      if [ $YES = 0 ] && ask "Remove the signing identity too?"; then
        set -- ${AIRSIDE_LOGIN_KEYCHAIN:+"$AIRSIDE_LOGIN_KEYCHAIN"}
        security delete-keychain "$keychain" 2>/dev/null || rm -f "$keychain"
        security delete-generic-password -s "$SIGN_NAME" -a "$SIGN_ACCOUNT" "$@" >/dev/null 2>&1 || true
        done_ "removed \"$SIGN_NAME\""
      else
        note "kept. To remove it later: security delete-keychain \"$keychain\""
        note "  and: security delete-generic-password -s \"$SIGN_NAME\" -a $SIGN_ACCOUNT"
      fi
    fi
  fi
  say ""
  say "Airside is uninstalled."
}

# ==== main ====================================================================

case "$COMMAND" in
  uninstall) uninstall ;;
  *)
    if [ "$OS" = Darwin ]; then mac_install; else linux_install; fi
    ;;
esac
