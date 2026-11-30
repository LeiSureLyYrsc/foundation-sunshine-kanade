# Windows GUI package pairing

## Default CI build

Ordinary Windows build and package runs call the local reusable workflow
`.github/workflows/build-pinned-panel.yml`. It resolves the Panel URL and gitlink
from the calling Core commit, checks out that exact Panel commit (currently
`81e911c2dce379af00ae148ce540e6fb44e1faa6` on `main`), injects Core's committed
non-dev version from `scripts/ci/panel-version.txt`, builds the GUI and Stylus
plugin together, and uploads one same-run `pinned-panel-input` artifact. Core's
package job verifies its manifest and files before configuring CMake with
`FETCH_GUI=OFF`. The default path needs no Panel Actions token, manually-created
Panel artifact, or independent public Release; it builds from committed source.
The explicit paired artifact option is separate and never falls back: selecting
it bypasses the pinned build and a missing or mismatched artifact fails closed.

The WebUI uses the separate Core pin in `scripts/ci/foundation-ui.sha`; do not
confuse it with the Panel's renderer/tray dependency. The Panel lock at the
current commit names foundation-ui
`https://codeload.github.com/AlkaidLab/foundation-ui/tar.gz/9c8109897ec0137e5a1ce671f794c8913fb02f0e`.
Its `node_modules/foundation-ui` entry has **no `integrity` field**. The paired
fetcher therefore records `foundation_ui_integrity: null` (not an inferred or
invented SRI digest). The current lock blob is explicitly pinned as
`c0c50ba9a92a72e27e1383243d410e37de9f6fe5`; before accepting the source URL,
the fetcher requires GitHub's commit-tree API, contents API and a recomputed Git
blob OID over the exact base64-decoded bytes to agree with that pin. It also
records SHA-256 over those unchanged bytes (current API bytes:
`220367f952d77a5ba1408457abc526d648310cfc6a37b17c3d2c9054eb4f7e31`). It does
not rely on the Panel submodule being checked out in the Core workspace. A
working-tree checkout with CRLF will have a different byte hash; the script
hashes the API's base64-decoded bytes without newline normalization. When the Panel gitlink or
lockfile changes, review the new GitHub commit/tree and lock contents, then
update both the full Panel gitlink and `$expectedLockBlob` in
`scripts/fetch-paired-gui.ps1` together; the script intentionally rejects an
unreviewed lock blob. These checks do not require downloading Panel source or
another large package.

## Explicit manual paired build

To test an exact Core gitlink with a separately dispatched Panel bundle, dispatch
`main.yml` with `gui_run_id` set and `publish=false`. For the current candidate,
the example is `gui_run_id=46181189163`; it is a successful `build.yml`
`workflow_dispatch` run from `main` at Panel `81e911c2dce379af00ae148ce540e6fb44e1faa6`.
Select the Core commit whose Panel gitlink is that exact SHA. The Windows job
downloads one unexpired `sunshine-gui-windows-x64` artifact and checks the
committed submodule URL, exact gitlink, GitHub commit/tree and package-lock blob,
lock URL, successful run metadata and artifact metadata before extraction. The
GUI executable and native plugin remain a single build boundary; it never fills
missing files from another release. Any failed check stops packaging rather
than falling back to the default pinned artifact.

This manual path alone needs the Core repository's `PANEL_READ_TOKEN` Actions
secret, with **Actions: read** and **Contents: read** on
`LeiSureLyYrsc/foundation-panel-kanade`. The GitHub API reads the run/artifact
metadata and the small lockfile at the exact source commit. Never pass the
secret as a run input, print it, or include it in logs. If running the fetcher
locally, authenticate `gh` out of band with equivalent read-only access and use
a fresh destination:

```powershell
./scripts/fetch-paired-gui.ps1 -RunId 46181189163 -Destination D:\staging\paired-gui
```

Omit `-RunId` only when you want to discover an eligible successful dispatch for
the exact current gitlink. The ordinary Core installer does not include the full
desktop Panel. To opt in, configure with `SUNSHINE_PACKAGE_GUI_AGENT=ON` and
`GUI_DIR=<absolute-fresh-path>`. CMake checks the staged manifest's fork, exact
gitlink, and the executable and Stylus plugin hashes. It does not fetch a public
release or select an existing local build. Restage older manifests that lack
the per-file hashes. Preserve the generated `paired-build.json` and the
Core package's own run/attempt/checksum as separate provenance. The Panel artifact
and the Core portable archive have different hashes and identify different
objects.

The local compatibility test does not download a GUI artifact: in the pinned
Panel checkout, set `FOUNDATION_ONLINE_WEB_CONTRACT` to the absolute Core path
`src_assets/common/assets/web/utils/kanadeOnlineMode.js` and run:

```powershell
node --test src/renderer/ctxmenu/trayOnlineMode.test.js
```

Require `the WebUI and tray project the same contract fixtures` to **pass, not
skip**. It checks the shared status projection and actions, not native WebView
rendering or live host behavior. Follow the [Windows online-mode validation](windows/foundation-online-validation.md)
for rendering, pairing and runtime checks.
