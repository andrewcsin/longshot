# Releases

How Longshot is versioned, released and delivered to players. A release is made by pushing a tag: CI checks the
number, builds both builders, signs and publishes. There are no release pull requests, no release branches and no
changelog file.

The Longshot Launcher is released the same way from its own repository,
[MagicBeanDev/LongshotLauncher](https://git.magicbean.dev/MagicBeanDev/LongshotLauncher), with its own numbers (from
`v1.0.0`) and the same `release.py`. This page covers Longshot.

`release.py` is Tooling's ([scripts/release.py](https://git.magicbean.dev/MagicBeanDev/Tooling/src/branch/main/scripts/release.py)):
run it from this repository's root as `python -I ../Tooling/scripts/release.py`. CI clones Tooling at the commit
[`.tooling-rev`](../../../.tooling-rev) names, `main`'s for a tag's checks: a change to the release is a Tooling pull
request, then one here that moves `.tooling-rev` to its commit.

## What a release is

One Forgejo release of MagicBeanDev/Longshot: a tag, a page with the notes, and these files.

| File | What it is |
|---|---|
| `LongshotBuilder-<v>-windows-x64.zip` | the Windows builder: the setup as `LongshotBuilder.exe`, the builder and Longshot's sources in `LongshotBuilder\`, the prebuilt third-party objects, `tools.lock`, `VERSION`, `recomplauncher.json` |
| `Longshot-<v>-x86_64.AppImage` | the Linux builder: the builder, its Python, Longshot's sources, the prebuilt third-party objects, `tools.lock`, `recomplauncher.json` |
| `tools.lock` | the build tools the builders download ([tools.lock](#toolslock)) |
| `SHA256SUMS`, `SHA256SUMS.sig` | each file's SHA-256 (`sha256sum` format), and its signature by the release key |

Neither builder carries the game, its build tools or a Vulkan back end: the player's own build compiles the back end
from the sources for their PC. A release's files never change: a fix is the next version. Never put game files, keys,
builds or anything made from a dump in a release ([CONTRIBUTING.md](../../../CONTRIBUTING.md#the-rule-with-no-exceptions)).

Players install with the Longshot Launcher, which follows a channel, checks signatures and updates both the builders
and itself. Longshot's release pages therefore open with links to the launcher of the same channel and tell players
not to download the files below.

## Versions

Longshot follows [Semantic Versioning](https://semver.org/) from `v3.0.0` (earlier numbers are Hookshot's). One
version covers the game, the Vulkan back end, the lift pipeline and the builders: they are built from one commit.

| Channel | Tag | Made by |
|---|---|---|
| `stable` | `vX.Y.Z` | a maintainer's tag on a tested nightly's commit of `main` |
| `nightly` | `nightly-<count>-<8 hex>` | every push to `main` that brings something for the notes |

A nightly's count is the number of commits since the fork (`e2a4d45`, "Rename the project to Longshot"). A build from a
checkout is named by `git describe --tags --always --dirty` (or `unknown`), an AppImage built from a checkout by
`git describe --tags --long` (or `dev`). Neither is on a channel, and neither is ever offered as an update.

### The number a tag must have

Pull requests are squash-merged with Conventional Commit titles, so the commits on `main` say what changed.
`release.py check-tag` (CI's first step) refuses a tag lower than they call for:

| Since the last stable, a title with | The next version is at least |
|---|---|
| `!` after the type or scope, or a `BREAKING CHANGE:` footer | the next major: `v4.0.0` after `v3.2.1` |
| `feat` | the next minor: `v3.3.0` |
| `fix`, `perf` or any other type | the next patch: `v3.2.2` |

It also refuses a tag that isn't `vX.Y.Z`, isn't on `main`, or isn't above every release there is. An old release
candidate tag (`vX.Y.Z-rc.N`) is on no channel.

### What the version protects

The public surface is the command line of `nx2/make_game.py` and the builders, the `RX_` and `HOS_` switches,
`longshot_options.ini`, the files a build writes into a game folder (`longshot_env.txt`, `language.txt`,
`longshot_version.txt`), saves, the release files' names, `SHA256SUMS`, `tools.lock`, `recomplauncher.json` and the
format of `longshot_log.txt`. C sources and internal headers are not an API.

### Where the version shows

| Place | Comes from |
|---|---|
| `longshot_log.txt`'s first line and the Insert menu | `nx2/version.py`: `LONGSHOT_VERSION`, then a `VERSION` or `version.txt` file, then `git describe --tags --always --dirty --match "v[0-9]*"`, else `unknown` |
| the builders and their files | the release workflow's version name (`VERSION` in the zip and the AppImage) |
| `longshot_version.txt` in a game folder | the `VERSION` file, written by `nx2/make_game.py` |

`nx2/version.py` also appends a fingerprint of the sources, `(source 1a2b3c4d)`, which tells two builds of one version
apart.

## The release workflow

`.forgejo/workflows/release.yml` runs on every push to `main` and every `v*` tag:

| Job | What it does | Run by |
|---|---|---|
| The version | checks `tools.lock` has every tool each builder needs, then names the version: a tag is checked; a push gets the nightly name, after waiting for more merges and only when it brings something for the notes; a tag of a commit released already names that release | `tools.py check --require`, `release.py check-tag`, `released-as`, `nightly-age`, `nightly-news`, `nightly-name` |
| Linux builder | builds the AppImage in Ubuntu 22.04 (glibc 2.35), compiles the Vulkan back end to check it (with and without AMD FSR 4), and starts a player's build from the image | `build-linux.yml`: `scripts/linux/deps.sh`, `scripts/linux/appimage.sh`, `scripts/linux/check_player_build.sh` |
| Windows builder | cross-builds the setup, the builder (`dotnet publish -r win-x64`) and the zip on Linux with llvm-mingw's Linux build, signs the setup, the apphost and `LongshotBuilder.dll` when a certificate is configured ([Authenticode](#windows-authenticode-optional)), checks them as Windows files, starts them under Wine, checks the `cpm` package's dav1d under Wine, and compiles the Vulkan back end to check it | `build-windows.yml`: `scripts/authenticode.py`, `scripts/builder_package.py`, `scripts/check_windows_files.py` |
| Sign and publish | writes and signs `SHA256SUMS`, checks the signature with the key the launcher trusts, writes the notes, uploads everything to a draft and publishes it; a nightly also deletes the nightlies past the newest 5 | `release.py sums`, `sign`, `verify`, `notes`, `publish`, `prune` |

- **Drafts make a release appear at once.** Until the last step no launcher sees it; a failed run leaves a draft, which
  a re-run of the same tag reuses.
- **A commit released already is rebuilt but not rechecked.** Every file carries its version, so a tag always builds
  again. When the commit's nightly is still published (the newest 5 are kept), `release.py released-as` checks its
  signed `SHA256SUMS`, and the build checks that ship no file are skipped.
- **Every job runs on Linux.** The Windows files are cross-built; what only Windows can check is a
  [Windows tester's](#windows-tester).

## Making a release

You need maintainer rights to push tags, the remote `forge` (set up by Tooling's `forge.py login`), and the full
history (`git fetch --unshallow --tags` in a shallow clone). Agents: the
[release skill](https://git.magicbean.dev/MagicBeanDev/Tooling/src/branch/main/skills/release/SKILL.md)
(`/magicbean:release stable`) does these steps and writes the page's "What's new".

```sh
export GIT_CLIFF=$(python -I ../Tooling/scripts/release.py git-cliff "$(python -I scripts/dev.py paths tools)/git-cliff")   # the pinned git-cliff
python -I ../Tooling/scripts/release.py next       # the number the commits call for, the next stable's tag, its notes
python -I ../Tooling/scripts/release.py channels   # what each channel offers now
```

### A nightly

Nothing to do. A merge to `main` makes one, about 5 minutes after the last of several merges in a row (at least once
an hour while merges keep coming). A push whose commits since the last nightly are only `ci:` or `chore:` makes none
(`release.py nightly-news`). If a nightly fails, read the failed step on the run (*Actions* > *Release*): fix code in a
pull request, or *Re-run* for a runner or network failure. Players keep the last good nightly meanwhile.

### A stable

A stable is a tag on a commit of `main` that testers played: normally a nightly's commit (the nightly channel is where
the next version is tried). There are no release candidates.

1. **Before a minor's stable**, if the renderer changed much, record the renderer's play profile again and merge it
   first, so the nightly testers play has it ([recording it](../developing.md#record-the-renderers-play-profile)). An
   old profile still builds.
2. **Preview** on an up-to-date `main`: `release.py next`. Read the notes: a wrong title is a wrong line, and the commit
   on `main` keeps the title it was merged with.
3. **Get it tested:** testers on the nightly channel, and a [Windows tester](#windows-tester) on the nightly to be
   tagged.
4. **Tag** the tested nightly's commit (`nightly-<count>-<commit>` names it; jj doesn't push tags, so tag with git in
   the colocated clone):

   ```sh
   git tag -a v3.1.0 -m "Longshot v3.1.0" nightly-412-1a2b3c4d^{}
   python -I ../Tooling/scripts/release.py check-tag v3.1.0   # optional: the same check CI runs
   git push forge v3.1.0
   ```

   Or in the web UI: *Releases* > *New release*, type the tag, target the commit, **Create tag** only. Never *Publish
   release* or *Save draft*: CI makes the release, and one made by hand has no files.
5. **Check it:** the run is green; the page has every file, `SHA256SUMS` and `SHA256SUMS.sig`; `release.py channels`
   shows the tag on `stable`; downloaded files pass `release.py verify SHA256SUMS --files <folder>`; a launcher on the
   stable channel offers it.

CI rebuilds it from that commit and publishes it on `stable`. Its notes cover everything since the previous stable.
Tagging a later commit works, but then it isn't what testers tried.

### A hotfix

Fix it on `main` in a `fix:` pull request. `release.py next` gives the patch (or the minor if a `feat` merged since).
Let its nightly be played quickly (on Windows too), then tag the stable on its commit; in an emergency, tag it
without waiting. Releases come only from `main`: revert anything on `main` not ready to ship, in a pull request, first.

### Pulling a bad release

1. On its release page, **Edit** and tick *This is a draft*, or **Delete** it. Its channel falls back to the version
   before at once.
2. Launchers that installed it keep it (they never downgrade by themselves). Tell players in an issue and the chat to
   build the previous version, or for the launcher, run `--rollback`.
3. Release the fix as the next number. Never move or reuse a tag: launchers that installed it wouldn't see the fixed
   files as an update.

### When CI refuses a tag

The *version* job says why, and nothing was built. Delete the tag (`git push forge :refs/tags/<tag>` and
`git tag -d <tag>`, or *Tags* in the web UI), then:

| The error says | Do |
|---|---|
| `is not vX.Y.Z` | a typo, or a number below `v3`: tag the right name |
| `is not on main` | tag a commit of `forge/main` |
| `is not above every release there is` | the number is taken or lower: `release.py next` gives the next one |
| `is lower than the commits since vX call for: at least vY` | a `feat` or breaking change came in: tag `vY` |
| `no tag ... here` | the tag isn't in this clone: `git fetch --tags`, or make the tag before checking it |

### Windows tester

CI only shows that the Windows files load. Before each stable, someone on Windows 10 or 11 tests the nightly to be
tagged:

- **Build and play:** with the launcher, build that nightly from their own copy and play to the title screen. Then unzip the
  builder and run `LongshotBuilder.exe --cli --prepare --game <your copy>` (as RecompLauncher does). Started by a
  double-click, the setup and `LongshotBuilder\LongshotBuilder.exe` each show only a message pointing to the launcher.
- **Note what Windows says:** with Authenticode unconfigured the files are unsigned, so record what SmartScreen and the
  antivirus do with the zip and the setup. If signing is configured, also check the intended publisher and the timestamp
  ([Windows Authenticode](#windows-authenticode-optional)). An on-demand scan and a browser download are different
  checks; neither promises future reputation.
- **Run the Windows-only checks:** `python -I -B tests/run_all.py --strict` on Windows' Python (the checks Linux skips
  name why in their `RUN_ALL_SKIP`), and from a Visual Studio 2022 developer prompt
  `cl /nologo /std:c++17 /W4 /WX /EHsc gpu\vk\tests\present_rect_test.cpp && present_rect_test.exe` and
  `python -I -B tests/test_invalidate_vcore.py --cxx cl`.

A failure is an issue and blocks the stable.

## Release notes

git-cliff writes them at release time from the commit titles since the previous tag, with [cliff.toml](../../../cliff.toml)
(`release.py notes`). Headings: Features, Fixes, Performance, Reverted, Documentation, Code, Build, Tests; `ci` and
`chore` are left out. A stable's notes cover everything since the previous stable. A nightly after the first lists what
is new since the nightly before, then *Earlier changes*, everything since the last stable. The notes go on the release
page only.

## Signing

CI signs `SHA256SUMS` with the release key (ECDSA P-256, the organization secret `RELEASE_SIGNING_KEY`), then checks
the signature against the public keys the launcher trusts (Longshot's [release_keys.json](../../../scripts/release_keys.json),
the launcher's `Core/ReleaseTrust.cs`): a key the launcher doesn't trust stops the release in CI. The launcher checks
the signature, then each file it downloads against `SHA256SUMS`, then each tool against `tools.lock`.
`LONGSHOT_LAUNCHER_TRUST=<public .pem>` makes a launcher trust one more key, for trying a test release.

Uploads go through `RELEASE_UPLOAD_API` (an organization variable, passed to `release.py` as `FORGEJO_UPLOAD_API`): the
API without Cloudflare in front, which cuts uploads at 100 MB. Releases are made with the job's own token; no other
secret is needed.

### Rotating the key

When it may have leaked, or on a schedule:

1. `python -I ../Tooling/scripts/release.py keygen <safe folder>` makes `release.pem` and `release.pub.pem` and prints the lines.
2. **The launcher first:** add the new key beside the old one in `Core/ReleaseTrust.cs` and `scripts/release_keys.json`,
   and release the launcher **signed with the old key**.
3. **Then switch,** once most players have that launcher: replace `RELEASE_SIGNING_KEY` with the new `release.pem`,
   remove the old key from both files, and release the launcher with the new key.

Older launchers then refuse new releases and the player downloads the launcher by hand. If the old key leaked, do
steps 2 and 3 at once and tell players.

### Windows Authenticode (optional)

The release signature above and Windows code signing solve different problems:

| Signature | What checks it | What it proves |
|---|---|---|
| `SHA256SUMS.sig`, the release key | the launcher, or `release.py verify` | the release files match the checksums that key approved; the checked `tools.lock` in turn pins the downloaded tools |
| Authenticode, embedded in an executable | Windows | the executable is unchanged in the areas Authenticode covers, and its signer chains to a trusted publisher certificate |

Neither proves that the build used the named source, or that the program is harmless. The release key is **not** a
Windows publisher certificate.

Authenticode can replace an **unknown publisher** with a verified publisher name. It does **not** promise acceptance by
SmartScreen, Smart App Control, Defender or another antivirus: Microsoft distinguishes file-hash reputation from
publisher reputation, new signed programs can still warn, and EV certificates no longer bypass SmartScreen
([Microsoft's guidance](https://learn.microsoft.com/en-us/windows/apps/package-and-deploy/smartscreen-reputation)).
Signing the distributed tools does not sign the game and renderer a player's build compiles (`bin\longshot.exe`,
`bin\longshot_vk.dll`). The packaged builder also copies the already signed setup, unchanged, to a game folder's top-level
`longshot.exe` as its small launch wrapper; that is not the compiled game. Smart App Control can block locally built
unsigned programs too: a separate limit, not a reason to turn security features off.

**Signing is optional and off until a certificate is configured.** Without `AUTHENTICODE_CERTIFICATE_PEM` the job logs
exactly `not signed: no certificate configured`, downloads no signer and packages unsigned, as before. Once a channel is
promised to be code-signed, a missing certificate must become fatal; this does not choose that policy.

#### Coverage and order

`build-windows.yml` builds and optionally signs on **Linux**: a pinned `osslsigncode` and a PKCS#11 token or service key
sign the project's own files, not every `.exe` or `.dll`:

| Distributed Windows file | Where it comes from | Signing |
|---|---|---|
| `LongshotBuilder.exe` at the zip's top | the `LongshotBuilder-Setup.exe` step compiles `builder/setup/setup.c`; `builder_package.py zip` copies it under this name | signs the setup before the copy |
| `LongshotBuilder/LongshotBuilder-Setup.exe` | `builder_package.py package` copies the same setup; `make_game.py` later copies it unchanged as the game folder's launch wrapper | the same signed bytes |
| `LongshotBuilder/LongshotBuilder.exe` | the *Longshot Builder* step's `dotnet publish` of the command-line .NET project | signs its final apphost |
| `LongshotBuilder/LongshotBuilder.dll` | the same `dotnet publish`: the builder's own code, which the apphost loads (`PublishSingleFile` is false) | signs it in the same call |
| the .NET runtime files in the publish folder; the executables in `tools.lock`'s archives | Microsoft and the upstream tools | untouched, and not presented as Longshot's code |
| `LongshotLauncher-<v>-windows-x64-setup.exe` and `LongshotLauncher.exe` | the launcher repository's `release.yml` | not changed by this step; needs its own integration |

Signing happens **after** compilation and `dotnet publish`, **before** the package folder and zip are made. Every signed
file must verify before any original is replaced or packaging starts. The package, the signatures and the zip checks run
for each release, including a tag whose `checked` input skips only the separate non-shipping build checks; a superseded
nightly with an empty release tag skips signing configuration and every build job. `release.yml` hashes the finished zip
and signs `SHA256SUMS` afterwards. Never change an executable after signing it, or sign a release file after its checksums.

Signing is in the Forgejo release flow only. CircleCI's `windows-builder` and `release-windows` jobs
(`.circleci/shared.yml`) build the same zip with no signing step, so a release published from CircleCI after the
[cutover](ci.md#circleci) ships unsigned zips until the same steps are placed there.

#### Setup

1. **Provision the signing runner.** An OpenSSL 3 PKCS#11 provider and the chosen token or service's PKCS#11 module,
   reviewed and version-pinned, with access to the non-exportable private key, on a **release-only Linux** runner labelled
   `linux-signing` and otherwise equipped like a `release` runner ([runners](ci.md#runners)). The package is built and
   signed on that runner in one job (a [known limitation](#known-limitation-and-what-is-open)). No provider SDK is
   downloaded or licensed by the workflow. Choose a token or service with a compatible Linux PKCS#11 interface, not an
   exportable private-key PFX; a service without one (Azure Artifact Signing, SignPath) needs a different integration.
2. **Variables** (repository Actions variables): `AUTHENTICODE_PKCS11_PROVIDER` and `AUTHENTICODE_PKCS11_MODULE`, the
   libraries' absolute paths on that runner, and `AUTHENTICODE_ROOT_PEM`, the issuing CA's public code-signing root (PEM,
   its intermediates may follow; see [Trust](#trust)). Install the libraries at paths only the signing runner has (for
   example under `/opt/longshot-signing/`), not at a distribution package's path such as p11-kit's: the *Signing runner*
   step tests only that both files exist, so a path an ordinary runner also has would pass there, and the PIN would reach
   that module.
3. **Secrets:** `AUTHENTICODE_CERTIFICATE_PEM` (the public code-signing leaf first, then the intermediates),
   `AUTHENTICODE_KEY_URI` (a `pkcs11:` key selector without credentials) and, if needed, `AUTHENTICODE_TOKEN_PIN`. The
   PIN goes to the signer on stdin, never in arguments or logs. Private PEM or PFX keys are not accepted. The public
   certificate's SHA-256 fingerprint pins the expected leaf.
4. **Keep PR jobs away from the identity.** **A runner label is not an access control:** runner admission and the
   service's authorization must independently deny untrusted workloads, even when a PR asks for the label. Prove it with
   a harmless canary before provisioning a real identity. The canary also settles whether Forgejo evaluates `inputs.*` in
   a called workflow's `runs-on` (the `package` job picks `linux-signing` that way). If it doesn't, the job lands on a
   `release` runner, and the *Signing runner* step (`authenticode.py runner`, no secret in it) stops it with
   `not on the signing runner` before the step that holds the PIN. On `linux-signing` a canary run with a dummy
   certificate and provider paths prints `signing runner: the PKCS#11 provider and module are present`. That step keeps
   the PIN from being *used* elsewhere; it cannot stop the runner that took the job from *receiving* the secrets, so the
   token or service's own authorization must be bound to the signing machine.
5. **Release as usual.** `release.yml` passes the three named secrets to the Windows workflow, not `secrets: inherit`,
   and its guards and the Python decision require the build ref to equal the triggering commit. Pull requests,
   `pull_request_target`, fork pushes, other branches and manual build runs never sign. Forgejo 17 accepts only `inputs`
   and `outputs` under `on.workflow_call`: a `secrets` declaration there stops the workflow from being parsed, even for
   an event it wouldn't run on, so keep the named mapping in `release.yml`'s `windows` job
   ([Forgejo's reference](https://forgejo.org/docs/v17.0/user/actions/reference/#jobsjob_idsecrets)).

`scripts/authenticode.py` pins **osslsigncode 2.15** (its Linux x86-64 archive's size and SHA-256, in the same tuple
convention as `builder_package.py`'s `LINUX_LLVM_MINGW`) and unpacks it anew from the checked archive each run. It is a
release-only tool, not in players' `tools.lock`. Upstream's
[release](https://github.com/mtrojnar/osslsigncode/releases/tag/2.15) and
[PKCS#11 usage](https://github.com/mtrojnar/osslsigncode/blob/2.15/README.md#using-the-pkcs11-provider-with-osslsigncode-openssl-3x-only)
describe the tool and the provider interface.

The sign command requests SHA-256 and an **RFC 3161** timestamp from `https://timestamp.digicert.com`, then, if that
fails, `http://timestamp.sectigo.com` (`TIMESTAMPS` in `scripts/authenticode.py`; osslsigncode tries each `-ts` in turn).
A timestamp is signed by its authority, so plain HTTP is enough. When every server is down the signing fails and nothing
is published.

**What the fallback survives.** A first server that **fails fast** is skipped: in tests a refused connection, an HTTP
error, a reply that is no timestamp and a closed connection each moved on to a stand-in second server at once. One that
accepts the connection and never answers is not survived: `run_tool` ends the call after 120 seconds, before the second
server is tried, and the job fails (an address nothing answers behaves the same way). A first server that refuses only
after a wait costs that wait on every file: about 8 seconds each where `https://timestamp.digicert.com` refused after
that long (one PC; the signing runner's route is not measured).

**What the verify needs.** The verify checks the embedded digest, the selected leaf fingerprint, the signer chain and the
timestamp chain, and requires a verified timestamp result, not merely an exit of zero (an untimestamped signature can
otherwise verify). Neither trust nor revocation checks are disabled: the timestamp check downloads the authority's CRL
over plain HTTP and fails when it cannot (`crl3.digicert.com` and `crl.sectigo.com` were the hosts seen; with no network
at all every verify failed after about 5 seconds). The signing runner therefore needs outbound HTTP, not only HTTPS, to
the CRL host of whichever authority stamped the files, for the verify after each signature and again for
`check_windows_files.py --authenticode`; without it the job fails closed. Child output is captured and errors are fixed
messages, since provider diagnostics can contain credentials.

#### Trust

The signer chain is checked against `AUTHENTICODE_ROOT_PEM`, which maintainers set to the issuing CA's public
code-signing root (for example Sectigo Public Code Signing Root R46, GlobalSign Code Signing Root R45, an SSL.com
code-signing root, or Microsoft Identity Verification Root for Artifact Signing). Take it from the CA's own repository,
compare its fingerprint with the one the CA publishes, and replace the variable when the CA changes.

- **Set:** the supplied public certificates are used, and the log names the first one's SHA-256 fingerprint. A non-empty
  value that is malformed, or holds private-key material, stops the job; there is no fallback.
- **Unset or blank:** the runner's `/etc/ssl/certs/ca-certificates.crt`, and the log says so. That bundle holds
  Mozilla's TLS roots only, so a certificate chaining to a code-signing-only root fails there (safely); DigiCert Trusted
  Root G4 is one that would pass.
- **Timestamps** are always checked against the system bundle, and so is the timestamp servers' HTTPS. DigiCert's token
  chain ends at DigiCert Trusted Root G4, which that bundle holds. Sectigo's carries *Sectigo Public Time Stamping Root
  R46* cross-signed by *USERTrust RSA Certification Authority*, a Mozilla TLS root, so its chain ends in the bundle too:
  on a developer PC a token from `http://timestamp.sectigo.com` passed `openssl ts -verify` against a Mozilla-derived
  bundle (2026-11-17), and every file Sectigo stamped passed `osslsigncode verify` with the system bundle as
  `-TSA-CAfile`, the call this job makes (27 of 27 files, 36 of 36 zip paths, on 2026-11-18). Neither ran on the
  runner, whose bundle has not been read, so a real signing run with the DigiCert server blocked is still the proof the
  fallback works there.

Linux and OpenSSL trust is **not** Windows trust or SmartScreen reputation: a CA accepted on one need not be accepted on
the other. Check the chosen certificate and timestamp on a clean Windows PC before enabling signed releases. Removing a
configured certificate secret restores unsigned output; don't use that as an unannounced workaround once players have
been promised signed releases.

#### Checking the package

The existing PE, resource and runtime checks and the Wine starts are unchanged. For a signed release
`python -I scripts/check_windows_files.py --authenticode --signer-cache <folder> <zip>` also verifies the four signed
paths in the finished zip (the setup's two copies, the apphost and `LongshotBuilder.dll`) against the same trust, before
the artifact upload and the checksums. It receives only the public certificate and root, never the PIN or the key
selector. A missing or duplicate path, the wrong signer, changed code, invalid trust or a timestamp failure stops the
release.

`python -I -B tests/test_authenticode.py` checks the decisions and commands without a signer. The explicit
`python -I -B tests/authenticode_standin.py --osslsigncode <path>` needs Python 3.12+, OpenSSL 3, clang, lld-link and
osslsigncode 2.15 for the host OS (Linux or WSL). It downloads nothing and runs the **production sign, verify and archive
check** with temporary software keys, explicitly trusted self-signed certificates and a loopback RFC 3161 server, and
rejects altered code, a wrong leaf, a missing timestamp and a tampered zip. It is a **stand-in**: not proof of PKCS#11
credentials, hardware or cloud custody, public publisher trust, Windows acceptance or the live timestamp service.

`--out <new or empty folder>` keeps fixtures for Windows' own signature tools: `unsigned-standin.exe`,
`signed-setup-standin.exe`, `signed-apphost-standin.exe`, `signed-library-standin.dll` (the same authored PE under the
library's name), `standin-package.zip` (the four signed paths as in a release, the verified positive fixture), `signer.pem`,
`timestamp.pem` and `SHA256SUMS`. No key is exported. They are **tiny authored stand-ins, not working Builder binaries**,
with self-signed, test-only, short-lived certificates that Windows should not trust: never install them as roots or turn
off Defender. They serve a signature and structure check, not the browser-download reputation test, which needs the real
release files. `python -I -B tests/test_authenticode_standin.py` checks the export's allowlist, hashes and overwrite
refusal without a compiler, signer or timestamp server.

#### Certificate and ownership decisions

For public downloads the team needs a code-signing certificate accepted by Windows' trust chain, not the release key and
not a self-signed test certificate. Organization-validated (**OV**) and extended-validation (**EV**) certificates both
supply publisher identity; EV adds stricter identity checks but does not buy an immediate SmartScreen bypass. The
[CA/Browser Forum requirements, sections 6.2.7.4.1 to 6.2.7.4.2](https://cabforum.org/working-groups/code-signing/requirements/)
require suitable hardware protection for subscriber keys (non-EV certificates too since June 2023): an approved token, an
HSM or a cloud signing service, depending on the CA. A downloadable exportable PFX is not the normal plan for a newly
issued public certificate. Confirm the CA's hardware, provider and automated-signing terms before buying anything.

**Estimates, not quotes (November 2026):**

| Option | Estimated cost | Decision still needed |
|---|---|---|
| OV from a commercial CA | USD 150 to 300 a year | an eligible legal identity; token or cloud costs may be extra |
| EV from a commercial CA | USD 400 a year and up | whether its extra identity validation is needed for a reason other than SmartScreen |
| Azure Artifact Signing | about USD 9.99 a month | identity and region eligibility, account ownership, a service-specific integration |
| SignPath Foundation | free if accepted | acceptance for Longshot and Forgejo, build provenance and manual approvals; the publisher would be SignPath Foundation |
| Stay unsigned for now | no certificate charge | keep the warning and trust limits explicit; no promise of a verified Windows publisher |

The paid estimates are from [Microsoft's signing comparison](https://learn.microsoft.com/en-us/windows/apps/package-and-deploy/code-signing-options).
Prices, taxes and service limits change. That comparison and Microsoft's
[Artifact Signing prerequisites](https://learn.microsoft.com/en-us/azure/artifact-signing/quickstart#prerequisites)
list different organization regions: check the current eligibility with Microsoft (individuals are listed as USA or Canada
in both). [SignPath's conditions](https://signpath.org/terms.html) require a code-signing policy, named author, reviewer
and approver roles, MFA, privacy and uninstall provisions and verifiable builds with manual approval; no acceptance for
Longshot is asserted here.

Maintainers choose the legal publisher, pay or apply, name the certificate holder and a backup custodian, and decide who
approves releases and handles renewals and revocations. Prefer project-controlled accounts and least-privilege signing
access with MFA and an audit trail; nominate no individual without consent. The setup's fixed `1.0.0` resources and
missing `ProductVersion` and copyright strings still need release-versioned metadata and an agreed legal identity.

**Rotation:** before expiry, get the replacement through the CA or service, provision its protected key, and try a
release on a clean Windows PC, confirming the subject, chain, timestamp and both setup copies. Replace the public
certificate chain and PKCS#11 selector secrets (and the provider's authorization if needed), publish the new expected
publisher details, then retire the old signing access. Don't rewrite published files or checksums. A valid timestamp can
keep a signature valid after ordinary certificate expiry; revocation and policy changes are different, and reputation
continuity is not guaranteed. For a suspected compromise, stop signing and publishing, revoke with the CA, replace the
credentials and tell players which releases are affected. This does **not** rotate `RELEASE_SIGNING_KEY`
([that is separate](#rotating-the-key)).

Players can read **Properties > Digital Signatures > Details**, or run
`Get-AuthenticodeSignature -LiteralPath .\LongshotBuilder.exe` in PowerShell
([what it reports](https://learn.microsoft.com/en-us/powershell/module/microsoft.powershell.security/get-authenticodesignature)),
and compare the subject with the project's published policy: a `Valid` signature alone doesn't identify the intended
project. Missing signatures are expected while this step is unconfigured. A wrong malware detection is reported through
[Microsoft's submission portal](https://www.microsoft.com/en-us/wdsi/filesubmission), not by switching off protection.

#### Known limitation and what is open

Before signing is turned on for players:

- **Signing and building share one job.** Signing runs in `build-windows.yml`'s `package` job, the job that also ran
  `dotnet publish` (NuGet restore and MSBuild targets from packages), `apt-get install` and, after signing, Wine, so
  build-time code shares a runner and a job with the token. `dotnet publish --disable-build-servers` keeps MSBuild and
  compiler servers from outliving the build; it does not isolate the key. The follow-up is a signing job of its own: the
  build job uploads the unsigned setup and publish folder with their SHA-256 values; the only job on `linux-signing`,
  with the secrets and the same guards, downloads them, checks the hashes, signs, verifies and uploads; a packaging job
  makes the package and zip from the signed files, so `SHA256SUMS` still covers signed bytes. It is not implemented: it
  moves the self-contained publish folder through two more artifact transfers and needs Forgejo's handling of a skipped
  signing job in `needs` checked in a real run.
- **The runner check proves file presence only.** A provider or module path an ordinary runner also has would pass it. Use
  paths unique to the signing runner and confirm the routing with the canary.
- **The verify needs outbound HTTP** to the CRL hosts (*What the verify needs*, above): the runner's network is untested.
- **CircleCI's release does not sign** ([Coverage and order](#coverage-and-order)).
- **Never tested here:** a real PKCS#11 provider's time per sign call (three a release; expected to be the largest single
  cost), live runner selection, the Sectigo fallback and the CRL download from the runner, and Windows' verdict on the
  setup, the apphost and the managed DLL in a browser download, Defender and SmartScreen.

## tools.lock

The builders' build tools aren't in the release. [tools.lock](../../../tools.lock) names each one: name, version, system
(`windows-x64` or `linux-x64`), SHA-256, size, where it goes in the install, the folder in the archive, and its URLs.

| System | Tools |
|---|---|
| Windows | `llvm-mingw` (clang, lld, the LLVM tools), `python` (with the prompt packages), `cpm` (FFmpeg, Vulkan and SPIR-V headers, VMA, dav1d), `third-party` (prebuilt `third_party` files) |
| Linux | `emsdk` (LLVM's clang and lld), `sysroot` (glibc 2.35), `ffmpeg` (with dav1d), `sdl2`, `cpm` (Vulkan, SPIR-V and VMA headers) |

The Windows setup, the AppImage's first start and the launcher download each tool from the first URL that answers,
check its size and SHA-256, and unpack it; a tool another installed version has is reused. The first URLs are
Longshot's copy, a file of an organization generic package `<name>-<system>` (from `git-cdn.magicbean.dev`, then
`git.magicbean.dev`); upstream is the fallback. A package version's files never change and are never pruned.
`release.yml` refuses a `tools.lock` that lacks a tool or whose package files are missing (`tools.py check --require`).

### Bumping a tool

A bump is a pull request that changes the tool's line (`build(windows): llvm-mingw 20261201`). Uploads take your own
token as `RELEASE_TOKEN`; one over 100 MB needs `FORGEJO_UPLOAD_API` set to the address without Cloudflare.

- **An upstream archive** (llvm-mingw): edit the line's version, `sha256`, size, prefix and upstream URL, then
  `tools.py mirror <name>` uploads the copy and makes it the first URL. For llvm-mingw, also update
  `LINUX_LLVM_MINGW` in `scripts/builder_package.py` to the same release's Linux build, which CI cross-builds with
  (`tests/test_windows_on_linux.py` checks they match).
- **An archive Longshot makes** (Windows `python`, `cpm`, `third-party`): `tools.py assemble python --requirements
  nx2/prompt_requirements.txt --out <zip>`, `assemble cpm --add <CPM folder> --out <zip>` or `assemble third-party --from
  <archive with tools/third_party> --out <zip>`, then `tools.py add <name> <version> <zip> --dest <folder> --prefix <folder>`. Check nothing made from the game is in it.
- **A Linux tool:** change its version and `sha256` pin in `scripts/linux/deps.sh`, run `scripts/linux/docker.sh tools`
  (it builds and packs each into `build-linux/docker-deps/tools/` and writes the `tools.py add` lines to
  `tools/add.sh`), run the lines for the tools you changed, then `scripts/linux/docker.sh` to build the AppImage with
  them.

Finish with `tools.py check --require`. The next release uses the new line; installed versions keep theirs. Play
profiles are not tools: they are committed in `assets/profiles/`.

RenHDrum isn't a tool either. The release builds `renhdrum.dll` and `renhdrum.so` from `third_party/renhdrum`
(`scripts/renhdrum.py build` in `build-windows.yml` and `build-linux.yml`, with a pinned Rust) and ships them in the
builders, where a player's build finds them. A newer RenHDrum: its `PROVENANCE.md` says how. A newer Rust:
`RUST_VERSION` and the parts' SHA-256 in `scripts/renhdrum.py`.

## Update channels

The launcher reads the channels from the repository's list of published releases, by the same rules as
`release.py channels`:

| Channel | Offers |
|---|---|
| `stable` | the newest published `vX.Y.Z` |
| `nightly` | the newest published `nightly-*`, by its count |

A draft is on no channel, and so is an old `vX.Y.Z-rc.N`. Each build in the launcher follows its own channel, and the
launcher updates itself from a channel of its own (*Settings*). It never moves a build or itself to a lower version;
going down is the player's choice. The builders and the game don't look for updates themselves. How the launcher installs builders and updates itself is
documented in [LongshotLauncher](https://git.magicbean.dev/MagicBeanDev/LongshotLauncher).

**Download links.** `https://longshot.magicbean.dev/download` (served by `website/worker/index.ts`) points to the newest
launcher: `/download/launcher/<os>` for the best channel there is (stable, else nightly),
`/download/launcher/<channel>` for a channel's release page, `/download/launcher/<channel>/<os>` for its file.
`<channel>` is `stable` or `nightly` (an old `rc` link goes to `stable`); `<os>` is `windows`, `windows-portable` or
`linux`. There are no links to the builder files: only the launcher downloads them.

**RecompLauncher** can also run both builders through their `recomplauncher.json`
([recomplauncher.json](../../../recomplauncher.json), `tests/test_recomplauncher_json.py`): `--cli --prepare --game
<copy>`, then `--play`.

## One-time setup

What a repository needs before its first release (the organization's secret is shared by Longshot and the launcher):

1. **The key.** On a PC you trust, `python -I ../Tooling/scripts/release.py keygen <safe folder>`. Put the printed line in the
   launcher's `Core/ReleaseTrust.cs` and in [`scripts/release_keys.json`](../../../scripts/release_keys.json), a pull
   request to each. Keep `release.pem` backed up offline: losing it means a launcher with a new key that every player
   downloads by hand.
2. **The secret** (MagicBeanDev > *Settings* > *Actions* > *Secrets*): `RELEASE_SIGNING_KEY`, the text of
   `release.pem`. No token secret or bot account: `release.yml` makes the release with the job's own token, which Forgejo
   gives write access to its own repository on a push or a tag. Don't protect `nightly-*` tags, or the prune can't delete
   them. `tools.py` and `release.py` run by hand (`mirror`, `add`, `prune`) take your own token as `RELEASE_TOKEN`.
3. **The upload address.** Uploads through Cloudflare are cut at 100 MB, and the builders are larger. Set the
   organization variable `RELEASE_UPLOAD_API` (passed to `release.py` as `FORGEJO_UPLOAD_API`, since Forgejo refuses
   variable names that start with `FORGEJO_`) to the API without Cloudflare, as the runners reach it. Unset, uploads go
   to `https://git.magicbean.dev/api/v1`.
4. **The attachment limits** in Forgejo's `app.ini`: `[attachment] MAX_SIZE` at least the largest file, and
   `[repository.release] ALLOWED_TYPES` empty, so `.AppImage`, `.exe`, `.lock` and `SHA256SUMS` are accepted.
5. **Actions and runners:** Actions enabled on the repository, and Linux runners registered (the Windows files are
   cross-built on Linux; the runners are in [CI](ci.md#runners)).
6. **The tools' packages:** `python -I scripts/tools.py check --require` passes; `release.yml` stops in its first job
   until it does.
7. **Try it** on a fork, or with a throwaway key: `LONGSHOT_LAUNCHER_TRUST=<test .pub.pem>` makes a launcher accept a
   release signed with it.
8. **Windows signing** (optional; releases are unsigned without it): [Windows Authenticode](#windows-authenticode-optional).

## Troubleshooting

| Symptom | Fix |
|---|---|
| *SHA256SUMS, signed*: "no RELEASE_SIGNING_KEY" | the secret isn't set or visible to the repository ([one-time setup](#one-time-setup), step 2) |
| `verify`: "not signed by a trusted key" | the secret's key isn't in `release_keys.json`: set the matching key, or rotate |
| *Publish*: HTTP 413 or a cut connection | an upload over Cloudflare's 100 MB limit: set `RELEASE_UPLOAD_API` |
| *Publish*: "upload N of 4 failed", HTTP 5xx | `release.py` tries each upload four times; if all fail, check Forgejo's log and re-run (the draft is reused) |
| *Publish*: HTTP 400/422 | Forgejo's attachment size or type limits (`[attachment] MAX_SIZE`, `[repository.release] ALLOWED_TYPES` empty) |
| *Publish*: HTTP 401/403 | the run isn't a push to this repository: release from a tag or push here only |
| "is already published" | a re-run of a released version: nothing to do |
| *The version*: "tools.lock is missing" / "not in Longshot's store" | [bump the tool](#bumping-a-tool) |
| Too many nightlies | the prune failed on a protected `nightly-*` tag: unprotect it, or `RELEASE_TOKEN=<token> release.py prune` |
| `next` or `notes`: "git-cliff is needed" | `export GIT_CLIFF=$(python -I ../Tooling/scripts/release.py git-cliff <folder>)` |
| A launcher offers nothing on a channel | `release.py channels`, then check that release's files and signature |
| A draft is left after a failed run | re-run it (the draft is reused), or delete the draft |
| The launcher: "not signed by a key this launcher trusts" | a release signed with a key the launcher lacks: release the launcher with the key first ([rotating the key](#rotating-the-key)) |
| A launcher doesn't see a new release | it checks at start and on Retry, and never sees a draft: check the publish finished |
| A Windows install fails at a tool | its upstream URL is gone and it has no mirror: `tools.py mirror <name>`, or bump it |

## Tools

| Tool | What it does |
|---|---|
| `python -I ../Tooling/scripts/release.py` | versions (`next`, `check-tag`, `nightly-name`), notes, sums and signatures (`sums`, `sign`, `verify`, `keygen`), publishing (`publish`, `prune`, `released-as`, `channels`); `--help` lists all |
| `python -I scripts/tools.py` | `tools.lock`: `check`, `fetch`, `install`, `mirror`, `add`, `pack`, `assemble` |
| `python -I scripts/builder_package.py` | the Windows builder's folder and zip, and the pinned llvm-mingw |
| `python -I scripts/check_windows_files.py` | the Windows zip checked as Windows files, started under Wine, and with `--authenticode` its signatures |
| `python -I scripts/authenticode.py` | the optional Authenticode signing of the Windows builder's files on the Linux runner (`plan`, `runner`, `sign`) |
| `scripts/linux/deps.sh`, `appimage.sh`, `docker.sh` | the AppImage's dependencies, the AppImage, both in an Ubuntu 22.04 container; `deps.sh tools` builds the Linux tools |
| [cliff.toml](../../../cliff.toml) | git-cliff's settings for the release notes |
