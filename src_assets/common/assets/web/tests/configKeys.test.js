import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import test from 'node:test'
import './helpers/foundationUi.mjs'
import { searchableCoreSettings } from '../config/settingsData/onlineSearch.js'
// the settings model lives in the foundation-ui package (the sibling checkout), shared with the control panel
const { SEARCH_INDEX } = await import('../config/settingsData/index.js')
const { buildSettingsEntries, searchEntries } = await import('foundation-ui/settings/search.js')
const { labelOf } = await import('foundation-ui/settings/provider.js')

// Every key the host reads from its configuration must be reachable in the settings search (by label in Chinese and English
// and by its key name), unless it has no control in the Web UI at all. The list below is those keys: none of them had a
// control in the current Web UI. Some are historical compatibility keys.
const NO_CONTROL = Object.freeze({
  amd_ltr_frames: 'no control in the original UI',
  generated_cover_style: 'chosen on the 应用程序 page (the style strip above the list), not on a settings page; the host takes the saved value at once',
  clients: 'the paired clients are managed on the clients page, not a setting',
  external_ip: 'replaced by external_endpoints, which the remote access card edits; the old key is still read',
  file_mapping_port: 'no control in the original UI',
  host_audio: 'runtime switch is on the current-stream page, not the settings search',
  keybindings: 'default kept by the configuration store, no control in the original UI',
  notify_pre_releases: 'deprecated: parsed for existing configs, with no runtime effect or control',
  nvenc_lookahead_depth: 'commented out in the original UI',
  nvenc_lookahead_level: 'commented out in the original UI',
  nvenc_temporal_filter: 'commented out in the original UI',
  session_absolute_hours: 'new with the web login sessions (12 h default, 1..720): the defaults suit a person, no control in the redesigned UI, set in the config file',
  session_idle_minutes: 'new with the web login sessions (30 min default, 1..1440): the defaults suit a person, no control in the redesigned UI, set in the config file',
  session_remember_days: 'new with the web login sessions (30 days default, 1..365): the defaults suit a person, no control in the redesigned UI, set in the config file',
  session_remember_idle_minutes: 'new with the web login sessions (7 days default, 1..525600): the defaults suit a person, no control in the redesigned UI, set in the config file',
  session_binding: 'new with Windows RDP session binding (auto or console): no control in the redesigned UI, set in the config file',
  tray_locale: 'no control in the original UI',
  widget_token: 'no control in the original UI',
  file_mappings: 'the shared folders the control panel edits (a JSON list the panel file mapping UI writes)',
  qp: 'parsed but unused: no encoder reads it (the runtime QP change is a session param), so there is nothing to open',
  video_pacing_threshold: 'new with the poster and pacing work (bytes, 0 = off, default 65536): no control in the redesigned UI, set in the config file',
})

const source = readFileSync(new URL('../../../../../src/config.cpp', import.meta.url), 'utf8')
// Typed configuration entries may keep their key in a shared header instead
// of passing a string literal directly to the parser helper.
const configBindingHeader = readFileSync(new URL('../../../../../src/config_session_binding.h', import.meta.url), 'utf8')
const hostKeys = [...new Set([
  ...[...source.matchAll(/_f\(\s*vars,\s*"([a-z0-9_]+)"/g)].map((m) => m[1]),
  ...[...configBindingHeader.matchAll(/inline constexpr std::string_view key \{ "([a-z0-9_]+)" \}/g)].map((m) => m[1]),
])].sort()

test('the host config definitions are read (a guard against the pattern going stale)', () => {
  assert.ok(hostKeys.length > 100)
  assert.ok(hostKeys.includes('hevc_mode') && hostKeys.includes('bind_address'))
})

test('every host configuration key is searchable, or listed as having no control', () => {
  const rows = (locale, alt) => searchableCoreSettings(buildSettingsEntries({ index: SEARCH_INDEX, label: (k) => labelOf(locale, k), altLabel: (k) => labelOf(alt, k) }), locale)
  const zh = rows('zh', 'en')
  const en = rows('en', 'zh')
  const missing = []
  for (const key of hostKeys) {
    const row = zh.find((e) => e.keyName === key)
    if (!row) { if (!(key in NO_CONTROL)) missing.push(key); continue }
    assert.ok(!(key in NO_CONTROL), `${key} has a control now: take it off the no-control list`)
    const rowEn = en.find((e) => e.keyName === key)
    assert.ok(searchEntries(zh, key, 8).includes(row), `${key} by key name`)
    assert.ok(searchEntries(zh, row.title, 12).some((e) => e.keyName === key), `${key} by Chinese label`)
    assert.ok(searchEntries(en, rowEn.title, 12).some((e) => e.keyName === key), `${key} by English label`)
  }
  assert.deepEqual(missing, [], `keys with no search entry and not on the no-control list: ${missing.join(', ')}`)
})

test('the no-control list names only keys the host has', () => {
  for (const key of Object.keys(NO_CONTROL)) assert.ok(hostKeys.includes(key), key)
})

test('unified search opens each Kanade control on the online-mode page', async () => {
  const { settingDocs } = await import('foundation-ui/search/docs.js')
  const shell = readFileSync(new URL('../views/WebShell.vue', import.meta.url), 'utf8')
  const view = readFileSync(new URL('../views/OnlineMode.vue', import.meta.url), 'utf8')
  assert.match(shell, /searchableCoreSettings\(settingsList\.searchItems\.value, uiLocale\.value\)/)
  for (const locale of ['zh', 'en']) {
    const docs = settingDocs(searchableCoreSettings([], locale), { locale })
    for (const key of ['kanade_enabled', 'kanade_service_url']) {
      const doc = docs.find((d) => d.key === key)
      assert.equal(doc.type, 'setting')
      assert.equal(doc.entry.route, 'online-mode')
      assert.deepEqual(doc.entry.params, { focus: key })
      assert.ok(view.includes(`data-cfg="${key}"`))
    }
  }
})
