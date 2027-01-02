# Nodehammer desktop app and release plan

**The app and release tooling are implemented.** Use `just app` for development or
[`just app-candidate`](#2-build-a-movable-app-locally-and-in-ci) for a
self-contained Release build. Both use an ad hoc signature, a placeholder
build number of 1 and [Sparkle with checks disabled](#3-add-sparkle-to-the-app).
See the [maintainer commands](#maintainer-commands) for local signing, notarization and publication.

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
SDK, wheels and web viewer available as they are today. The
[Justfile](../Justfile) exposes the following commands.

| Command | Result | Where it runs |
| --- | --- | --- |
| `just app` | Runnable `build/app/Nodehammer.app` with an ad hoc signature and updates disabled | Local Mac |
| `just app-candidate` | Tested Release bundle, bundled web runtime and build manifest | Local Mac, same packaging script in CI |
| `just sparkle-public-key` | Export or verify the public key from the dedicated 1Password item | Maintainer's Mac |
| `just notarize-app <candidate>` | Numbered, verified and stapled DMG, with no GitHub writes | Maintainer's Mac |
| `just publish-macos v0.4.0` | Finish the project draft prepared by CI, including the DMG | Maintainer's Mac |
| `just publish-macos main` | Ship a numbered Mac-only update from a successful main build | Maintainer's Mac |
| `just publish-macos main --preview` | Ship an opt-in Mac prerelease | Maintainer's Mac |
| `just recover-macos <tag>` | Repair the feed from the newest published release | Maintainer's Mac |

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
The app extends Sokol's [AppKit delegate](../src/desktop/main_macos.mm)
to receive `application:openURLs:` at launch and while running.

The desktop launcher passes [launch hooks](../src/viewer/launch_hooks.hpp) to
`App::Handle`. They own the queue of OS requests, select the initial project
after the window attaches, and supply the PNG save picker and bundled web
runtime. The CLI and web viewer use the default handle without these hooks.
The viewer waits for any Save, Discard or Cancel decision before polling
the next batch. It uses the [picker and drop logic](../src/viewer/platform_native_common.cpp)
and processes an archive's companion files only after the archive opens.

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
  CI run ID when applicable, full and short versions, web schema, Sparkle
  version, architecture, minimum OS and ZIP SHA-256.
  Use a clean checkout for a candidate intended for signing.

The [macOS CI job](../.github/workflows/ci.yml) builds the app in the same
native configuration as the CLI. The job downloads `nodehammer-wasm32`
from the same run and passes its installed runtime to the packaging script.
The two output files travel together in the `macos-app-candidate-arm64-<attempt>`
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

### Maintainer commands

Use a clean, full checkout of `paulgessinger/nodehammer` on an Apple silicon
Mac with Python 3.11+, Xcode, Git, `gh`, `op` and `asc`. The [publisher](../scripts/publish_macos.py)
uses the checkout's release tools, even when signing an older candidate. Use
a trusted revision of those tools. The fetch and push URLs for `origin`
must both point to the project. Authenticate `gh` to read Actions and manage
releases. Git needs permission to push the feed and the temporary lock branch.

[Local signing](../scripts/macos_sign.py) follows MFlow's setup. The login
keychain needs the Developer ID Application identity configured in the script
and its private key. The **Private** vault needs the backed-up **Nodehammer
Sparkle** key and the **App Store Connect** item with the fields `key-id`,
`issuer-id` and `private-key`. Only the `asc` subprocesses receive the Apple
credentials. The Sparkle seed travels over stdin. Neither credential goes to CI.

**Start with a read-only check.** Use `--plan` to fetch the candidate,
verify inputs and print the proposed build, source and digest. It never
requests signing credentials, submits to Apple, or writes to GitHub.

```sh
just publish-macos main --plan
just publish-macos main --preview --run 123456789 --plan
just publish-macos v0.4.0 --plan
```

**Publish a Mac-only build.** Select a successful push run on main. Omitting
`--run` picks the most recent successful run. Pinning the run ID ensures the
source stays the same between a plan and publication. A preview can be
promoted by running the stable command with the same run ID. The promotion
gets its own higher build number and DMG. Finish pending stable project
drafts first, including before publishing a preview. Shipping a newer
commit could otherwise make the older draft ineligible for Sparkle.

```sh
just publish-macos main --preview --run 123456789
just publish-macos main --run 123456789
```

**Finish a project release.** Push the normal stable version tag. After
the run finishes, check that `CI gate` and `Stage project release` passed.
Resolve any failed PyPI upload separately. Edit the GitHub draft notes
before staging the Mac build. Use the following command to publish the
complete release.

```sh
just publish-macos v0.4.0
```

**Publish a backport without a Mac update.** When the source predates
or diverges from a distributed Mac build, the publisher refuses to send
it to Sparkle users. For a project release that should ship only the CI
assets, review `just publish-macos v0.3.1 --without-macos --plan` and run
it again without `--plan`. This verifies the exact draft against the CI
inventory, leaves GitHub's Latest designation and the appcast alone, and
publishes without a DMG. With immutability enabled this choice is final.

**Build locally or separate notarization from publication.** To build and
publish from a clean HEAD already on main, activate Emscripten as in
[stage 2](#2-build-a-movable-app-locally-and-in-ci) and use
`just publish-macos main --local`. For a project tag, check out that exact tag
and use `--local` with the tagged command. The tag run's project inventory
is still required. To stop after notarizing, choose one of these alternatives.

```sh
just notarize-app --run 123456789
just notarize-app build/app-candidate
just notarize-app --local
```

Use `--preview` for a preview or `--target v0.4.0` for a project build.
Notarization reads release history and submits the DMG to Apple. It never
reserves a number or writes to GitHub. To publish later, use the same run
ID or `just publish-macos main --candidate build/app-candidate`. The publisher
reuses the verified DMG only while the candidate, build number and release
metadata still match. A changed number requires a newly signed and notarized
image. Local results live under `build/macos-releases/<tag>/<number>-<candidate-sha256>/`.

### Keep project versions and Mac build numbers separate

The marketing version comes from the selected stable tag, or the most
recent reachable stable tag for main. The [About panel](../src/desktop/main_macos.mm)
shows the marketing version, build number and short source revision.
`CFBundleVersion` and `sparkle:version` share one increasing integer. The
full native version remains in `NHVersion` to match the web runtime.

[CMake](../cmake/Version.cmake) and the [native](../pyproject.toml) and
[web](../packaging/web/pyproject.toml) wheel configurations limit Git describe
to `v[0-9]*`. The [version regression test](../ci/test_release_versions.py)
checks both shared tags and intermediate commits. `macos-build-N` points to the
exact source commit and falls outside the [CI workflow](../.github/workflows/ci.yml)
tag trigger, so a Mac-only build never publishes a Python version.

### What CI publishes

After the platform archives contain the web runtime,
[the CI release job](../ci/project_release.py) creates or resumes a draft,
generates notes from the previous project tag, and verifies every project
upload by name, size and SHA-256. The Mac candidate stays in Actions.

- **Stable project tags** leave a draft. CI writes the expected asset
  hashes, release ID, source and tag into the `project-release-assets-<attempt>`
  Actions artifact. The Mac publisher verifies these before publication.
- **Project prereleases** such as `v0.4.0rc1` publish automatically by
  draft ID after verification, with no Mac DMG. The existing tag-triggered
  PyPI publication remains independent for both kinds of project tag.
- **Reruns** leave published releases alone. CI can refresh its own draft
  assets until Mac staging begins. It stops if an upload would race the
  local publisher or change an inventory already used by a Mac build.
  The publisher checks [all job attempts](https://docs.github.com/en/rest/actions/workflow-jobs#list-jobs-for-a-workflow-run)
  and requires the latest attempt of each producer to have succeeded.
  A staging retry can use a candidate from an earlier successful Mac job.
  A full rerun can produce a new ZIP even with the same run ID.

### What the local publisher verifies

1. [Resolve the source](../scripts/macos_github.py) from an eligible
   push run in this repository, verify the Actions artifact digest and check
   the candidate ZIP against its own manifest. A supplied CI directory is
   rechecked against the original run. A locally built candidate must be
   clean and match HEAD. Reject PR artifacts, mismatched project tags and
   source revisions that would take installed users backwards.
2. Acquire the temporary `macos-publish-lock` branch by creating a unique
   commit only if the ref is absent. Under the lock, start at 1 or choose
   the next number above all Mac tags, published DMGs and recorded drafts.
   A matching draft reuses its number. Save the number, source SHA, version,
   channel, tag, OS minimum and candidate digest in `macos-build.json`.
3. Stamp a staged app copy with the versions and [public key](#set-up-the-signing-key-once).
   Sign Sparkle's nested code, the framework and the app in that order with
   [Developer ID, hardened runtime and timestamps](https://developer.apple.com/documentation/security/notarizing-macos-software-before-distribution).
   Sign the disk image with its Applications shortcut. Submit the
   [outer DMG](https://developer.apple.com/documentation/xcode/packaging-mac-software-for-distribution)
   for notarization, require acceptance, staple and validate the ticket.
   Check Gatekeeper and verify the mounted app's signature and metadata.
4. [Sign the final stapled DMG and appcast](../scripts/macos_updates.py)
   using the checksum-pinned Sparkle tool from the trusted checkout's
   dependency cache or a fresh verified download. Include embedded notes,
   a version-specific download URL, the length and signature, both versions
   and the OS minimum. Verify both signatures.
5. For a Mac-only release, create a draft targeting the exact SHA. Attach
   the record, DMG and signed feed to the selected draft. Recheck the release
   history, source, flags and complete asset inventory before publishing by
   ID. Only a stable project release requests GitHub's latest designation.
6. Fetch the public DMG without credentials. Verify its digest, notarization,
   signature, app identity and signed feed. Advance the update branch only
   after these checks succeed. The lock is released on normal exit or error.

### Retry after an interruption

**Never publish a partially staged draft through the GitHub UI.** If that
happens, the publisher warns, counts the recorded build number and skips
the incomplete release when finding the last usable appcast. Leave the
published assets untouched and ship a fresh build with a higher number.

- **Before publication**, retry with the same run ID or local candidate.
  If the first attempt used `--local`, retry with `--candidate build/app-candidate`
  to reuse the same ZIP. A rebuild can change the digest even at the same
  commit. Existing matching files are kept. A different input
  digest, stale build number or conflicting upload stops publication.
- **During notarization**, the submitted DMG and Apple's submission ID
  stay under `unverified/` beside the intended output. Retry the same
  candidate and build to resume polling, stapling and validation. Only
  the verified image moves into place. If submission failed before an
  ID was saved, check Apple's submission history first. For a rejected
  submission, inspect the log and fix the cause. Move the directory aside
  only when deliberately starting a new submission.
- **To clear a stale project reservation**, inspect the draft's
  `macos-build.json` and preview `just discard-macos-staging v0.4.0 44 --plan`
  with its tag and build number. Run again without `--plan` to remove only
  that draft's appcast, DMG and record under the publisher lock. The record
  goes last so a failed cleanup can resume. Rerun CI if the project assets
  need refreshing. Then retry publication to allocate a new number, or
  explicitly use `--without-macos` for a backport.
- **After publication**, run `just recover-macos macos-build-43` or
  `just recover-macos v0.4.0` for the newest published Mac build. This
  rechecks the public assets and repairs the feed without rebuilding,
  resigning, notarizing or editing the release. Allow for the raw GitHub
  cache to catch up. The command verifies the served bytes and refuses to
  move a feed backwards.
- **After a hard crash**, a lock may survive. Check that no publisher is
  running and inspect `git ls-remote origin refs/heads/macos-publish-lock`.
  Only remove that exact stale ref with
  `git push --force-with-lease=refs/heads/macos-publish-lock:<observed-sha> origin :refs/heads/macos-publish-lock`.
  The lease protects a newer publisher's lock.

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
| Immutability | Rehearse a stable release, a project RC and a Mac-only release in a test repository with immutability enabled. Interrupt a draft upload, simulate a failed PyPI upload, retry individual jobs and the full run, and recover a failed feed push without modifying a published asset. |
