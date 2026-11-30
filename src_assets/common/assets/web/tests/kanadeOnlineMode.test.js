import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import test from 'node:test'
import {
  KANADE_ONLINE_MAX_AGE_MS,
  expireKanadeOnlineState,
  kanadeOnlineActions,
  kanadeOnlineRows,
  kanadeOnlineTexts,
  readKanadeOnlineState,
} from '../utils/kanadeOnlineMode.js'
import {
  isKanadeServiceOrigin,
  httpDestination, consumeHttpDecision,
  normalizeKanadeServiceOrigin,
  kanadePortalUrl,
  kanadeSettingsFromConfig,
  saveKanadeSettings,
} from '../utils/kanadeConfig.js'
import { readKanadeHost, actOnKanadeHost, kanadeAuthorizationUrl } from '../utils/kanadeHost.js'

test('host actions use the native same-origin contract and status is verified against the saved origin', async () => {
  const origin = 'http://100.91.3.95:51020'
  const actions = [['authorize', {}], ['consent-http', { origin }], ['logout', {}], ['approve', { id: 'one' }], ['deny', { id: 'two' }], ['rotate-code', {}], ['set-add-password', { password: 'private' }]]
  for (const [action, params] of actions) {
    assert.equal(await actOnKanadeHost(action, params, async (url, options) => {
      assert.equal(url, '/api/kanade/host/action')
      assert.deepEqual(options, { method: 'POST', body: { action, params } })
      return { ok: true }
    }), 'ok')
  }
  const snapshot = { ok: true, enabled: true, supported: true, phase: 'authorizing', origin, user_code: 'ABCD-1234', grant_expires_at: 2000000000, device_code: 'omit', authorization_uri: 'https://evil.test', pending: [] }
  const get = async (url, init) => {
    assert.equal(url, '/api/kanade/host/status')
    assert.equal(init.cache, 'no-store')
    return snapshot
  }
  const host = await readKanadeHost(origin, get)
  assert.deepEqual(host, { phase: 'authorizing', enabled: true, signedIn: false, userCode: 'ABCD-1234', grantExpiresAt: 2000000000, deviceCode: '', pending: [] })
  assert.equal((await readKanadeHost(origin, async () => ({ ...snapshot, phase: 'offline', device_code: '001234' }))).deviceCode, '')
  assert.equal((await readKanadeHost(origin, async () => ({ ...snapshot, phase: 'online', device_code: '001234' }))).deviceCode, '001234')
  assert.equal(kanadeAuthorizationUrl(origin, host, 0), `${origin}/authorize?code=ABCD-1234`)
  assert.equal(kanadeAuthorizationUrl('http://192.168.1.3:51020', host, 0), 'http://192.168.1.3:51020/authorize?code=ABCD-1234')
  assert.equal(kanadeAuthorizationUrl(origin, host, 2000000000000), '')
  assert.equal(kanadeAuthorizationUrl(origin, { ...host, userCode: 'x&redirect=evil' }, 0), '')
  assert.deepEqual(await readKanadeHost('https://another.test', get), { phase: 'error' })
  assert.deepEqual(await readKanadeHost(origin, async () => { throw { status: 404 } }), { phase: 'unsupported' })
  assert.equal(await actOnKanadeHost('authorize', {}, async () => ({ ok: false, error: 'secret-bearing message' })), 'error')
})

const now = 1_764_153_600_123
const tray = (patch = {}) => ({ capabilities: ['state-v1', 'kanade-v1'], kanade: { version: 1, updated_at_ms: now, ...patch } })
const read = (snapshot) => readKanadeOnlineState(snapshot, { now })
const levels = (state) => Object.fromEntries(kanadeOnlineRows(state).map(({ id, level }) => [id, level]))

test('host setup and server login are distinct instructions, not observed status', () => {
  const view = readFileSync(new URL('../views/OnlineMode.vue', import.meta.url), 'utf8')
  assert.match(view, /kanadePortalUrl\(savedServiceUrl\.value\)/)
  assert.match(view, /runHost\('authorize'\)/)
  assert.match(view, /askHost\('logout'\)/)
  for (const locale of ['en', 'zh']) {
    const { settings, field } = kanadeOnlineTexts(locale)
    assert.match(settings.description, /Local network streaming works without Kanade|仅在局域网串流时，无需启用/)
    assert.notEqual(settings.matchAuthorizationCode, settings.deviceCode)
    assert.notEqual(field.registration, settings.connector)
  }
})

test('old Core, unreadable response and wrong contract version are distinguishable', () => {
  assert.equal(read({ capabilities: ['state-v1'] }).reason, 'no_capability')
  assert.equal(read({ kanade: tray().kanade }).reason, 'capability_missing')
  assert.equal(read({ capabilities: ['kanade-v1'] }).reason, 'state_missing')
  assert.equal(read(tray({ version: 2, control: 'online' })).data, null)
  assert.equal(read(null).presence, 'unavailable')
})

test('freshness and counts do not coerce non-numeric values', () => {
  for (const invalid of [null, 0, false, String(now), Infinity]) {
    assert.equal(read(tray({ updated_at_ms: invalid })).data, null)
  }
  for (const invalid of [null, false, '1', -1, 1.5, Number.MAX_SAFE_INTEGER + 1]) {
    assert.equal(levels(read(tray({ pending_count: invalid }))).pending, 'unknown')
  }
  const sample = read(tray({ control: 'online' }))
  const expired = expireKanadeOnlineState(sample, now + KANADE_ONLINE_MAX_AGE_MS + 1)
  assert.equal(expired.presence, 'stale')
  assert.equal(expired.data, null)
})

test('online, grant, native pairing, and streaming remain independent', () => {
  const observed = tray({ component: 'available', registration: 'registered', control: 'online', pending_count: 3,
    transport: 'standby', connection_authorized: true, native_paired: false, streaming: 'false', ignored: 'extra' })
  observed.sessions = [{ id: 1 }]
  const state = read(observed)
  assert.deepEqual(levels(state), { component: 'available', registration: 'registered', control: 'online', pending: 'count',
    transport: 'standby', connection: 'authorized', pairing: 'unpaired', streaming: 'unknown' })
  assert.deepEqual(Object.keys(state.data).sort(), [
    'component', 'connectionAuthorized', 'control', 'nativePaired', 'pendingCount', 'registration', 'streaming', 'transport',
  ])
})

test('refresh and native PIN remain available even when integration is missing or disabled', () => {
  const stateCases = [read(null), read({}), ...['disabled', 'missing', 'incompatible', 'unavailable'].map((component) => read(tray({ component }))),
    read(tray({ control: 'offline' })), read(tray({ control: 'online', transport: 'protected' }))]
  for (const state of stateCases) {
    assert.deepEqual(kanadeOnlineActions({ state }).filter((action) => action.enabled).map((action) => action.id),
      ['refresh', 'native_pin'])
  }
  assert.equal(kanadeOnlineActions({ busy: true }).find((action) => action.id === 'refresh').enabled, false)
  assert.equal(kanadeOnlineTexts('zh-CN').panel.title, '在线模式')
})

test('each language has a second line for the row of this page: the compact navigation never draws undefined', () => {
  // zh-CN and every other locale: the row's second line is a sentence about this page, not a missing value
  for (const locale of ['zh-CN', 'zh-TW', 'en', 'en-GB', 'de']) {
    const subtitle = kanadeOnlineTexts(locale).panel.subtitle
    assert.equal(typeof subtitle, 'string', `${locale}: subtitle`)
    assert.notEqual(subtitle.trim(), '', `${locale}: subtitle is empty`)
    assert.notEqual(subtitle, 'undefined', `${locale}: subtitle is the string undefined`)
  }
  assert.equal(kanadeOnlineTexts('en').panel.subtitle, 'Service settings, separate account')
  assert.equal(kanadeOnlineTexts('zh-CN').panel.subtitle, '服务设置、账号独立')
})

test('the scope of the two ways in is written where the panel shows it: the companion approves, Foundation takes the PIN', () => {
  for (const locale of ['zh-CN', 'en']) {
    const scope = kanadeOnlineTexts(locale).note.scope
    assert.equal(typeof scope, 'string')
    assert.match(scope, /Core account|Core 账号/, `${locale}: separates local Core account`)
    assert.match(scope, /PIN/, `${locale}: names the native PIN`)
  }
  const panel = readFileSync(new URL('../components/kanade/KanadeOnlinePanel.vue', import.meta.url), 'utf8')
  assert.match(panel, /T\.note\.scope/, 'the scope note is drawn')
})

test('the authenticated Web shell embeds the view and uses the existing PIN flow', () => {
  const shell = readFileSync(new URL('../views/WebShell.vue', import.meta.url), 'utf8')
  const view = readFileSync(new URL('../views/OnlineMode.vue', import.meta.url), 'utf8')
  assert.match(shell, /'online-mode': \{ rail: 'online-mode'/)
  assert.match(shell, /\{ id: 'online-mode', icon: 'public'/)
  assert.match(shell, /BAR_GROUP = \{[^}]*'online-mode': 'online-mode'/)
  assert.match(shell, /\[by\('overview'\), by\('stream'\), by\('online-mode'\)/)
  assert.match(view, /apiJson\('\/api\/tray\/state'/)
  assert.match(view, /apiJson\('\/api\/config'/)
  assert.match(view, /target="_blank"[\s\S]*rel="noopener noreferrer"/)
  assert.match(view, /kanadePortalUrl\(savedServiceUrl\.value\)/)
  assert.match(view, /shell\.nav\.go\('pin'\)/)
  assert.doesNotMatch(view, /local-auth\.token|X-Sunshine-Local-Token|http:\/\/|shell\.open|href="[^"]*draftServiceUrl/)
})

test('the row of the page takes its second line from the page itself, through the one helper both lists use', () => {
  const shell = readFileSync(new URL('../views/WebShell.vue', import.meta.url), 'utf8')
  // the page names its own line: the settings model has no row for it, so nothing else can supply one
  assert.match(shell, /'online-mode': \{[^\n]*subtitle: \(locale\) => kanadeOnlineTexts\(locale\)\.panel\.subtitle/)
  // one resolver for the list pane and the compact hub, and neither reads the model's line directly
  assert.match(shell, /const pageLine = \(id, p\) => \(typeof p\?\.subtitle === 'function'/)
  assert.match(shell, /text: pageLine\(pid, p\)/)
  assert.match(shell, /: pageLine\(id, p\) \}\)\)/)
  assert.doesNotMatch(shell, /text: settingsList\.lines\.value\[ROW_OF_PAGE\[/)
})

test('service address accepts only a canonical HTTPS origin and account link comes from its saved origin', () => {
  for (const valid of ['', 'https://kanade.example', 'https://KANade.example', 'https://kanade.example:8443', 'https://127.0.0.1:8000', 'https://[::1]:8443', 'https://kanade.example:443']) {
    assert.notEqual(normalizeKanadeServiceOrigin(valid), null, valid)
  }
  for (const invalid of [
    'kanade.example', 'HTTP://kanade.example', ' https://kanade.example', 'https://kanade.example ',
    'https://kanade.example/', 'https://kanade.example/account', 'https://user:pass@kanade.example',
    'https://kanade.example?next=x', 'https://kanade.example#account', 'https://kanade.example%2f.evil',
    'https://kanade.example.', 'https://KANade.example.', 'HTTPS://kanade.example',
    'https://kanade.example\\@evil.test', 'https://127.1', 'https://0177.0.0.1',
    'https://[::::]', 'https://kanade.example:0', 'https://kanade.example:65536',
    'https://kanade.example:443/',
  ]) assert.equal(isKanadeServiceOrigin(invalid), false, invalid)

  assert.equal(kanadePortalUrl(''), '')
  assert.equal(kanadePortalUrl('https://kanade.example:8443'), 'https://kanade.example:8443/')
  assert.equal(kanadePortalUrl('https://KANade.example'), 'https://kanade.example/')
  assert.equal(normalizeKanadeServiceOrigin('https://KANade.example:443'), 'https://kanade.example:443')
  assert.equal(kanadePortalUrl('https://kanade.example/'), '')
  assert.equal(kanadePortalUrl('https://KANade.example:443'), 'https://kanade.example:443/')
  // GET /api/config returns configuration fields as textual values, even
  // though POST /api/config/kanade accepts a JSON boolean and writes `true`.
  for (const stored of ['true', 'yes', 'enable', 'enabled', 'on', '1', true]) {
    assert.deepEqual(kanadeSettingsFromConfig({ kanade_enabled: stored, kanade_service_url: 'https://kanade.example' }), {
      enabled: true, serviceUrl: 'https://kanade.example',
    }, `persisted value ${String(stored)}`)
  }
  for (const unknown of ['false', 'disabled', 'no', '0', 'maybe', null, undefined]) {
    assert.equal(kanadeSettingsFromConfig({ kanade_enabled: unknown }).enabled, false, `unknown/false value ${String(unknown)}`)
  }
  assert.deepEqual(kanadeSettingsFromConfig({}), { enabled: false, serviceUrl: '' })
})

test('Kanade settings save uses the targeted route with exactly both fields and refuses unsupported Core', async () => {
  const calls = []
  const request = async (...args) => { calls.push(args); return { status: true } }
  assert.deepEqual(await saveKanadeSettings({ enabled: true, serviceUrl: 'https://kanade.example:8443' }, request), {
    enabled: true, serviceUrl: 'https://kanade.example:8443',
  })
  assert.deepEqual(calls, [[
    '/api/config/kanade',
    { method: 'POST', body: { kanade_enabled: true, kanade_service_url: 'https://kanade.example:8443' } },
  ]])

  const normalizedCalls = []
  await saveKanadeSettings({ enabled: true, serviceUrl: 'https://KANade.example:443' }, async (...args) => { normalizedCalls.push(args); return { status: true } })
  assert.deepEqual(normalizedCalls[0][1].body, { kanade_enabled: true, kanade_service_url: 'https://kanade.example:443' })

  await assert.rejects(saveKanadeSettings({ enabled: true, serviceUrl: '' }, request), /before enabling/)
  await assert.rejects(saveKanadeSettings({ enabled: false, serviceUrl: 'https://kanade.example/' }, request), /valid service origin/)
  await assert.rejects(saveKanadeSettings({ enabled: false, serviceUrl: '' }, async () => ({ status: 'true' })), /could not be saved/)
  await assert.rejects(saveKanadeSettings({ enabled: false, serviceUrl: '' }, async () => new Response('{}', { status: 200 })), /could not be saved/)
  await assert.rejects(saveKanadeSettings({ enabled: false, serviceUrl: '' }, async () => new Response('{}', { status: 404 })), {
    code: 'kanade_config_unsupported',
  })
  await assert.rejects(saveKanadeSettings({ enabled: false, serviceUrl: '' }, async () => { throw Object.assign(new Error('not found'), { status: 404 }) }), {
    code: 'kanade_config_unsupported',
  })

  // The successful write stores the two-key JSON body, and a subsequent Core
  // config snapshot returns the enabled field in its actual string form.
  const persisted = new Map()
  const roundTripRequest = async (path, init = {}) => {
    if (path === '/api/config/kanade') {
      const body = init.body
      assert.deepEqual(Object.keys(body).sort(), ['kanade_enabled', 'kanade_service_url'])
      persisted.set('kanade_enabled', body.kanade_enabled ? 'true' : 'false')
      persisted.set('kanade_service_url', body.kanade_service_url)
      return { status: true }
    }
    if (path === '/api/config') return Object.fromEntries(persisted)
    throw new Error(`Unexpected route ${path}`)
  }
  await saveKanadeSettings({ enabled: true, serviceUrl: 'https://kanade.example' }, roundTripRequest)
  assert.deepEqual(kanadeSettingsFromConfig(await roundTripRequest('/api/config')), {
    enabled: true, serviceUrl: 'https://kanade.example',
  })
})

test('HTTP decisions bind one operation to the exact draft or saved destination', async () => {
  const draft = 'http://100.91.3.95:51020', saved = 'http://other.test:80'
  const save = httpDestination('save', draft, saved), open = httpDestination('open', draft, saved)
  assert.equal(save.destination, draft)
  assert.equal(open.destination, `${saved}/`)
  assert.equal(consumeHttpDecision(save, false, draft, saved), null)
  assert.equal(consumeHttpDecision(open, false, draft, saved), null)
  assert.equal(consumeHttpDecision(save, true, `${draft}1`, saved), null)
  assert.equal(consumeHttpDecision(open, true, draft, 'http://other.test:81'), null)
  assert.deepEqual(consumeHttpDecision(open, true, draft, saved), open)
  assert.equal(httpDestination('open', draft, ''), null)
  assert.equal(httpDestination('save', 'https://other.test', saved), null)
  const requests = [], send = async (...args) => { requests.push(args); return { status: true } }
  for (const confirmedHttpOrigin of [undefined, saved]) {
    await assert.rejects(saveKanadeSettings({ enabled: true, serviceUrl: draft, confirmedHttpOrigin }, send), /Confirm/)
  }
  assert.equal(requests.length, 0)
  await saveKanadeSettings({ enabled: true, serviceUrl: draft, confirmedHttpOrigin: consumeHttpDecision(save, true, draft, saved).origin }, send)
  assert.deepEqual(requests, [['/api/config/kanade', { method: 'POST', body: { kanade_enabled: true, kanade_service_url: draft } }]])
  for (const bad of ['http://x/y', 'http://x?token=a', 'http://user@x', 'http://127.1', 'http://x:0']) assert.equal(normalizeKanadeServiceOrigin(bad), null)
})

test('the real apiJson transport receives the exact payload and requires HTTP success plus status:true', async () => {
  const originalFetch = globalThis.fetch
  const requests = []
  globalThis.fetch = async (path, init = {}) => {
    requests.push({ path, init })
    return new Response(JSON.stringify({ status: true }), { status: 200, headers: { 'content-type': 'application/json' } })
  }
  try {
    await saveKanadeSettings({ enabled: true, serviceUrl: 'https://kanade.example:8443' })
    assert.equal(requests.length, 1)
    assert.equal(requests[0].path, '/api/config/kanade')
    assert.equal(requests[0].init.method, 'POST')
    assert.equal(requests[0].init.headers.get('Content-Type'), 'application/json')
    assert.deepEqual(JSON.parse(requests[0].init.body), {
      kanade_enabled: true,
      kanade_service_url: 'https://kanade.example:8443',
    })

    globalThis.fetch = async () => new Response(JSON.stringify({ status: false, error: 'unsupported' }), { status: 200 })
    await assert.rejects(saveKanadeSettings({ enabled: false, serviceUrl: '' }), /unsupported/)
    globalThis.fetch = async () => new Response('{}', { status: 404 })
    await assert.rejects(saveKanadeSettings({ enabled: false, serviceUrl: '' }), { code: 'kanade_config_unsupported' })
  } finally {
    globalThis.fetch = originalFetch
  }
})
