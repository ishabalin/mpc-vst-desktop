#!/usr/bin/env bash
# The Linux offline test (tools/test_vst3.sh) in a Debian container, from a Mac or any Docker host:
#   tools/test_vst3_docker.sh path/to/vst.json [test_vst3.sh args: --passthrough, --shots <dir>]
# The image (debian:trixie, arm64: gcc, python3, cairo, FreeType and X11 development files, Xvfb) is set up from the recipe
# below on first use and kept under a tag named after the recipe's hash, so a changed recipe builds a new one. This repo, the
# port's folder and the mpc-vst-plugins checkout are mounted at their host paths, and the test runs under xvfb-run, so the
# editor's hidden X11 window is tested too (HOST_X11). The build writes into the port's build/vst3-san as on Linux.
# A --shots folder is created if missing; it must sit inside one of the mounted folders. ASAN_OPTIONS, UBSAN_OPTIONS and
# VST3_SKIN are passed through (VST3_SKIN's folder is mounted read-only). Bash 3.2 (macOS's /bin/bash) is enough.
set -euo pipefail
[ $# -ge 1 ] || { echo "usage: $0 path/to/vst.json [--passthrough] [--shots <dir>]" >&2; exit 2; }
command -v docker >/dev/null || { echo "docker not found" >&2; exit 1; }
HERE="$(cd "$(dirname "$0")/.." && pwd)"   # this repo (mpc-vst-desktop)
MV="$(cd "${MPC_VST_PLUGINS:-$HERE/mpc-vst-plugins}" && pwd)"
[ -f "$MV/tools/gen_vst.py" ] || { echo "mpc-vst-plugins not found at $MV: run git submodule update --init, or set MPC_VST_PLUGINS" >&2; exit 1; }
CFG="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
eval "$(python3 "$MV/tools/gen_vst.py" "$CFG" --shell)"
PORTDIR="$(cd "$ROOT/$PORT" && pwd)"

RECIPE='FROM debian:trixie
RUN apt-get update \
 && apt-get install -y --no-install-recommends gcc g++ libc6-dev binutils python3 pkg-config \
      libcairo2-dev libfreetype-dev libx11-dev xvfb xauth \
 && rm -rf /var/lib/apt/lists/*'
IMAGE="mpc-vst-desktop/test-vst3:$(printf '%s' "$RECIPE" | shasum -a 256 | cut -c1-12)"
if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
  echo "building $IMAGE"
  printf '%s\n' "$RECIPE" | docker build --platform linux/arm64 -t "$IMAGE" -
fi

MOUNTS="$HERE
$PORTDIR
$MV"
inside() {   # is $1 inside one of the mounted folders?
  local m
  while IFS= read -r m; do case "$1/" in "$m"/*) return 0 ;; esac; done <<EOF
$MOUNTS
EOF
  return 1
}
ARGS=()
while [ $# -gt 1 ]; do
  shift
  if [ "$1" = --shots ] && [ $# -gt 1 ]; then
    mkdir -p "$2"
    d="$(cd "$2" && pwd)"
    inside "$d" || { echo "--shots $2 is outside the mounted folders: $(echo $MOUNTS)" >&2; exit 1; }
    ARGS+=("$1" "$d")
    shift
  else
    ARGS+=("$1")
  fi
done
ENVS=(-e HOME=/tmp -e "MPC_VST_PLUGINS=$MV")
[ -z "${ASAN_OPTIONS:-}" ] || ENVS+=(-e "ASAN_OPTIONS=$ASAN_OPTIONS")
[ -z "${UBSAN_OPTIONS:-}" ] || ENVS+=(-e "UBSAN_OPTIONS=$UBSAN_OPTIONS")
VOLS=()
while IFS= read -r m; do VOLS+=(-v "$m:$m"); done <<EOF
$(printf '%s\n' "$MOUNTS" | sort -u)
EOF
if [ -n "${VST3_SKIN:-}" ]; then
  s="$(cd "$VST3_SKIN" && pwd)"
  ENVS+=(-e "VST3_SKIN=$s")
  inside "$s" || VOLS+=(-v "$s:$s:ro")
fi
# --init: xvfb-run waits for a signal from Xvfb, which it never gets as PID 1. The host's user, so what the build writes in
# the port's build/ folder stays the owner's.
exec docker run --rm --init --platform linux/arm64 --user "$(id -u):$(id -g)" "${ENVS[@]}" "${VOLS[@]}" -w "$HERE" "$IMAGE" \
  xvfb-run -a -s '-screen 0 1280x1024x24' "$HERE/tools/test_vst3.sh" "$CFG" ${ARGS[@]+"${ARGS[@]}"}
