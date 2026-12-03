#!/usr/bin/env bash
# Runs the CI builds on a Docker host, as the GitHub workflow does.
# Usage: ci/run-local.sh [linux] [windows]
set -uo pipefail

src="$(cd "$(dirname "$0")/.." && pwd)"
targets=("$@")
[ ${#targets[@]} -eq 0 ] && targets=(linux windows)

failed=()
for target in "${targets[@]}"; do
    case "$target" in
        linux) dockerfile=ci/linux.Dockerfile ;;
        windows) dockerfile=ci/mingw.Dockerfile ;;
        *) echo "unknown target '$target'" >&2; exit 2 ;;
    esac
    image="wtplotter-ci-$target"
    echo "==== $target: building image $image"
    # UBUNTU_MIRROR: optional closer apt mirror for the Linux image
    if ! docker build -t "$image" --build-arg "UBUNTU_MIRROR=${UBUNTU_MIRROR:-}" -f "$src/$dockerfile" "$src/ci"; then
        echo "==== $target: IMAGE FAILED"
        failed+=("$target")
        continue
    fi
    echo "==== $target: building WT Plotter"
    if docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -e "CI_KEEP_GOING=${CI_KEEP_GOING:-0}" \
        -v "$src:/src" -w /src "$image" bash ci/build.sh "$target"; then
        echo "==== $target: OK"
    else
        echo "==== $target: BUILD FAILED"
        failed+=("$target")
    fi
done

if [ ${#failed[@]} -gt 0 ]; then
    echo "==== failed: ${failed[*]}"
    exit 1
fi
echo "==== all targets built"
