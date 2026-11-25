# The CI image: every tool .forgejo/workflows/ci.yml's checks use (the game-free checks' compilers, packages, glslang and
# headers; mise.toml's Rust, Node, pre-commit, actionlint and ShellCheck), all installed by scripts/linux/ci_setup.sh, the
# one list. CI's copy is in the forge's registry, git.magicbean.dev/magicbeandev/longshot-ci:<tag>
# (.forgejo/workflows/ci-image.yml; docs/dev/reference/ci.md, The CI image). Locally, scripts/linux/checks.sh builds it
# and runs tests/run_all.py in it (tests/run_all.py --container), on any distribution.
#
# The context is scripts/linux/ci_image.sh's inputs (`ci_image.sh context DIR`), which the tag is a hash of. The image
# holds the tools only: the checkout is mounted at its own path when it runs, with no network.
FROM ubuntu:24.04@sha256:562111b88caa79c71391c0c4d3c2114a7d5c35915c20561fd893cb1e07929e6b

COPY . /opt/longshot-ci/
RUN /opt/longshot-ci/scripts/linux/ci_setup.sh && rm -rf /opt/longshot-ci /root/.cache

# (ci_setup.sh env, the same lines: tests/test_checks_container.py checks them. HOME: a local run is the caller's user,
# whose home is not in the image, and ccache and git want a writable one)
ENV RUSTUP_HOME=/opt/rustup \
    CARGO_HOME=/opt/cargo \
    PRE_COMMIT_HOME=/opt/pre-commit \
    LONGSHOT_VULKAN_HEADERS=/opt/vulkan-headers/include \
    LONGSHOT_SPIRV_HEADERS=/opt/spirv-headers/include \
    PATH=/opt/python/bin:/opt/cargo/bin:/opt/node/bin:/opt/glslang/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
    HOME=/tmp
