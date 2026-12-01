// The online mode of the host, contract version 1: a pure read of the one optional object the host may publish in the
// answer it already sends to a page of this origin, GET /api/tray/state. Nothing in this file calls the host, starts a
// program, opens a socket or holds a secret: the shell runs the intents and this file only reads, projects and names.
//
// ---- the wire contract (what the Core producer must send) ------------------------------------------------
//
// GET /api/tray/state -> an object that already holds protocol_version, capabilities, status, sessions, vdd …
//
//   "capabilities": ["state-v1", "events-v1", …, "kanade-v1"]     // the feature is advertised here, on its own
//   "kanade": {                                                   // the optional state, version 1
//     "version": 1,                                               // strict; any other number, or none, is not read
//     "updated_at_ms": 1764153600123,                             // strict positive safe integer, epoch ms, never a string
//     "component": "available",                                   // available | disabled | missing | incompatible | unavailable
//     "registration": "registered",                               // registered | unregistered
//     "control": "online",                                        // online | offline | unreachable
//     "pending_count": 2,                                         // strict non-negative safe integer; no list, no ids
//     "transport": "protected",                                   // standby | protected
//     "connection_authorized": true,                              // boolean
//     "native_paired": true,                                      // boolean
//     "streaming": false                                          // boolean, about the connection this state describes
//   }
//
// Two independent gates, both required: `capabilities` must contain `kanade-v1`, and `kanade.version` must be 1. Either
// one missing is `unsupported` with its own reason, so a host that is too old (`no_capability`) reads differently from a
// host that promises the feature and sends something else (`capability_missing`, `state_missing`, `invalid`, `version`).
//
// `connection_authorized`, `native_paired` and `streaming` describe ONE connection — the Kanade connection this state is
// about. They are never derived from the host's native client list or its running sessions: a host that does not report
// them leaves them `unknown`, and an unknown is drawn as unknown.
//
// ---- freshness while the page stays open ----------------------------------------------------------------
//
// `updated_at_ms` is the host's own moment for the values. A read is kept for at most KANADE_ONLINE_MAX_AGE_MS; past that
// the values are dropped rather than shown as current (a stale row would look like a live one). While the panel is open the
// view re-reads on a bounded interval (KANADE_ONLINE_REFRESH_MS) and calls expireKanadeOnlineState() between reads, so a
// page left open for an hour cannot show an hour-old "online". A failed read is `unavailable`, which is a different
// sentence from `unsupported`.

export const KANADE_ONLINE_VERSION = 1
export const KANADE_ONLINE_CAPABILITY = 'kanade-v1'
/** The one property of the tray state that carries this contract. */
export const KANADE_ONLINE_STATE_KEY = 'kanade'
/** A read older than this is not shown as current. */
export const KANADE_ONLINE_MAX_AGE_MS = 120_000
/** How often an open panel re-reads, so the freshness above is checked with something to re-check. */
export const KANADE_ONLINE_REFRESH_MS = 30_000

/** The rows of the panel, in reading order; a tray port draws the same ones. */
export const KANADE_ONLINE_ROW_IDS = Object.freeze(['component', 'registration', 'control', 'pending', 'transport', 'connection', 'pairing', 'streaming'])
/** The host-only intents the panel can emit; account sign-in belongs to the page, not this status-only component. */
export const KANADE_ONLINE_ACTION_IDS = Object.freeze(['refresh', 'companion', 'user_center', 'native_pin'])

const COMPONENT_LEVELS = new Set(['available', 'disabled', 'missing', 'incompatible', 'unavailable'])
const REGISTRATION_LEVELS = new Set(['registered', 'unregistered'])
const CONTROL_LEVELS = new Set(['online', 'offline', 'unreachable'])
const TRANSPORT_LEVELS = new Set(['standby', 'protected'])

const TONE_OF = Object.freeze({
  available: 'ok',
  registered: 'ok',
  online: 'ok',
  authorized: 'ok',
  paired: 'ok',
  active: 'ok',
  protected: 'ok',
  none: 'ok',
  count: 'info',
  disabled: 'tertiary',
  standby: 'tertiary',
  unregistered: 'tertiary',
  not_authorized: 'tertiary',
  unpaired: 'tertiary',
  idle: 'tertiary',
  unknown: 'tertiary',
  missing: 'warn',
  incompatible: 'warn',
  offline: 'warn',
  unreachable: 'warn',
  unavailable: 'warn',
  unsupported: 'warn',
  stale: 'warn',
})

/** Only a warning or an error needs a glyph beside its chip: the tone already carries the rest. */
const ICON_OF_TONE = Object.freeze({ warn: 'warning', error: 'error' })

const isRecord = (value) => !!value && typeof value === 'object' && !Array.isArray(value)

/** One level of a closed set, or `unknown`: a word this build does not know is not turned into a state. */
const levelOf = (value, allowed) => (typeof value === 'string' && allowed.has(value) ? value : 'unknown')

/** A proof carried only by an actual boolean: `true`/`false` prove, anything else is unknown. */
const proofOf = (value, whenTrue, whenFalse) => (value === true ? whenTrue : value === false ? whenFalse : 'unknown')

/** The exact numeric field of the pending requests: a count, never a list of ids. */
const pendingCountOf = (value) => (Number.isSafeInteger(value) && value >= 0 ? value : null)

/** The host's moment for the values: a positive safe integer, with no coercion — a string or a bool is not a time. */
const timestampOf = (value) => (Number.isSafeInteger(value) && value > 0 ? value : null)

const toneOf = (level) => TONE_OF[level] || 'tertiary'
const iconOf = (tone) => ICON_OF_TONE[tone]

/** The state that has no readable data, only a reason. */
const absentState = (presence, reason, readAtMs) => ({ presence, reason, version: 0, updatedAtMs: null, readAtMs, data: null })

/**
 * Reads the online-mode state out of a tray state answer. Pure: the same arguments give the same result.
 *
 * @param {unknown} trayState the object GET /api/tray/state returned, or null once the call failed
 * @param {object} [options]
 * @param {number} [options.now] the moment of the read, for the age check
 * @param {number} [options.maxAgeMs] how old the host's values may be and still be shown
 * @param {string} [options.failure] why there is no answer (`read`, `timeout`, `status`); it only names the reason
 * @returns {{presence:'supported'|'unsupported'|'unavailable'|'stale', reason:string, version:number,
 *            updatedAtMs:number|null, readAtMs:number, data:object|null}}
 */
export function readKanadeOnlineState(trayState, options = {}) {
  const now = Number.isFinite(options.now) ? options.now : Date.now()
  const maxAgeMs = Number.isFinite(options.maxAgeMs) ? options.maxAgeMs : KANADE_ONLINE_MAX_AGE_MS

  if (options.failure) return absentState('unavailable', String(options.failure), now)
  if (!isRecord(trayState)) return absentState('unavailable', 'read', now)

  const advertised = Array.isArray(trayState.capabilities) && trayState.capabilities.includes(KANADE_ONLINE_CAPABILITY)
  const raw = trayState[KANADE_ONLINE_STATE_KEY]
  const present = raw !== undefined && raw !== null

  // The two gates are independent, so each failure keeps its own name.
  if (!advertised && !present) return absentState('unsupported', 'no_capability', now)
  if (present && !advertised) return absentState('unsupported', 'capability_missing', now)
  if (!present) return absentState('unsupported', 'state_missing', now)
  if (!isRecord(raw)) return absentState('unsupported', 'invalid', now)
  if (raw.version !== KANADE_ONLINE_VERSION) return absentState('unsupported', 'version', now)

  const updatedAtMs = timestampOf(raw.updated_at_ms)
  if (updatedAtMs === null) return absentState('unsupported', 'invalid_timestamp', now)
  // A clock that runs the other way is as untrustworthy as a late answer; both leave the age unproven.
  if (Math.abs(now - updatedAtMs) > maxAgeMs) return absentState('stale', 'stale', now)

  const data = Object.freeze({
    component: levelOf(raw.component, COMPONENT_LEVELS),
    registration: levelOf(raw.registration, REGISTRATION_LEVELS),
    control: levelOf(raw.control, CONTROL_LEVELS),
    pendingCount: pendingCountOf(raw.pending_count),
    transport: levelOf(raw.transport, TRANSPORT_LEVELS),
    connectionAuthorized: proofOf(raw.connection_authorized, 'authorized', 'not_authorized'),
    nativePaired: proofOf(raw.native_paired, 'paired', 'unpaired'),
    streaming: proofOf(raw.streaming, 'active', 'idle'),
  })

  return { presence: 'supported', reason: 'ok', version: KANADE_ONLINE_VERSION, updatedAtMs, readAtMs: now, data }
}

/**
 * The same state as it stands at `now`: a supported state whose values have aged past the limit becomes `stale`, and its
 * values are dropped with it. The view calls this between reads so a panel left open cannot keep showing old values.
 */
export function expireKanadeOnlineState(state, now, maxAgeMs = KANADE_ONLINE_MAX_AGE_MS) {
  if (state?.presence !== 'supported' || !state.data) return state
  const moment = Number.isFinite(now) ? now : Date.now()
  const ageOfRead = moment - Number(state.readAtMs)
  const ageOfValues = state.updatedAtMs === null ? Infinity : moment - Number(state.updatedAtMs)
  if (ageOfRead <= maxAgeMs && ageOfValues <= maxAgeMs) return state
  return absentState('stale', 'aged_out', moment)
}

/** The row of one level: its id, the level itself, the chip tone and, for a tone that needs one, the icon. */
function rowOf(id, level, extra = {}) {
  const tone = toneOf(level)
  return { id, level, tone, icon: iconOf(tone), ...extra }
}

/**
 * What the panel lists. A state that could not be read is one row saying so: the eight fields of an unreadable payload
 * are not drawn as eight unknowns, which would look like eight answers.
 */
export function kanadeOnlineRows(state) {
  const presence = state?.presence
  if (presence !== 'supported' || !state?.data) return [rowOf('presence', presence || 'unavailable')]
  const data = state.data
  return [
    rowOf('component', data.component),
    rowOf('registration', data.registration),
    rowOf('control', data.control),
    data.pendingCount === null
      ? rowOf('pending', 'unknown')
      : rowOf('pending', data.pendingCount > 0 ? 'count' : 'none', { count: data.pendingCount }),
    rowOf('transport', data.transport),
    rowOf('connection', data.connectionAuthorized),
    rowOf('pairing', data.nativePaired),
    rowOf('streaming', data.streaming),
  ]
}

/**
 * What the host status panel offers. Account sign-in is not a host action and is rendered from persisted config elsewhere.
 * Refresh always works; the native PIN stays enabled whatever the online state is.
 *
 * @param {object} [options]
 * @param {object|null} [options.state] what readKanadeOnlineState (or expireKanadeOnlineState) returned
 * @param {boolean} [options.busy] a read is in flight
 * @param {object} [options.handlers] host-provided trusted actions
 */
export function kanadeOnlineActions(options = {}) {
  const { state, handlers = {} } = options
  const blocked = { unsupported: 'unsupported_host', unavailable: 'state_unreadable', stale: 'state_stale' }[state?.presence]
    || (state?.data?.component && !['available', 'unknown'].includes(state.data.component) ? 'component_unavailable' : '')
    || (['offline', 'unreachable'].includes(state?.data?.control) ? 'control_offline' : '')
  const program = (id, handler) => {
    const reason = blocked || (typeof handlers?.[handler] === 'function' ? '' : 'no_handler')
    return { id, enabled: !reason, reason }
  }
  return [
    { id: 'refresh', enabled: options.busy !== true, reason: options.busy === true ? 'busy' : '' },
    program('companion', 'companion'),
    program('user_center', 'userCenter'),
    { id: 'native_pin', enabled: true, reason: '' },
  ]
}

// ---- the labels: EN and zh-CN, here, so no shared locale file has to carry them ----

const EN = {
  panel: {
    title: 'Online mode',
    /** The second line of the row in the compact navigation: identity and sign-in are not the same. */
    subtitle: 'Service settings, separate account',
    description: 'Kanade authorization does not replace the native Sunshine PIN.',
  },
  sidebar: { label: 'Online mode' },
  hostPhase: { unsupported: 'This Core does not include host setup. Update Core and try again.', disabled: 'Enable and save online mode to set up this host.', consent_required: 'Allow this Core to connect to the saved HTTP server.', unbound: 'This host is signed out.', authorizing: 'Waiting for approval in the Kanade portal…', offline: 'Host signed in; connector offline.', online: 'Host connector online. This does not mean a stream is running.', error: 'Could not verify host status. Refresh and try again.' },
  settings: {
    title: 'Kanade service',
    description: 'Enter the address of your independently hosted Kanade server. Use HTTPS whenever possible. You do not need to install the server on the Sunshine host. Local network streaming works without Kanade.',
    saved: 'Saved settings',
    savedMode: 'Saved mode',
    mode: 'Online mode',
    enabled: 'Enabled',
    disabled: 'Disabled',
    serviceUrl: 'Kanade service address',
    httpOpen: 'Open Kanade portal over HTTP…',
    httpTitle: 'Use an unencrypted address?',
    httpRisk: 'HTTP does not protect traffic to this destination. Others on the network may read or change it, including login details. Sign-in may require HTTPS. Continue only if you trust this network and server.',
    continueSave: 'Save this HTTP address',
    continueOpen: 'Open this HTTP page',
    serviceUrlHint: 'Enter an origin only, such as https://kanade.example:8443. Do not add a path or trailing slash.',
    save: 'Save settings',
    saving: 'Saving…',
    savedNotice: 'Kanade settings saved.',
    login: 'Open Kanade portal',
    noLogin: 'Save a valid service address to open the portal.',
    accountHint: 'The portal opens on the saved server. Signing in alone does not bind this host.',
    hostBusy: 'Updating host setup…', hostFailure: 'Core could not complete that action. Refresh the host status and try again.',
    allowHttp: 'Allow HTTP for this Kanade address', connectorHttpRisk: 'HTTP sends tokens and any add password in plaintext. Someone on the network could read or change them or substitute the peer device public key returned by Kanade. Core trusts that key without a separate fingerprint check. Streaming media is still encrypted. This permission applies only to the displayed address and is cleared when Core restarts, the connector settings change, or the account is signed out or revoked.',
    startAuthorization: 'Sign in to Kanade', openAuthorization: 'Open Kanade authorization', matchAuthorizationCode: 'Approve only if Kanade shows this matching code:', logout: 'Sign out of Kanade', deviceCode: 'Device code for clients', rotate: 'Rotate device code', addPassword: 'Set device-add password', approve: 'Approve request', deny: 'Deny request', confirmHostAction: 'Confirm this change for the item shown below.',
    setupTitle: 'Connect this Sunshine host',
    runtimeTitle: 'Host and connection status',
    connector: 'Host connector process',
    loadFailed: 'Could not read the saved settings from Core.',
    unsupported: 'This Core does not support Kanade settings. Nothing was saved.',
    saveFailed: 'Kanade settings could not be saved. Nothing was changed.',
    invalidUrl: 'Enter an https:// or http:// address with no path, credentials, query, fragment, whitespace, or percent escapes.',
    urlRequired: 'Enter a service address before enabling online mode.',
  },
  presence: {
    supported: 'The host reports an online state.',
    unsupported: 'This host does not offer an online state this panel can read.',
    unavailable: 'The online state cannot be read right now.',
    stale: 'The last online state has aged out, so none of its values are shown.',
  },
  field: {
    component: 'Kanade component',
    registration: 'Host registration with Kanade',
    control: 'Connection to the Kanade service',
    pending: 'Pending requests',
    transport: 'Transport',
    connection: 'Kanade connection',
    pairing: 'Native pairing',
    streaming: 'Streaming',
  },
  component: {
    available: 'Ready',
    disabled: 'Disabled',
    missing: 'Not installed',
    incompatible: 'Incompatible version',
    unavailable: 'Not usable',
    unknown: 'Unknown',
  },
  registration: { registered: 'Registered', unregistered: 'Not registered', unknown: 'Unknown' },
  control: { online: 'Online', offline: 'Offline', unreachable: 'Unreachable', unknown: 'Unknown' },
  pending: { none: 'None', count: '{count}', unknown: 'Unknown' },
  transport: { standby: 'Standby', protected: 'Protected path ready', unknown: 'Unknown' },
  connection: { authorized: 'Authorized', not_authorized: 'Not authorized', unknown: 'Unknown' },
  pairing: { paired: 'Paired', unpaired: 'Not paired', unknown: 'Not reported' },
  streaming: { active: 'Streaming now', idle: 'Not streaming', unknown: 'Not reported' },
  action: {
    refresh: 'Refresh',
    native_pin: 'Enter native PIN',
  },
  action_reason: {
    busy: 'Reading the state from the host.',
  },
  note: {
    per_connection: 'The Kanade connection, native pairing and streaming above describe this connection only; they are not taken from the host’s client list or its running sessions.',
    scope: 'Kanade account login is separate from the local Core account. Cloud approval and the native Sunshine PIN are different steps.',
    absence: 'You can still use the native PIN and connect over your local network.',
  },
}

const ZH = {
  panel: {
    title: '在线模式',
    /** The second line of the row in the compact navigation: identity and sign-in are not the same. */
    subtitle: '服务设置、账号独立',
    description: 'Kanade 授权不能代替 Sunshine 原生 PIN。',
  },
  sidebar: { label: '在线模式' },
  hostPhase: { unsupported: '此版本的 Core 不支持主机登录，请更新 Core 后再试。', disabled: '启用并保存在线模式后，就可以设置此主机。', consent_required: '请允许当前 Core 进程连接已保存的 HTTP 服务器。', unbound: '此主机尚未登录。', authorizing: '正在等待 Kanade 门户授权…', offline: '主机已登录，连接程序离线。', online: '主机连接程序在线，不代表正在串流。', error: '无法确认主机状态，请刷新后再试。' },
  settings: {
    title: 'Kanade 在线服务',
    description: '填写独立部署的 Kanade 服务器地址，建议使用 HTTPS。Sunshine 主机不需要安装 Kanade 服务端；仅在局域网串流时，无需启用在线模式。',
    saved: '已保存的设置',
    savedMode: '已保存的模式',
    mode: '在线模式',
    enabled: '已启用',
    disabled: '已关闭',
    serviceUrl: 'Kanade 服务地址',
    httpOpen: '通过 HTTP 打开 Kanade 门户…',
    httpTitle: '要使用未加密的地址吗？',
    httpRisk: 'HTTP 不保护发往此地址的数据。同一网络中的其他人可能读取或篡改传输内容，包括登录信息。账号登录也可能要求 HTTPS。请确认你信任这个网络和服务器。',
    continueSave: '仍保存此 HTTP 地址',
    continueOpen: '仍打开此 HTTP 页面',
    serviceUrlHint: '只填写站点来源，例如 https://kanade.example:8443；不要填写路径或末尾斜杠。',
    save: '保存设置',
    saving: '正在保存…',
    savedNotice: 'Kanade 设置已保存。',
    login: '打开 Kanade 门户',
    noLogin: '保存有效的服务地址后，即可打开门户。',
    accountHint: '门户会在已保存的服务器上打开。仅登录账号不会绑定主机。',
    hostBusy: '正在更新主机设置…', hostFailure: 'Core 未能完成操作。请刷新主机状态后再试。',
    allowHttp: '允许对此 Kanade 地址使用 HTTP', connectorHttpRisk: 'HTTP 会以明文发送令牌和添加设备密码。网络中的其他人可能读取或篡改这些信息，或替换 Kanade 返回的对端设备公钥。Core 会直接信任返回的公钥，不另行核对指纹。串流媒体仍然加密。许可仅适用于所显示的地址，Core 重启、连接设置变更、账号退出登录或绑定被撤销后失效。',
    startAuthorization: '登录 Kanade', openAuthorization: '打开 Kanade 授权页面', matchAuthorizationCode: '请确认 Kanade 页面上的代码与此代码一致，再批准授权：', logout: '退出 Kanade 登录', deviceCode: '客户端添加设备用的设备码', rotate: '更换设备码', addPassword: '设置添加设备密码', approve: '批准申请', deny: '拒绝申请', confirmHostAction: '请确认要对下方项目执行此操作。',
    setupTitle: '连接这台 Sunshine 主机',
    runtimeTitle: '主机与连接状态',
    connector: '主机连接程序',
    loadFailed: '无法从 Core 读取已保存的设置。',
    unsupported: '此版本的 Core 不支持 Kanade 设置；没有保存任何内容。',
    saveFailed: 'Kanade 设置保存失败；没有更改配置。',
    invalidUrl: '请输入以 https:// 或 http:// 开头的服务地址；不要包含路径、账号密码、查询参数、片段、空白或百分号转义。',
    urlRequired: '启用在线模式前，请先填写服务地址。',
  },
  presence: {
    supported: '主机报告了在线状态。',
    unsupported: '当前主机没有提供本面板能读取的在线状态。',
    unavailable: '暂时读不到在线状态。',
    stale: '上一次在线状态已经过期，因此不显示它的任何一项数值。',
  },
  field: {
    component: 'Kanade 组件',
    registration: '主机在 Kanade 的注册状态',
    control: '与 Kanade 服务的连接',
    pending: '待处理请求',
    transport: '传输',
    connection: 'Kanade 连接',
    pairing: '原生配对',
    streaming: '串流',
  },
  component: {
    available: '正常',
    disabled: '已禁用',
    missing: '未安装',
    incompatible: '版本不兼容',
    unavailable: '不可用',
    unknown: '未知',
  },
  registration: { registered: '已登记', unregistered: '未登记', unknown: '未知' },
  control: { online: '在线', offline: '离线', unreachable: '不可达', unknown: '未知' },
  pending: { none: '没有', count: '{count} 项', unknown: '未知' },
  transport: { standby: '待命', protected: '受保护路径已就绪', unknown: '未知' },
  connection: { authorized: '已获授权', not_authorized: '未获授权', unknown: '未知' },
  pairing: { paired: '已配对', unpaired: '未配对', unknown: '主机未报告' },
  streaming: { active: '正在串流', idle: '没有串流', unknown: '主机未报告' },
  action: {
    refresh: '刷新',
    native_pin: '输入原生 PIN',
  },
  action_reason: {
    busy: '正在从主机读取状态。',
  },
  note: {
    per_connection: '上面的 Kanade 连接、原生配对和串流只描述这一个连接，不取自主机的客户端列表或正在运行的会话。',
    scope: 'Kanade 服务账号与本机 Core 账号相互独立。云端授权和 Sunshine 原生 PIN 配对也是不同步骤。',
    absence: '你仍可使用原生 PIN，在局域网内连接。',
  },
}

/** The labels of the panel in the language the panel shows: Chinese for a Chinese locale, English for every other one. */
export function kanadeOnlineTexts(locale) {
  return /^zh/i.test(String(locale || 'en')) ? ZH : EN
}

/**
 * One label by its dotted key (`field.component`, `component.missing`, `action.native_pin`), with `{name}` placeholders
 * filled from `params`. A key that is not there comes back as the key itself, which is visible without throwing.
 */
export function kanadeOnlineText(texts, key, params = {}) {
  const value = String(key || '').split('.').reduce((node, part) => (node && typeof node === 'object' ? node[part] : undefined), texts)
  if (typeof value !== 'string') return String(key || '')
  return value.replace(/\{(\w+)\}/g, (match, name) => (params[name] === undefined || params[name] === null ? match : String(params[name])))
}

/** The value text of one row: a count row reads its number, every other one its level. */
export function kanadeOnlineRowText(texts, row) {
  if (!row) return ''
  if (row.id === 'presence') return kanadeOnlineText(texts, `presence.${row.level}`)
  if (row.id === 'pending') return kanadeOnlineText(texts, `pending.${row.level === 'count' ? 'count' : row.level}`, { count: row.count ?? 0 })
  return kanadeOnlineText(texts, `${row.id}.${row.level}`)
}
