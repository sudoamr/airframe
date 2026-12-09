# Sourced by the other scripts. Paths and helpers.
set -euo pipefail
AIRSIDE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"   # src/airside
SRC="$(cd "$AIRSIDE_DIR/.." && pwd)"                              # src
ROOT="$(cd "$SRC/.." && pwd)"                                    # build root
TARBALLS="$ROOT/.tarballs"
PATCHES="$AIRSIDE_DIR/patches/chromium"
HOST_LAYER="mac-arm64"
TARBALL_URL="https://tarballs.imput.net"
HASH_URL="https://github.com/imputnet/chromium-tarballs/releases/download"
export PATH="$SRC/third_party/depot_tools:$PATH"
export DEPOT_TOOLS_UPDATE=0
die() { echo "error: $*" >&2; exit 1; }
log() { printf '\033[1m[%s] %s\033[0m\n' "$(date +%H:%M:%S)" "$*"; }
git_src() { git -C "$SRC" -c user.name=airside -c user.email=airside@localhost "$@"; }

# Download (or reuse) and verify one layer: fetch_layer VERSION LAYER -> path
fetch_layer() {
  local v=$1 layer=$2 f="chromium-$1-$2.tar.zst"
  mkdir -p "$TARBALLS"
  if [ ! -f "$TARBALLS/$f" ]; then
    log "downloading $f" >&2
    curl -fL --retry 3 -o "$TARBALLS/$f.part" "$TARBALL_URL/chromium-$v/$f" >&2
    mv "$TARBALLS/$f.part" "$TARBALLS/$f"
  fi
  curl -fsSL -o "$TARBALLS/$f.hashes" "$HASH_URL/chromium-$v/$f.hashes" >&2
  local want; want=$(awk '$1=="sha256"{print $2}' "$TARBALLS/$f.hashes")
  local got;  got=$(shasum -a 256 "$TARBALLS/$f" | awk '{print $1}')
  [ "$want" = "$got" ] || die "$f: sha256 mismatch ($got != $want)"
  echo "$TARBALLS/$f"
}

# Unpack VERSION's layers into DIR.
unpack_layers() {
  local v=$1 dir=$2
  mkdir -p "$dir"
  for layer in base "$HOST_LAYER"; do
    local f; f=$(fetch_layer "$v" "$layer")
    log "unpacking $(basename "$f")"
    zstd -dc "$f" | tar -xf - -C "$dir" --strip-components=1
  done
}

# The commit our hook patches sit on: ungoogled/<rev> if UNGOOGLED exists
# (an ungoogled-chromium release tag like 158.0.8127.88-1), else upstream/<VERSION>.
# Delete UNGOOGLED to switch to mainstream Chromium.
base_ref() {
  if [ -s "$AIRSIDE_DIR/UNGOOGLED" ]; then echo "ungoogled/$(cat "$AIRSIDE_DIR/UNGOOGLED")"
  else echo "upstream/$(cat "$AIRSIDE_DIR/VERSION")"; fi
}

# Airside's release version and build number (AIRSIDE_VERSION).
release_version() { sed -n 's/^version="\(.*\)"$/\1/p' "$AIRSIDE_DIR/AIRSIDE_VERSION"; }
release_build() { sed -n 's/^build=\([0-9][0-9]*\)$/\1/p' "$AIRSIDE_DIR/AIRSIDE_VERSION"; }
