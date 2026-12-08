#!/usr/bin/env bash
# Builds the Linux launcher for release: inside an Ubuntu 22.04 container, so the binaries only
# need what the oldest supported distros have (Qt 6.2, glibc 2.34). Needs docker or podman.
#
#   tools/build_linux_release.sh        -> bin/mctde-launcher, bin/mctde-launcher-cli
#
# ./build_linux.sh on its own links against this machine's Qt and glibc. That's fine for running
# here, but a build from a rolling distro (Arch) crashes on older ones with "symbol lookup error:
# undefined symbol ... version Qt_6" (0.7.1 did, on Pop!_OS 24.04's Qt 6.4).
set -euo pipefail
cd "$(dirname "$0")/.."

ENGINE=${CONTAINER_ENGINE:-$(command -v docker || command -v podman || true)}
[[ -n $ENGINE ]] || { echo "Needs docker or podman (or set CONTAINER_ENGINE)." >&2; exit 1; }
IMAGE=mctde-launcher-build:ubuntu22.04

"$ENGINE" build -t "$IMAGE" - <<'DOCKERFILE'
FROM ubuntu:22.04
RUN apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        g++ make qt6-base-dev libgl1-mesa-dev \
 && rm -rf /var/lib/apt/lists/*
DOCKERFILE

# Build as the calling user so bin/ and build/ aren't left owned by root.
USERARGS=(--user "$(id -u):$(id -g)")
[[ $(basename "$ENGINE") == podman ]] && USERARGS=(--userns=keep-id)

rm -rf build bin/mctde-launcher bin/mctde-launcher-cli
"$ENGINE" run --rm "${USERARGS[@]}" -e HOME=/tmp -v "$PWD":/src:z -w /src "$IMAGE" ./build_linux.sh
[[ -x bin/mctde-launcher && -x bin/mctde-launcher-cli ]] || { echo "The Linux build failed." >&2; exit 1; }
tools/check_linux_binary.sh bin/mctde-launcher bin/mctde-launcher-cli
