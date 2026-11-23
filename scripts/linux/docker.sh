#!/bin/bash
# Ubuntu 22.04's build environment in a container (scripts/linux/Dockerfile: the oldest system the game is for), on any
# distribution:
#
#   scripts/linux/docker.sh            deps.sh tools: the Linux build tools made and packed for tools.lock
#   scripts/linux/docker.sh tools      the same (docs/dev/reference/releases.md, "Bumping a tool")
#   scripts/linux/docker.sh shell      a shell in the build environment
#   scripts/linux/docker.sh <command>  any other command, run in the checkout
#
# The checkout is mounted at /src and the build runs as your user, so build-linux/ belongs to you. The deps are kept
# between runs in build-linux/docker-deps, apart from a host build's. DOCKER=podman uses Podman. GH_TOKEN, JOBS,
# LONGSHOT_JOBS and LONGSHOT_VERSION are passed through when set.
set -euo pipefail
cd "$(dirname "$0")/../.."
DOCKER=${DOCKER:-docker}
IMAGE=${LONGSHOT_IMAGE:-longshot-linux-build}

"$DOCKER" build -t "$IMAGE" -f scripts/linux/Dockerfile scripts/linux

case "${1:-}" in
    ""|tools) CMD=(scripts/linux/deps.sh tools) ;;
    shell) CMD=(bash) ;;
    *)     CMD=("$@") ;;
esac

RUN=(run --rm --init -v "$PWD:/src" -w /src)
# (Podman keeps your user with keep-id. Rootless Docker maps the container's root to you, and any other user to a
# subordinate ID that cannot write the checkout. Docker with a root daemon needs your user named)
if "$DOCKER" --version 2>/dev/null | grep -qi podman; then
    RUN+=(--userns=keep-id)
elif "$DOCKER" info --format '{{.SecurityOptions}}' 2>/dev/null | grep -q rootless; then
    :
else
    RUN+=(--user "$(id -u):$(id -g)")
fi
# (SELinux enforcing (Fedora, RHEL): a container reads only files labelled for containers, and the checkout is not, so
# every access to /src is denied. label=disable lifts that for this container alone; a :z mount would relabel the
# checkout on the host for good)
if [ "$(cat /sys/fs/selinux/enforce 2>/dev/null)" = 1 ]; then
    RUN+=(--security-opt label=disable)
fi
[ -t 0 ] && RUN+=(-it)
# (its own deps folder: deps.sh keeps any part already built, and parts built on the host link against the host's
# newer glibc)
mkdir -p build-linux/docker-deps
RUN+=(-e DEPS=/src/build-linux/docker-deps)
for v in GH_TOKEN JOBS LONGSHOT_JOBS LONGSHOT_VERSION; do
    [ -n "${!v:-}" ] && RUN+=(-e "$v")
done

exec "$DOCKER" "${RUN[@]}" "$IMAGE" "${CMD[@]}"
