import { apiJson } from './apiFetch.js'
import { normalizeKanadeServiceOrigin } from './kanadeConfig.js'

const phases = ['unsupported', 'disabled', 'consent_required', 'unbound', 'prepared', 'binding', 'offline', 'online', 'error']
export async function readKanadeHost(saved, request = apiJson) {
  try {
    const data = await request('/api/kanade/host/status', { cache: 'no-store' })
    if (data?.supported === false || data?.phase === 'unsupported' || data?.error === 'unsupported') return { phase: 'unsupported' }
    if (data?.ok !== true || data.supported !== true || typeof data.enabled !== 'boolean' || !phases.includes(data.phase)) return { phase: 'error' }
    if (normalizeKanadeServiceOrigin(data.origin) !== normalizeKanadeServiceOrigin(saved)) return { phase: 'error' }
    const text = (value) => typeof value === 'string' ? value : ''
    return { phase: data.phase, enabled: data.enabled, publicKey: text(data.public_key), deviceCode: text(data.device_code), pending: Array.isArray(data.pending) ? data.pending.filter((item) => typeof item?.id === 'string' && item.id && typeof item.label === 'string').map(({ id, label }) => ({ id, label })) : [] }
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
