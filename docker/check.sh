#!/usr/bin/env bash
# Runs the checks in Docker, the same way locally and in CI (.github/workflows/ci.yml). Needs only Docker.
#
#   docker/check.sh                everything: host, config and the builds for every ESP-IDF version (in parallel)
#   docker/check.sh host           logic checks and the switching test on the PC
#   docker/check.sh config         "esphome config": tests/configs and the examples are accepted, tests/configs/invalid refused
#   docker/check.sh build 5.5.6    firmware of every tests/configs/*.yaml with this ESP-IDF version
#
# The checkout is mounted read-only. Toolchains and build output stay in one named volume per ESP-IDF version (ZCS_CACHE sets
# another volume or an absolute folder), so only the first run is slow.
set -euo pipefail

ESPHOME_IMAGE="${ESPHOME_IMAGE:-ghcr.io/esphome/esphome:2026.12.1}"
GCC_IMAGE="${GCC_IMAGE:-gcc:13}"
IDF_VERSIONS=(5.5.6 6.1.1)

export MSYS_NO_PATHCONV=1  # Git Bash: leave the container paths alone
cd "$(dirname "$0")/.."
SRC="$(pwd -W 2>/dev/null || pwd)"

host() {
  docker run --rm --network none -v "$SRC:/src:ro" -w /src/tests "$GCC_IMAGE" bash -ec '
    I=../components/zero_cross_switch
    g++ -std=gnu++17 -Wall -Wextra -Werror -fsyntax-only -I $I zx_logic_check.cpp
    echo "zx_logic_check: OK"
    # The component is never deleted on a device, so its allocations are no leaks.
    g++ -std=gnu++17 -Wall -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I fakes -I $I \
      switch_check.cpp $I/*.cpp -o /tmp/switch_check
    ASAN_OPTIONS=detect_leaks=0 /tmp/switch_check'
}

config() {
  docker run --rm -v "$SRC:/src:ro" --entrypoint bash "$ESPHOME_IMAGE" -ec '
    cp -r /src/components /src/tests /src/examples /tmp/ && cd /tmp/tests/configs
    ln -s /tmp/components /tmp/tests/components  # "../components" of the examples, seen from tests/examples
    check() {
      local out rc=0 want
      out="$(esphome -s idf_version '"${IDF_VERSIONS[-1]}"' config "$1" 2>&1)" || rc=$?
      case "$1" in
        invalid/*)
          want="$(sed -n "1s/^# expect: //p" "$1")"
          if [ $rc -ne 0 ] && [ -n "$want" ] && grep -qF -- "$want" <<<"$out"; then echo "$1: refused, OK"; return; fi ;;
        *) if [ $rc -eq 0 ]; then echo "$1: accepted, OK"; return; fi ;;
      esac
      echo "$1: FAILED (exit $rc)"; echo "$out" | tail -40; return 1
    }
    pids=()
    for f in *.yaml invalid/*.yaml ../examples/*.yaml ../../examples/generic.yaml; do check "$f" & pids+=($!); done
    failed=0
    for p in "${pids[@]}"; do wait "$p" || failed=1; done
    exit $failed'
}

build() {
  local idf="$1" cache="${ZCS_CACHE:-}"
  if [ -z "$cache" ]; then
    case "$idf" in
      5.*) cache=zcs-esphome-idf5-cache ;;
      *) cache=zcs-esphome-cache ;;
    esac
  fi
  docker run --rm -v "$cache:/root/.cache" -v "$SRC:/src:ro" --entrypoint bash "$ESPHOME_IMAGE" -ec '
    idf="$1"; work="/root/.cache/check-$idf"
    mkdir -p "$work/tests" && cd "$work"
    rm -rf components tests/configs/*.yaml && mkdir -p tests/configs
    cp -r /src/components . && cp /src/tests/configs/*.yaml tests/configs/
    # Always compile the component again: an incremental build would not repeat its warnings.
    find tests/configs/.esphome/build -path "*zero_cross_switch*" -name "*.o*" -delete 2>/dev/null || true
    failed=0
    for f in tests/configs/*.yaml; do
      n="$(basename "$f" .yaml)"; log="$work/$n.log"; start=$SECONDS; rc=0
      esphome -s idf_version "$idf" compile "$f" >"$log" 2>&1 || rc=$?
      if [ $rc -ne 0 ]; then
        echo "IDF $idf, $n: FAILED (exit $rc)"; tail -60 "$log"; failed=1
      elif grep -E "zero_cross_switch/.*warning:" "$log"; then
        echo "IDF $idf, $n: FAILED (compiler warnings)"; failed=1
      else
        echo "IDF $idf, $n: OK ($((SECONDS - start)) s)"
      fi
    done
    exit $failed' _ "$idf"
}

case "${1:-all}" in
  host) host ;;
  config) config ;;
  build) build "${2:?ESP-IDF version missing, e.g. 5.5.6}" ;;
  all)
    pids=()
    host & pids+=($!)
    config & pids+=($!)
    for v in "${IDF_VERSIONS[@]}"; do build "$v" & pids+=($!); done
    failed=0
    for p in "${pids[@]}"; do wait "$p" || failed=1; done
    [ $failed -eq 0 ] && echo "All checks passed" || echo "Some checks FAILED"
    exit $failed ;;
  *) sed -n '2,11s/^# \{0,1\}//p' "$0"; exit 2 ;;
esac
