import { apiJson } from './apiFetch.js'

// Keep the form's grammar narrower than URL(): URL() helpfully fixes malformed
// input (IPv4 shorthand, encoded hosts, default ports, and so on), but a saved
// service origin must be exactly the origin the user entered.
const DNS_LABEL = /^[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?$/i
const AUTHORITY = /^(?<host>\[[0-9a-f:.]+\]|[a-z0-9.-]+)(?::(?<port>[0-9]+))?$/i
/** Normalize to Core's persisted spelling, or null if it is not a valid service origin. */
export function normalizeKanadeServiceOrigin(value) {
  if (typeof value !== 'string' || value !== value.trim() || value.includes('%') || value.includes('\\') || /[\s?#@]/.test(value)) return null
  if (value === '') return ''
  const scheme = value.startsWith('https://') ? 'https:' : value.startsWith('http://') ? 'http:' : null
  if (!scheme) return null
  const match = AUTHORITY.exec(value.slice(scheme.length + 2))
  if (!match) return null

  const { host, port } = match.groups
  if (host.startsWith('[')) {
    // URL() checks the complete bracketed IPv6 literal; this grammar excludes
    // IPvFuture, zone identifiers and other forms Core does not accept.
    if (!/^[0-9a-f:.]+$/i.test(host.slice(1, -1)) || !host.includes(':')) return null
  }
  if (port !== undefined) {
    const number = Number(port)
    if (!Number.isSafeInteger(number) || number < 1 || number > 65535) return null
  }

  const normalizedHost = host.toLowerCase()
  if (host.startsWith('[')) {
    if (!host.endsWith(']')) return null
  } else {
    if (host.length > 253 || host.startsWith('.') || host.endsWith('.') || host.includes('..')) return null
    const labels = host.split('.')
    if (!labels.every((label) => DNS_LABEL.test(label))) return null

    // Numeric hostnames are accepted only as canonical dotted-decimal IPv4.
    // This prevents URL's legacy shorthand forms (for example 127.1 or octal)
    // from pointing somewhere other than the spelling the user supplied.
    if (labels.every((label) => /^\d+$/.test(label))) {
      if (labels.length !== 4 || labels.some((label) => (label.length > 1 && label.startsWith('0')) || Number(label) > 255)) return null
    }
  }

  try {
    const normalized = `${scheme}//${normalizedHost}${port === undefined ? '' : `:${port}`}`
    const parsed = new URL(normalized)
    if (parsed.protocol !== scheme || parsed.username || parsed.password || parsed.pathname !== '/' || parsed.search || parsed.hash) return null
    if (normalizedHost.startsWith('[') ? !parsed.hostname.startsWith('[') : parsed.hostname !== normalizedHost) return null
    const effectivePort = parsed.port ? Number(parsed.port) : scheme === 'https:' ? 443 : 80
    if (port !== undefined && effectivePort !== Number(port)) return null
    return normalized
  } catch {
    return null
  }
}

/** Validate an origin; empty is valid only as the disabled/unconfigured value. */
export const isKanadeServiceOrigin = (value) => normalizeKanadeServiceOrigin(value) !== null

// A confirmation applies to one operation and destination only. No stored exception or fallback.
export function httpDestination(action, draft, saved) {
  const origin = normalizeKanadeServiceOrigin(action === 'save' ? draft : action === 'open' ? saved : null)
  return origin?.startsWith('http://') ? { action, origin, destination: action === 'open' ? `${origin}/account` : origin } : null
}

export function consumeHttpDecision(decision, proceed, draft, saved) {
  if (!proceed || !decision) return null
  const current = httpDestination(decision.action, draft, saved)
  return current && current.destination === decision.destination ? current : null
}

/** Build the account login path from the persisted address only. */
export function kanadeAccountLoginUrl(savedOrigin) {
  const normalized = normalizeKanadeServiceOrigin(savedOrigin)
  return normalized ? `${normalized}/account` : ''
}

/** Read only the supported config values; unknown strings never turn the mode on. */
export function kanadeSettingsFromConfig(config) {
  const rawEnabled = config?.kanade_enabled
  const enabled = rawEnabled === true || ['true', 'yes', 'enable', 'enabled', 'on', '1'].includes(String(rawEnabled ?? '').trim().toLowerCase())
  return {
    enabled,
    serviceUrl: typeof config?.kanade_service_url === 'string' ? config.kanade_service_url : '',
  }
}

/**
 * One persistence boundary for Kanade settings. The targeted API accepts only
 * the two supported values, which avoids a full-config read/modify/write race.
 * Keep this boundary isolated so the transport contract can change in one place.
 */
export async function saveKanadeSettings({ enabled, serviceUrl, confirmedHttpOrigin }, request = apiJson) {
  if (typeof enabled !== 'boolean') throw new TypeError('Online mode must be enabled or disabled.')
  const normalizedServiceUrl = normalizeKanadeServiceOrigin(serviceUrl)
  if (normalizedServiceUrl === null) throw new TypeError('Enter a valid service origin without a path.')
  if (normalizedServiceUrl.startsWith('http://') && normalizedServiceUrl !== confirmedHttpOrigin) throw new TypeError('Confirm the HTTP destination first.')
  if (enabled && !normalizedServiceUrl) throw new TypeError('Enter the Kanade service address before enabling online mode.')

  let result
  try {
    const response = await request('/api/config/kanade', {
      method: 'POST',
      body: { kanade_enabled: enabled, kanade_service_url: normalizedServiceUrl },
    })
    if (response && typeof response.ok === 'boolean') {
      if (!response.ok) {
        const error = new Error([404, 405, 501].includes(response.status)
          ? 'This Core does not support Kanade settings.'
          : 'The Kanade settings could not be saved.')
        error.status = response.status
        error.code = [404, 405, 501].includes(response.status) ? 'kanade_config_unsupported' : 'kanade_config_save_failed'
        throw error
      }
      result = await response.json().catch(() => null)
    } else {
      result = response
    }
  } catch (error) {
    if ([404, 405, 501].includes(error?.status)) {
      const unsupported = new Error('This Core does not support Kanade settings.')
      unsupported.code = 'kanade_config_unsupported'
      throw unsupported
    }
    throw error
  }
  if (result?.status !== true) {
    throw new Error(typeof result?.error === 'string' ? result.error : 'The Kanade settings could not be saved.')
  }
  return { enabled, serviceUrl: normalizedServiceUrl }
}
