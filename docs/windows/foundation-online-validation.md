# Isolated Kanade HTTPS and Foundation online-mode validation

This procedure is for an approved Windows test environment, not the existing
User Center or a running Foundation install. Keep the User Center, companion,
host orchestrator, and Foundation Core separate. Use staging paths on `D:` and
an explicitly provisioned disposable database; do not reuse the live service's
environment or identity directories.

## User Center: one direct HTTPS origin

Choose one hostname (for example `localhost`), a free port (for example `8443`),
and a certificate whose subject alternative name matches that hostname. Its
issuer must already be trusted by the test browser and clients, or provisioned
through the test host's approved trust process. Keep the key in an existing
restricted test location, outside the repository. Do not bypass verification.

With an already provisioned test environment and valid certificate/key paths,
run Uvicorn directly in the test environment. The following is an example for
an administrative site on the same test machine, not a public listener:

```powershell
$env:PYTHONPATH = (Join-Path $PWD 'src')
.\.venv\Scripts\python.exe -m uvicorn kanade.main:app `
  --host 127.0.0.1 --port 8443 --no-proxy-headers `
  --ssl-certfile '<approved test certificate path>' `
  --ssl-keyfile '<approved test private key path>'
```

Open `https://localhost:8443/` in the browser. Do not use the existing
`http://127.0.0.1:8000/` endpoint for administrative login. Direct TLS avoids
trusting loopback `X-Forwarded-*` headers as proof of HTTPS. Do not enable a
reverse-proxy path without separately verifying the transport trust boundary.

With disposable test accounts, check these outcomes independently:

- A trusted HTTPS browser session can log in as admin and perform an exact
  same-origin write with its own session CSRF token. Verify the cookie flags
  (`Secure`, `HttpOnly`, `SameSite=Strict`) without recording its value.
- A direct HTTP admin login (including forwarded-header variants), an incorrect
  origin, a missing or wrong CSRF token, and a non-admin account are rejected.
  The direct-HTTP check uses an explicitly isolated test fixture, not the
  running HTTP service.
- The admin web session does not satisfy device-bound session operations.

## Companion and embedded host transport

- Use the supported `python -m kanade.companion` entry point with the test
  HTTPS URL and a protected test identity store; see
  `Kanade/docs/companion.md` for configuration. Start with the intended identity
  already selected. Do not force enrollment or share a writable identity store
  with another process until its ownership and concurrency contract are
  verified. Verify pending, approval, rejection, and expiry in the companion,
  not in Foundation.
- Windows x64 MinGW builds require `KANADE_TRANSPORT_DIR` (CMake cache path
  or environment variable), containing the matching `libkanade_transport.a`
  and `kanade_transport.h`. Sunshine links the archive into Core; neither a
  transport EXE nor a transport DLL is a runtime dependency.
- Run `sunshine.exe --kanade-transport-self-test` from a clean extraction of
  the portable package. Exit code zero verifies ABI 1 and idle handle
  open/poll/close/reopen before normal Core initialization. This runs without
  credentials, networking, tray, or a Windows service; it does not prove an
  authenticated session or media streaming.
- In an isolated candidate setup, verify peer authentication, activation,
  lease renewal and revocation, and native media encryption. Confirm closing
  the session releases its transport endpoints while Core and tray keep their
  normal lifecycle. Run `kanade_host_transport_test` on a Windows test host
  where the standard GameStream port group is unused; it tests the linked
  archive over loopback. The old private sidecar lab is not a product test.
- Confirm there is no port conflict before starting the isolated instance. If
  there is a conflict or no trusted artifact, stop the test setup, not the
  existing service. Check the transport mapping and rejection cases for TCP
  `47990` (management) and UDP `48001` (microphone); neither is mapped.
  Do not disable the Foundation WebUI to get a clean result.

## Native pairing and shared state

### Distinguish a blank host page from a missing Panel entry

A standalone Panel artifact contains its own renderer and native plugin, not
Sunshine Core or the host's WebUI. Test the main window, sidebar and tray on a
portable candidate with `sunshine.exe`, `assets/web/index.html`, and the matching
GUI and plugin under `assets/gui/`. A Panel launched directly from its artifact
directory can resolve a different Core through the installed-path fallback.

If a host page stays blank and tray shutdown fails, correlate the Core log's
local token publication result with the Panel log's HTTP status. A `401` on
shutdown means **not authorized**, not that a Windows service needs killing.
Closing the main Panel window normally leaves the tray agent running. Check
separately whether this installation has a registered `SunshineService` or a
foreground portable Core. A portable Core can be stopped from its own console.
An existing GUI installation may report failure to publish its local token, and
a later tray shutdown `401` then means the local request was not authorized; it
does not justify killing a Windows service or reusing an old credential. Browser
account login over the installation's trusted HTTPS origin remains the separate
management route. Do not disable authentication, copy a token, or run the GUI
elevated. For a clean comparison, unpack the checksum-verified portable archive
in a fresh directory without copying live config, accounts, pairing state or
credentials. For an existing install, follow [local token recovery](foundation-local-token-recovery.md):
verify the exact configured token file and installation only in an approved
maintenance window, and let normal-identity Core publish a new credential.

### Pairing persistence checks

Run `session_auth_routes_unit_tests`, `pairing_pending_unit_tests` and the
native pairing policy tests in Windows Actions before using a candidate. The
state writer coordinates current Core and `--creds` writers via a persistent
sibling `.lock` file. A blocked writer fails instead of writing without the
lock. Do not remove the lock or edit/copy the state while any writer is
running; older builds and third-party tools do not participate. If credentials
and state are split, each target retains its own lock and file.

In an approved isolated package, test an account-only state, a state with
paired devices but no host ID, and a damaged state. Check that successful
initialization persists the host ID without erasing credentials or devices.
Check that a complete native handshake, not setting a QR PIN, commits the
device before reporting it paired. Obstruct one write and verify no new device
trust is activated; once the file is writable, repeat a real native handshake
and verify the IDs and trust after an approved restart. Do not use test
sessions, IDs, credentials or certificates from an active installation.

## Rendering, component, and fail-closed checks

The current committed Panel source is `LeiSureLyYrsc/foundation-panel-kanade`
at `81e911c2dce379af00ae148ce540e6fb44e1faa6` (`main`); its foundation-ui
lock URL is pinned to `9c8109897ec0137e5a1ce671f794c8913fb02f0e`. The current
Panel lock entry omits SRI integrity, so lock provenance records `null` and
does not invent a digest. See [paired GUI build](../paired-gui-build.md) for
the API and Git blob cross-checks.

Before using the package, run the Panel's focused renderer tests (including
`src/renderer/ctxmenu/trayOnlineMode.test.js`) and Core's existing auth/pairing
tests. The Panel candidate's GitHub run
[46181189163](https://github.com/LeiSureLyYrsc/foundation-panel-kanade/actions/runs/46181189163)
completed its Windows build, renderer tests, Windows native/plugin/configuration
checks and `ci-gate` successfully; the independent Release job was skipped. The
same bundle can be inspected offline from its verified local artifact record:
its inner GUI ZIP, executable and plugin hashes match that record. The PE
reports `0.0.0-dev`; this describes that manual candidate only. The default Core
CI path separately builds the exact committed Panel from source with the
committed non-dev version and does not depend on this temporary/manual artifact.

On one matching isolated portable package, verify both UIs actually render.
Check the main Panel window's Online mode tile, the Online mode sidebar entry
next to Overview, and the narrow-window More navigation path. In the tray,
check the default right-click popup, the custom popup variants, expansion,
keyboard focus and touch layout. The Panel adapts the pinned foundation-ui
`9c810989` popup source by exact-source checks; native popup sizing/focus and
runtime interaction still require a Windows window and are not proven by a
source test or build alone. Confirm refreshing stays in the popup and native
PIN opens the existing local pairing page, not a new cloud flow.

Verify old Core, disconnected Core, missing/disabled Kanade component, malformed
and stale status, offline/reconnect, unknown fields and a pending count
independently. Both surfaces must stay truthful/unknown when the provider is
absent or stale; Companion and User Center actions remain disabled because
there is no trusted host action. Record separate evidence for control-plane
login, cloud authorization, native pairing, actual streaming, main-window
rendering, tray-popup rendering and responsive interaction. A ready transport or
a successful native PIN is not evidence of working audio/video streaming.
Retain redacted outcomes and artifact identifiers only; no credentials,
identity blobs or request contents.

## Default CI and optional manual paired builds

Default Windows CI invokes the local reusable Panel workflow from the committed
Core source. It checks out the gitlink commit and builds GUI plus plugin from
that source; it uses a non-dev release version, does not need a Panel token or
temporary/standalone public Release, and does not use `FetchGUI.cmake` fallback
for the Windows package. The optional manual path is distinct: after separate
push and run authorization, dispatch `Build and Release` on an isolated branch
with `publish=false` and `gui_run_id=46181189163` only when the Core gitlink
matches the Panel run. The secret `PANEL_READ_TOKEN` must be provisioned with
Actions: read and Contents: read on the Panel repository; never put its value
in inputs or logs. A failed source, metadata or artifact check closes the path
without falling back to a different GUI. See the [paired build procedure](../paired-gui-build.md).

Record `portable-build-inputs.json`, `SHA256SUMS.txt`, the portable archive and
the GUI/plugin hashes under the same Core Actions run and attempt. Record the
separate REM-2 Windows workflow run, source commit and archive/executable hashes
before a runtime check. Package listing establishes that WebUI and GUI shipped;
neither it nor a green test run establishes runtime rendering, parity or
streaming.
