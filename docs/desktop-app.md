# Nodehammer desktop app and release plan

**Stages 1 through 3 are implemented.** Use `just app` for development or
[`just app-candidate`](#2-build-a-movable-app-locally-and-in-ci) for a
self-contained Release build. Both use an ad hoc signature, a placeholder
build number of 1 and [Sparkle with checks disabled](#3-add-sparkle-to-the-app).
Stage 4 covers local signing, notarization and publication.

For development, install the [native build prerequisites](../README.md#building),
select Xcode 26 or later for `xcrun` and run these commands from the repository root.

```sh
just deps  # once per fresh checkout or dependency change
just app
open build/app/Nodehammer.app
```

Use **File > Open…** (⌘O), drag files onto the window or open a document
from Finder. With no document, the app resumes the viewer's saved loose
files or starts empty in Explore. It never watches Finder's working directory.
Opening a document at launch leaves an existing recovery session alone.
If that session is occupied, save new loose files as a project before quitting.
Interactive [PNG export](png-export.md) asks for a destination.

The development build defaults to the selected SDK's macOS version when no
deployment target is set. It omits the web runtime, so Publish may ask for
a runtime directory.

## Distribution goal

Ship one `Nodehammer.app` in a signed, notarized disk image. Use the same
DMG for first installs from GitHub Releases and updates through Sparkle.
Every Mac build we distribute gets its own immutable GitHub Release. A
versioned project release includes its Mac build alongside the other
platforms. Between versions, ship a Mac-only release with a higher build
number. CI prepares project drafts. A maintainer's Mac handles signing,
notarization and final publication for both kinds of Mac build.

Start with Apple silicon, matching the current macOS archive. Keep the CLI,
SDK, wheels and web viewer available as they are today. The first three commands
are in the [Justfile](../Justfile). The remaining commands are planned.

| Command | Result | Where it runs |
| --- | --- | --- |
| `just app` | Runnable `build/app/Nodehammer.app` with an ad hoc signature and updates disabled | Local Mac |
| `just app-candidate` | Tested Release bundle, bundled web runtime and build manifest | Local Mac, same packaging script in CI |
| `just sparkle-public-key` | Export or verify the public key from the dedicated 1Password item | Maintainer's Mac |
| `just notarize-app <candidate>` | Numbered, verified and stapled DMG, with no GitHub writes | Maintainer's Mac |
| `just publish-macos v0.4.0` | Finish the project draft prepared by CI, including the DMG | Maintainer's Mac |
| `just publish-macos main` | Ship a numbered Mac-only update from a successful main build | Maintainer's Mac |
| `just publish-macos main --preview` | Ship an opt-in Mac prerelease | Maintainer's Mac |

## 1. Make Finder launch the viewer

`just app` enables `NODEHAMMER_BUILD_APP` in the native build directory.
The [CMake bundle target](../cmake/MacApp.cmake) links the viewer and core
libraries. Its separate `Desktop` install component leaves the default
install and `just bundle` unchanged. The app runs in process and needs no
second executable on PATH. [Bare `nodehammer`](../src/cli/main.cpp)
continues to print help.

The [macOS entry point](../src/desktop/main_macos.mm) calls a
[shared C++ launcher](../src/desktop/launch.cpp) following the dedicated
launcher design in [issue #74](https://github.com/paulgessinger/nodehammer/issues/74).
The [plist](../packaging/macos/Info.plist.in) registers `.nhproj`, `.nhb`
and `.nhe` without claiming generic ZIP, JSON, TOML or Zstandard files.
The app extends Sokol's [AppKit delegate](../src/viewer/platform_macos.mm)
to receive `application:openURLs:` at launch and while running. The viewer
queues each request until it can use the [picker and drop logic](../src/viewer/platform_native_common.cpp)
and the existing Save, Discard and Cancel prompt.

The launcher is independent of window count. A Windows `WIN32` target with
`wWinMain` and an icon resource, or a Linux launcher with a `.desktop` file,
can pass paths to the same C++ function. [Forwarding between CLI processes](viewer-single-instance.md)
can ship separately.

Run `just build` and `just test` after `just app` to include the
[bundle check](../tests/viewer/check_macos_bundle.py) in the native suite.
For a manual check, open a project with the app closed and add a loose
scene. Open a second project and a different scene together. Choose
**Cancel** and verify that only the original scene remains. Repeat with
**Discard** and verify that the new scene belongs to the second project.
Open a recording privately and check that it stays out of the project.
Save a PNG outside the checkout, then cancel another export and check
that no extra file appears.

### Follow-up for Finder document icons

Start with `.nhproj`. These are proposed Finder Kind labels and artwork.

| Extension | Kind | Artwork |
| --- | --- | --- |
| `.nhproj` | Nodehammer Project | Full-color Nodehammer logo |
| `.nhb` | Nodehammer Geometry | Blue geometry symbol |
| `.nhe` | Nodehammer Events | Orange particle tracks |

Update the existing document declarations in [Info.plist.in](../packaging/macos/Info.plist.in)
and bundle the artwork in `Nodehammer.app`. Consider Apple's
[native document icons](https://developer.apple.com/documentation/bundleresources/information-property-list/utexportedtypedeclarations/uttypeicons)
with a folded-paper outline, badge and extension label. Verify all three
Kind labels and icons in Finder on the supported macOS versions.

## 2. Build a movable app locally and in CI

For a local candidate, use an Apple silicon Mac with the development
prerequisites, a checkout with project tags, Python 3.11+ and the
[Emscripten SDK](../profiles/emscripten). Activate the SDK in Bash.

```sh
source ~/emsdk/emsdk_env.sh
just app-candidate
```

This runs `just wasm-release`, builds and tests the native Release
configuration, then runs [the packaging script](../scripts/package_macos_app.py).
It writes two files to `build/app-candidate/`.

- `Nodehammer.app.zip` contains a single `Nodehammer.app` with the icon,
  embedded web viewer, project license and [dependency notices](../cmake/ThirdPartyLicenses.cmake).
- `manifest.json` records the source commit, tag when present, tracked edits,
  full and short versions, web schema, Sparkle version, architecture, minimum OS
  and ZIP SHA-256.
  Use a clean checkout for a candidate intended for signing.

The [macOS CI job](../.github/workflows/ci.yml) builds the app in the same
native configuration as the CLI. The job downloads `nodehammer-wasm32`
from the same run and passes its installed runtime to the packaging script.
The two output files travel together in the `macos-app-candidate-arm64`
Actions artifact. Its name keeps it out of the `nodehammer-*` release glob
and the CLI/SDK archive merge. This job needs no Apple or Sparkle credentials.

### What the candidate checks

- [The deployment target](../packaging/macos/deployment-target.txt) is 13.3,
  matching [the wheel](../pyproject.toml). The [native build](../ci/build.sh)
  passes it to Conan and CMake. The icon compiler and plist inherit it.
  This is a build target. Test the oldest supported OS on a real installation
  before announcing compatibility.
- The version and schema in `Contents/Resources/web/nh_runtime.json` must
  match the native app's plist. The script rejects incomplete or empty
  resources, links and extra files such as an existing publication manifest.
- The script signs the assembled app ad hoc, archives it with `ditto` and
  unpacks it into a fresh directory. The [bundle check](../tests/viewer/check_macos_bundle.py)
  verifies the signature, icon, document types, arm64 architecture, OS minimum,
  dynamic libraries and framework search path. The app identifier is
  `com.paulgessinger.nodehammer`. ROOT, DD4hep, Geant4 and GeoModel stay off.

To test offline use, unpack the ZIP outside the checkout and open a project.
Choose **Save and share > Publish package…**, select an empty output folder
and leave **Web runtime folder** on automatic. [Publish](../src/viewer/publication.cpp)
uses the runtime in the app. A selected folder or `NODEHAMMER_WEB_ASSETS`
takes precedence via the [runtime locator](../src/web/runtime_locator.cpp).

## 3. Add Sparkle to the app

The [app target](../cmake/MacApp.cmake) downloads the
[Sparkle 2.11.2 binary release](https://github.com/sparkle-project/Sparkle/releases/tag/2.11.2)
and verifies its SHA-256. Only the app links Sparkle. The bundle contains
`Contents/Frameworks/Sparkle.framework` with its signed helpers and
`Contents/Resources/Sparkle-LICENSE`. The matching signing tools stay in
`build/Release/_deps/nh_sparkle-src/bin/` after a local candidate build.

Following MFlow's `Mac/UpdateCheck.swift`, the [app menu](../src/desktop/updates_macos.mm)
uses one [standard updater controller](https://sparkle-project.org/documentation/)
on the main thread. Development apps and CI candidates omit `SUPublicEDKey`.
**Check for Updates…** stays disabled and the app never starts the updater,
even if an installed release previously enabled automatic checks.

In a release, **Check for Updates…** checks immediately. **Automatically Check
for Updates** defaults to daily checks. **Include Preview Updates** opts in
to the `preview` channel alongside stable releases. Both settings persist.
Sparkle uses normal app termination on restart, which goes through the
[viewer's unsaved-project prompt](../src/viewer/platform_macos.mm). The app
stays outside the App Sandbox to preserve file access and watchers.

### Set up the signing key once

The [public key](../packaging/macos/sparkle-ed25519.pub) is already provisioned.
On a new maintainer's Mac, use the existing **Nodehammer Sparkle** item in the
**Private** 1Password vault and run `just sparkle-public-key` to verify it.
Never regenerate the key for a new version, build or machine.

For initial setup only, create a **Password** item, pause clipboard history
and generate a dedicated Ed25519 seed.

```sh
openssl rand -base64 32 | tr -d '\n' | pbcopy
```

Paste into the password field, save the item and clear the clipboard with
`pbcopy </dev/null`. Keep a secure backup. Losing this key can prevent
existing installations from updating.

With the 1Password CLI signed in, run `just sparkle-public-key`. It pipes
`op://Private/Nodehammer Sparkle/password` directly to
[CryptoKit](../scripts/sparkle_public_key.swift). Commit only the resulting
`packaging/macos/sparkle-ed25519.pub`. Repeating the command verifies the
existing file and refuses to replace a different key. CI never runs this recipe.

During local release preparation, insert the public file's trimmed text as
`SUPublicEDKey` in the staged copy's `Contents/Info.plist` alongside its build
number, before Developer ID signing. The [plist template](../packaging/macos/Info.plist.in)
requires a [signed feed and verification before extraction](https://sparkle-project.org/documentation/customization/).
The appcast's `<channel>` must include
`<sparkle:bundleIdentifier>com.paulgessinger.nodehammer</sparkle:bundleIdentifier>`.
Only the public key and [feed URL](#let-sparkle-discover-each-release) ship.

With the app enabled, `just test` runs the [bundle check](../tests/viewer/check_macos_bundle.py)
and a [signing test](../tests/viewer/check_sparkle_signing.py). The latter uses
a disposable key to sign a fixture download and appcast, verifies both and
rejects modified copies. It needs neither 1Password nor a live feed.

## 4. One immutable release per distributed build

Use one repository. A normal CI run produces a candidate. Publication is
an explicit decision. The rule for both project and Mac-only releases is
[create a draft, attach everything and publish once](https://docs.github.com/en/code-security/concepts/supply-chain-security/immutable-releases).
Use that order immediately. Once repository immutability is enabled, GitHub
locks the tag and assets at publication, including on prereleases.

| Example tag | About Nodehammer | GitHub Release | Sparkle audience |
| --- | --- | --- | --- |
| `v0.3.0` | 0.3.0 (41) | All platforms, latest | Everyone |
| `macos-build-42` | 0.3.0 (42) | Mac-only prerelease | Preview users |
| `macos-build-43` | 0.3.0 (43) | Mac-only release, latest flag off | Everyone |
| `v0.4.0` | 0.4.0 (44) | All platforms, latest | Everyone |

### Keep project versions and Mac build numbers separate

Use the numeric version of the most recent stable project tag in the selected
commit's history for `CFBundleShortVersionString` and
`sparkle:shortVersionString`. As in
MFlow, use one increasing integer across previews, stable updates and
version changes for `CFBundleVersion` and `sparkle:version`. Display both
numbers and the source revision in About. The Mac-only tag points at the
exact source commit. It falls outside the [`v*` workflow trigger](../.github/workflows/ci.yml)
so a Mac update never publishes a Python version.

**Filter tags before creating the first Mac tag.** In a temporary repository,
`macos-build-42` made [CMake](../cmake/Version.cmake) report `0.0.0` and
setuptools-scm report `42`. Limit [Git describe](https://git-scm.com/docs/git-describe)
to `--match 'v[0-9]*'` in CMake and configure the same match in
[the native wheel](../pyproject.toml) and [the web wheel](../packaging/web/pyproject.toml).
Use a [setuptools-scm configuration](https://setuptools-scm.readthedocs.io/latest/config/)
supported by the declared build requirements. In a synthetic repository,
the filtered lookups preserved both wheel versions and the native version
on two stable tags, an RC and an intermediate commit after adding Mac tags.
Keep that test in CI. Keep the native and WASM version strings intact for
their runtime compatibility check.

### Prepare a draft

- **Project release.** Push `vX.Y.Z` as today. CI builds and tests the
  platform archives, WASM runtime, wheels, sdist and Mac candidate. After
  `web-runtime-merge`, CI creates or resumes a draft with generated notes
  and the usual public assets. The candidate stays in Actions. The GitHub
  Release waits for the local command to add the signed DMG. Today's
  tag-triggered PyPI publication remains independent and can finish earlier.
- **Mac-only release.** Choose a successful main run or use `--local` to
  build a clean commit already on main. The local command creates the draft
  once it has assigned build N, targeting that SHA with the new tag
  `macos-build-N`. Generate notes from the previous
  relevant Mac release. A normal update uses `make_latest=false` to keep
  the full project release prominent. Use `--preview` for a GitHub
  prerelease and Sparkle preview. No project version bump is needed.
- **Existing project prereleases** such as `v0.4.0rc1` can keep their
  automated CI publication without a Mac app. Explicitly stage both
  stable and prerelease uploads with `draft: true`. The
  [pinned release action](https://github.com/softprops/action-gh-release/blob/v3.1.1/README.md#inputs)
  otherwise publishes prereleases before uploading files. Verify the assets
  and publish the RC draft by release ID. Use the previous project tag
  explicitly when generating project notes so Mac tags do not shorten them.

### Finish either Mac build with the same local command

1. **Check the inputs.** Resolve the source to a full commit SHA. For a
   project draft it must match the project tag exactly. Use the corresponding
   successful CI run or build that revision locally. Verify the repository,
   source, candidate digest and matching web runtime. Reject PR artifacts
   and any source older than the last build offered to the same audience.
   Use release tools from the trusted checkout on the maintainer's Mac.
2. **Assign the build number.** Start at 1. On subsequent releases take
   one above the highest Mac build already issued, including project
   releases, Mac-only tags and unfinished drafts. Record the chosen number,
   source SHA and input digest in `macos-build.json` for retries. A matching
   draft reuses its number. A standalone notarization run only proposes a
   number until publication checks it again.
   Serialize publishers and recheck the previous build before publishing.
   Stamp the staged app copy with the build number and
   [Sparkle public key](#set-up-the-signing-key-once) before signing.
3. **Sign and notarize.** Adapt MFlow's `Scripts/publish-release.py`. Sign
   Sparkle's nested helpers and XPC services, the framework, then the app
   with [Developer ID Application, hardened runtime and timestamps](https://developer.apple.com/documentation/security/notarizing-macos-software-before-distribution).
   Preserve required helper entitlements. Use `--deep` for verification
   only. Build and sign a DMG such as `Nodehammer-0.3.0-build43-arm64.dmg`
   with an Applications shortcut. Submit [the outer DMG](https://developer.apple.com/documentation/xcode/packaging-mac-software-for-distribution)
   using MFlow's local `op` and `asc` flow. Require acceptance, staple and
   validate the ticket, then check Gatekeeper on the DMG and mounted app.
4. **Sign the update.** Check the Sparkle key against the public key in the
   bundle and pass it to `sign_update` via stdin. Sign the final stapled
   bytes. [Generate and sign the appcast](https://sparkle-project.org/documentation/publishing/)
   with the tag-specific DMG URL, length, signature, both versions, minimum
   OS and embedded notes. Verify both signatures. Save the exact DMG, feed
   and build manifest locally.
5. **Publish once.** Upload the three files to the draft. Verify the tag,
   source, release flags, complete asset list and digests, including the
   CI artifacts for a project release. Publish the draft. Fetch and verify
   the public DMG before advertising it to installed apps. CI reruns must
   leave published releases alone. A correction gets a new build number.

### Let Sparkle discover each release

MFlow's `Design/github-releases.md` describes how its updater follows
`releases/latest/download/appcast.xml`. That works because each MFlow release
includes the feed. For nodehammer,
[GitHub's latest release](https://docs.github.com/en/rest/releases/releases#get-the-latest-release)
excludes prereleases and should keep pointing to the full project release.
Use a single `SUFeedURL` on an independent branch in this public repository.
The branch name `appcast` is a project choice. Sparkle only needs a stable
HTTPS URL that serves the signed XML.

```text
https://raw.githubusercontent.com/paulgessinger/nodehammer/appcast/appcast.xml
```

After verification, copy the release's signed `appcast.xml` byte for byte
to the branch in a fast-forward commit. Preserve the last stable item in
the feed when adding a preview. Use [Sparkle channels](https://sparkle-project.org/documentation/api-reference/Protocols/SPUUpdaterDelegate.html)
to mark preview items with `<sparkle:channel>preview</sparkle:channel>` and offer them only
to users who opt in. GitHub's prerelease flag alone has no effect on Sparkle.
Stable items omit the channel and reach both audiences. A user leaving
preview waits for a higher stable build. The next stable build can ship
the same tested source with a higher number.

If the feed push fails, the previous feed still works. Retry from the
verified release assets without rebuilding. Refuse to replace a feed
that has already advanced past this build. Check the public feed after
propagation. The branch is outside the CI push filters and independent of
the GitHub Pages site deployment.

### Should notarization run in CI?

Start locally to reuse MFlow's signing setup. Moving only the Apple
submission to CI still leaves Developer ID signing, stapling and Sparkle
signing on the Mac. It adds a credential and two file transfers.

If releasing without a maintainer's Mac becomes important, move the finalization
step to a separate macOS release job. Keep the same inputs, draft and
feed protocol. Give that job a [protected GitHub environment](https://docs.github.com/en/actions/reference/workflows-and-actions/deployments-and-environments)
with restricted refs and approval. It needs the Developer ID identity in
a [temporary keychain](https://docs.github.com/en/actions/how-tos/deploy/deploy-to-third-party-platforms/sign-xcode-applications),
[Apple notarization credentials](https://developer.apple.com/documentation/notaryapi/submitting-software-for-notarization-over-the-web)
and the Sparkle private key. Keep credentials out of compilation, tests
and PR workflows. Use only trusted release code and pinned actions.

## Rollout checks

| Change | Ready when |
| --- | --- |
| Launcher and icon | Finder and Dock show the icon. Launch empty, open a project cold and warm, cancel a replacement, recover loose files and export a PNG. Bare CLI help still passes. |
| Local and CI staging | Move each build to a clean Mac. Open a project and publish it offline without a checkout, Homebrew or Emscripten. Verify the oldest supported macOS and the archive round trip. |
| Versioning | A Mac tag leaves native, web and wheel versions unchanged and does not trigger a PyPI upload. |
| Sparkle | Test the four example builds on an isolated feed. Stable users skip 42, preview users receive it, both get 43 and 44. Reject altered downloads and exercise unsaved changes during relaunch. |
| Immutability | Rehearse a stable release, a project RC and a Mac-only release in a test repository with immutability enabled. Interrupt a draft upload, rerun CI and recover a failed feed push without modifying a published asset. |
