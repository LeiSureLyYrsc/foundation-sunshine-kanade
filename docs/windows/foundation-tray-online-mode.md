# Foundation tray online mode: paired source handoff

The Windows tray popup (all three WebView variants, including the default
right-click popup) shows Online mode in the menu itself. It consumes the same
`kanade-v1` wire contract as the WebUI and uses the existing authenticated Core
tray polling/SSE. Refresh requests a bounded read through Panel's local Core
tray client. Native PIN opens the existing local pairing page, not a new PIN
flow or a cloud approval. The native system-menu fallback is unchanged.
Companion and User Center remain disabled: this package has no trusted host
action for either one.

## Which sources make up the candidate?

| Consumer | Current input |
|---|---|
| Core WebUI | `AlkaidLab/foundation-ui` at `830ae35f`, selected by `scripts/ci/foundation-ui.sha` |
| Windows tray | `LeiSureLyYrsc/foundation-panel-kanade` at `81e911c2dce379af00ae148ce540e6fb44e1faa6`, selected by Core's Panel gitlink |
| Tray menu components | `AlkaidLab/foundation-ui` at `9c8109897ec0137e5a1ce671f794c8913fb02f0e`, selected by the Panel lock URL |

The Panel lock has no integrity value for the `foundation-ui` tarball. The
paired fetcher records `foundation_ui_integrity: null`; it does not treat the
URL as an integrity substitute. The current reviewed lock blob is
`c0c50ba9a92a72e27e1383243d410e37de9f6fe5`; the paired fetcher cross-checks the
exact Panel gitlink with GitHub's commit and tree APIs, requires the lock blob
OID and raw-byte hash to agree with the pin and contents response (current raw
SHA-256 `220367f952d77a5ba1408457abc526d648310cfc6a37b17c3d2c9054eb4f7e31`),
then parses the full URL. It hashes original API bytes; CRLF conversion in a
working-tree copy changes its byte hash. It does not depend on a local Panel
submodule checkout. When the gitlink or lock changes, update this blob pin and the matching pin in
`scripts/fetch-paired-gui.ps1` only after reviewing the commit/tree and raw lock
contents. No package archive download is needed for this provenance check.

To compare the two status readers, run
`node --test src/renderer/ctxmenu/trayOnlineMode.test.js` in the exact pinned
Panel checkout with `FOUNDATION_ONLINE_WEB_CONTRACT` set to the absolute path of
Core's `src_assets/common/assets/web/utils/kanadeOnlineMode.js`. Require the test
named `the WebUI and tray project the same contract fixtures` to **pass**, not
skip. This checks projected status rows and actions, not WebView rendering. The
Panel renderer suite in run
[46181189163](https://github.com/LeiSureLyYrsc/foundation-panel-kanade/actions/runs/46181189163)
also completed successfully for Panel `81e911c2dce379af00ae148ce540e6fb44e1faa6`.
For Core packaging, the default CI builds the pinned Panel from committed source
with a non-dev version. For an explicit manual pairing, use the [paired build
procedure](../paired-gui-build.md) and its `gui_run_id=46181189163` example; do
not substitute another GUI on an input mismatch.

## Main window, tray rendering, and runtime checks

On the same checksum-verified isolated Windows package, retain the existing
rendering/component/parity coverage as well as the shared fixture test:

- Compare the main-window Online mode page and popup projection for empty,
  malformed, unsupported, disconnected, stale, offline, disabled/missing
  component and populated pending-count fixtures. Missing or stale provider
  data stays unknown and Companion/User Center remain disabled.
- Verify the home tile and sidebar navigation entry, including the narrow
  window More menu. Test the actual tray popup variants, its expanded content,
  focus, touch sizing and interaction in a Windows window. Native WebView sizing,
  focus and interaction are not proven by source tests or by the successful
  Panel build.
- Confirm refresh stays in the tray popup and PIN reaches the existing local
  pairing page. Check separately that the WebUI and tray show equivalent
  status fields, actions and fail-closed states. Record separate runtime
  evidence; a source test is not a rendering or live-connection pass.

Run Core's `tray_state_unit_tests` and existing auth/pairing checks in authorized
Windows CI. Record the foundation-ui URL and absence of SRI, Panel and Core SHAs,
run/attempt and SHA-256 evidence. Keep control-plane login, cloud authorization,
native pairing, streaming and each UI surface as separate outcomes. A passing
transport, native PIN or status fixture does not establish live media/streaming.

## Remaining status and runtime gates

Core implements an optional `kanade-v1` serializer and an in-process publisher
for a typed, minimal observation. The locked Kanade components do not expose a
separately trusted read-only feed to Core; the REM-2 pipe and companion output
are not feeds. Until a separate vetted provider is wired, neither surface
claims Kanade is online or shows a live count. A source must provide its
observation time and separate evidence for Authorization, native pairing and
streaming; absent fields are unknown. Do not publish IDs, credentials, launch
URLs or commands. When the provider is withdrawn, clear the snapshot; both
surfaces age out unrefreshed observations.
