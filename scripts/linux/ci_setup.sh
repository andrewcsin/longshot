#!/bin/bash
# CI's tools, installed as root on Ubuntu 24.04: what scripts/linux/checks.Dockerfile's image holds, the image every
# check of .forgejo/workflows/ci.yml runs in (docs/dev/reference/ci.md, The CI image). One list, three users:
#
#   - the Dockerfile runs it (a local `tests/run_all.py --container`, scripts/linux/checks.sh);
#   - ci-image.yml runs it in ubuntu:24.04 and pushes the result to the forge's registry, on main only;
#   - a ci.yml job whose image is not in the registry yet (a pull request that changes this file or another of
#     scripts/linux/ci_image.sh's inputs) runs it on the runner's own Ubuntu 24.04 first: --github-env, which also hands
#     the image's environment (env below) to the job's later steps.
#
#   scripts/linux/ci_setup.sh [--github-env]
#   scripts/linux/ci_setup.sh env            the image's environment, KEY=VALUE a line (the Dockerfile's ENV says the same)
#
# Every download is pinned: the apt packages come from the distribution's signed lists, the rest is checked by its
# SHA-256 (mise.lock's for Node, actionlint and ShellCheck; mise.toml's Rust through scripts/ci_rust.sh's pinned rustup).
# tests/test_checks_container.py checks the pins against mise.toml and mise.lock. No game data is involved.
set -euo pipefail
cd "$(dirname "$0")/../.."

env_lines() {
  cat <<'EOF'
RUSTUP_HOME=/opt/rustup
CARGO_HOME=/opt/cargo
PRE_COMMIT_HOME=/opt/pre-commit
LONGSHOT_VULKAN_HEADERS=/opt/vulkan-headers/include
LONGSHOT_SPIRV_HEADERS=/opt/spirv-headers/include
EOF
}
# (prepended to PATH, in this order)
PATHS=(/opt/python/bin /opt/cargo/bin /opt/node/bin /opt/glslang/bin)

case ${1:-} in
  env) env_lines; echo "PATH=$(IFS=:; echo "${PATHS[*]}"):/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"; exit 0 ;;
  ''|--github-env) ;;
  *) echo "usage: $0 [--github-env | env]" >&2; exit 2 ;;
esac
while IFS= read -r line; do export "${line?}"; done < <(env_lines)
PATH="$(IFS=:; echo "${PATHS[*]}"):$PATH"
export PATH
[[ $(id -u) == 0 ]] || { echo "ci_setup.sh: run it as root (a CI job's container is)" >&2; exit 1; }
start=$SECONDS

# (mise.lock's file and SHA-256 for linux-x64)
lock() {
  python3 -I -c 'import sys, tomllib; t = tomllib.load(open("mise.lock", "rb"))["tools"][sys.argv[1]][-1]["platforms.linux-x64"]; print(t["url"], t["checksum"].removeprefix("sha256:"))' "$1"
}
fetch() {   # url sha256 file
  curl -fsSL --retry 5 --retry-delay 5 --proto '=https' -o "$3" "$1"
  echo "$2  $3" | sha256sum --check --strict --quiet
}

# --- the distribution's packages. g++ clang lld spirv-tools ccache libdav1d-dev with what they recommend (clang's
# sanitizer libraries among it; libclang-rt-18-dev names them, for tests/test_obj_cache_size.py's -fsanitize=address):
# the game-free checks'; llvm for llvm-mc (the a64 decoder's test); cmake and make for the
# SPIR-V fixtures; jq and openssl for scripts/ci_secret.sh; the rest is what a job's steps use
export DEBIAN_FRONTEND=noninteractive
apt-get update -q
apt-get install -y -q g++ clang lld spirv-tools ccache libdav1d-dev libclang-rt-18-dev
apt-get install -y -q --no-install-recommends llvm python3 python3-venv git ca-certificates curl file make cmake \
  pkg-config zip unzip xz-utils zstd procps jq openssl
rm -rf /var/lib/apt/lists/*
command -v llvm-mc > /dev/null || ln -sf "$(find /usr/lib -path '/usr/lib/llvm-*/bin/llvm-mc' | sort -V | tail -1)" /usr/local/bin/llvm-mc

# --- Python 3.12 (Ubuntu's) with the tests' packages and pre-commit (mise.toml's test-deps and [tools])
python3 -m venv /opt/python
/opt/python/bin/pip install -q --no-cache-dir --disable-pip-version-check --no-deps \
  zstandard==0.25.0 pillow==13.0.0 numpy==2.5.4 unicorn==2.1.4
/opt/python/bin/pip install -q --no-cache-dir --disable-pip-version-check pre-commit==4.0.1

# --- glslang 16.6.0: the checked-in shader headers are generated with it (a distribution's older one can lower discard
# differently even for unchanged GLSL)
mkdir -p /opt/glslang
fetch https://github.com/KhronosGroup/glslang/releases/download/16.6.0/glslang-16.6.0-linux-x86_64-release.tar.gz \
  2c34071f56ecf39d16233294d3739cf43f981fd39080f2fd9dccb782101191ce /opt/glslang.tar.gz
tar -xzf /opt/glslang.tar.gz -C /opt/glslang
rm /opt/glslang.tar.gz

# --- the SPIR-V and Vulkan headers (the game-free checks' and the SPIR-V fixtures')
scripts/fetch_commit.sh https://github.com/KhronosGroup/SPIRV-Headers 04f10f650d514df88b76d25e83db360142c7b174 /opt/spirv-headers
scripts/fetch_commit.sh https://github.com/KhronosGroup/Vulkan-Headers 74d8a6cb930c68ef617b202c3ff3c59d919e086b /opt/vulkan-headers

# --- Node (mise.toml's: the website, and the actions' runtime), actionlint and ShellCheck (mise.toml's)
read -r url sha < <(lock node)
fetch "$url" "$sha" /opt/node.tar.gz
mkdir -p /opt/node
tar -xzf /opt/node.tar.gz -C /opt/node --strip-components=1
rm /opt/node.tar.gz
read -r url sha < <(lock github:rhysd/actionlint)
fetch "$url" "$sha" /opt/actionlint.tar.gz
tar -xzf /opt/actionlint.tar.gz -C /usr/local/bin actionlint
rm /opt/actionlint.tar.gz
read -r url sha < <(lock github:koalaman/shellcheck)
fetch "$url" "$sha" /opt/shellcheck.tar.xz
tar -xJf /opt/shellcheck.tar.xz -C /usr/local/bin --strip-components=1 --wildcards '*/shellcheck'
rm /opt/shellcheck.tar.xz

# --- mise.toml's Rust, rustfmt and clippy (scripts/ci_rust.sh: its rustup checked by SHA-256, the toolchain by rustup)
GITHUB_PATH='' BASH_ENV='' scripts/ci_rust.sh rustfmt,clippy

# --- pre-commit's hooks, at the revs .pre-commit-config.yaml pins, fetched now so a lint run downloads none
hooks=$(mktemp -d)
cp .pre-commit-config.yaml "$hooks/"
git -C "$hooks" init -q
(cd "$hooks" && pre-commit install-hooks)
rm -rf "$hooks"

# (a local run is the caller's user: cargo's registry and pre-commit's lock are written under these)
chmod -R a+rwX /opt/cargo /opt/pre-commit
git config --system --add safe.directory '*'

rustc --version; node --version; python3 --version; glslangValidator --version | head -1; actionlint -version | head -1
shellcheck --version | sed -n 2p; clang --version | head -1; llvm-mc --version | sed -n 2p
echo "ci_setup: done in $((SECONDS - start)) s"

if [[ ${1:-} == --github-env ]]; then
  env_lines >> "$GITHUB_ENV"
  for ((i = ${#PATHS[@]} - 1; i >= 0; i--)); do echo "${PATHS[i]}" >> "$GITHUB_PATH"; done
fi
