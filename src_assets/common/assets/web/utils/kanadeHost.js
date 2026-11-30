import { apiJson } from './apiFetch.js'
import { normalizeKanadeServiceOrigin } from './kanadeConfig.js'

const phases = ['unsupported', 'disabled', 'consent_required', 'unbound', 'authorizing', 'offline', 'online', 'error']
const validCode = (code) => typeof code === 'string' && /^[A-Za-z0-9_-]{1,32}$/.test(code)

export function kanadeAuthorizationUrl(saved, host, now = Date.now()) {
  const origin = normalizeKanadeServiceOrigin(saved)
  if (!origin || host?.phase !== 'authorizing' || !host.enabled || !validCode(host.userCode) ||
      !Number.isSafeInteger(host.grantExpiresAt) || host.grantExpiresAt * 1000 <= now) return ''
  return `${origin}/authorize?code=${encodeURIComponent(host.userCode)}`
}
export async function readKanadeHost(saved, request = apiJson) {
  try {
    const data = await request('/api/kanade/host/status', { cache: 'no-store' })
    if (data?.supported === false || data?.phase === 'unsupported' || data?.error === 'unsupported') return { phase: 'unsupported' }
    if (data?.ok !== true || data.supported !== true || typeof data.enabled !== 'boolean' || !phases.includes(data.phase)) return { phase: 'error' }
    if (normalizeKanadeServiceOrigin(data.origin) !== normalizeKanadeServiceOrigin(saved)) return { phase: 'error' }
    const text = (value) => typeof value === 'string' ? value : ''
    return { phase: data.phase, enabled: data.enabled, signedIn: data.signed_in === true,
      userCode: data.phase === 'authorizing' && validCode(data.user_code) ? data.user_code : '',
      grantExpiresAt: data.grant_expires_at, deviceCode: ['offline', 'online'].includes(data.phase) ? text(data.device_code) : '',
      pending: Array.isArray(data.pending) ? data.pending.filter((item) => typeof item?.id === 'string' && item.id && typeof item.label === 'string').map(({ id, label }) => ({ id, label })) : [] }
  } catch (error) {
    return { phase: [404, 405].includes(error?.status) || error?.data?.error === 'unsupported' ? 'unsupported' : 'error' }
  }
}

export async function actOnKanadeHost(action, params, request = apiJson) {
  try {
    const data = await request('/api/kanade/host/action', { method: 'POST', body: { action, params } })
    return data?.supported === false || data?.phase === 'unsupported' || data?.error === 'unsupported' ? 'unsupported' : data?.ok === true ? 'ok' : 'error'
  } catch (error) {
    return [404, 405].includes(error?.status) || error?.data?.error === 'unsupported' ? 'unsupported' : 'error'
  }
}
