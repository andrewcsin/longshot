#!/bin/bash
# The CI image's inputs: the files scripts/linux/checks.Dockerfile copies in and scripts/linux/ci_setup.sh reads. The
# image's tag is a hash of them, so a change to any of them is a new image, and an image in the registry is never
# replaced (docs/dev/reference/ci.md, The CI image).
#
#   scripts/linux/ci_image.sh inputs           the files, one a line
#   scripts/linux/ci_image.sh tag              the tag: 16 hex digits of the SHA-256 of every input's path and contents
#   scripts/linux/ci_image.sh context DIR      the inputs copied into DIR, for `docker build DIR` (scripts/linux/checks.sh)
#   scripts/linux/ci_image.sh image SERVER     for ci.yml: image=<the registry's image of this tag> and ready=true when
#                                              SERVER's registry has it (asked anonymously: the organization is public),
#                                              else image=<Ubuntu 24.04 with Node, FALLBACK> and ready=false, and each job
#                                              runs ci_setup.sh first; appended to $GITHUB_OUTPUT when that is set
set -euo pipefail
cd "$(dirname "$0")/../.."
INPUTS=(
  scripts/linux/checks.Dockerfile
  scripts/linux/ci_setup.sh
  scripts/linux/ci_image.sh
  scripts/ci_rust.sh
  scripts/fetch_commit.sh
  mise.toml
  mise.lock
  .pre-commit-config.yaml
)
REPOSITORY=magicbeandev/longshot-ci
FALLBACK=ghcr.io/catthehacker/ubuntu:act-24.04   # (the runners' own image: Ubuntu 24.04, with Node for the actions)
tag() {
  for f in "${INPUTS[@]}"; do
    printf '%s\n' "$f"
    sha256sum < "$f"
  done | sha256sum | cut -c1-16
}
case ${1:-} in
  inputs) printf '%s\n' "${INPUTS[@]}" ;;
  tag) tag ;;
  image)
    server=${2:?usage: ci_image.sh image SERVER}
    host=${server#*://}
    host=${host%%/*}
    tag=$(tag)
    ready=false
    # (the registry's anonymous token, then the manifest's headers: 200 when the tag is there)
    if token=$(curl -fsS --retry 3 --max-time 30 "$server/v2/token?service=container_registry&scope=repository:$REPOSITORY:pull" |
        python3 -I -c 'import json, sys; print(json.load(sys.stdin)["token"])') &&
      curl -fsS --retry 3 --max-time 30 -o /dev/null -I -H "Authorization: Bearer $token" \
        -H 'Accept: application/vnd.oci.image.index.v1+json, application/vnd.oci.image.manifest.v1+json, application/vnd.docker.distribution.manifest.v2+json' \
        "$server/v2/$REPOSITORY/manifests/$tag"; then
      ready=true
    fi
    if [[ $ready == true ]]; then image=$host/$REPOSITORY:$tag; else image=$FALLBACK; fi
    echo "CI image $host/$REPOSITORY:$tag: $([[ $ready == true ]] && echo "in the registry" || echo "not in the registry: each job installs its tools first (ci_setup.sh)")" >&2
    printf 'image=%s\nready=%s\ntag=%s\n' "$image" "$ready" "$tag" | tee -a "${GITHUB_OUTPUT:-/dev/null}"
    ;;
  context)
    dir=${2:?usage: ci_image.sh context DIR}
    for f in "${INPUTS[@]}"; do
      mkdir -p "$dir/$(dirname "$f")"
      cp -p "$f" "$dir/$f"
    done
    ;;
  *) echo "usage: $0 inputs | tag | context DIR | image SERVER" >&2; exit 2 ;;
esac
