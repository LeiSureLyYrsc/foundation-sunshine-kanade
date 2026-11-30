<template>
  <div class="m-app m-root online-mode-page">
    <MPage :title="T.sidebar.label">
      <MSection :title="T.settings.title">
        <p class="kanade-settings__intro">{{ T.settings.description }}</p>
        <MBanner v-if="loadError" tone="error" icon="error">{{ loadError }}</MBanner>
        <MBanner v-if="saveError" tone="error" icon="error">{{ saveError }}</MBanner>
        <MBanner v-if="saved" tone="success" icon="check">{{ T.settings.savedNotice }}</MBanner>
        <MGroup>
          <MSwitchItem
            data-cfg="kanade_enabled"
            :model-value="draftEnabled"
            :title="T.settings.mode"
            :text="draftEnabled ? T.settings.enabled : T.settings.disabled"
            :disabled="loadingSettings || saving"
            @update:model-value="draftEnabled = $event"
          />
          <MFieldItem
            data-cfg="kanade_service_url"
            v-model="draftServiceUrl"
            type="url"
            :label="T.settings.serviceUrl"
            :supporting="T.settings.serviceUrlHint"
            :error="urlError"
            placeholder="https://kanade.example:8443"
            autocomplete="url"
            spellcheck="false"
            :disabled="loadingSettings || saving"
          />
        </MGroup>
        <div class="kanade-settings__actions">
          <MButton icon="save" :loading="saving" :disabled="!canSave" @click="requestSave">
            {{ saving ? T.settings.saving : T.settings.save }}
          </MButton>
          <a
            v-if="accountLoginUrl && !httpAccount"
            class="kanade-settings__login"
            :href="accountLoginUrl"
            target="_blank"
            rel="noopener noreferrer"
          >
            <MIcon name="open_in_new" />
            <span>{{ T.settings.login }}</span>
          </a>
          <MButton v-else-if="httpAccount" variant="tonal" icon="open_in_new" @click="askHttp(httpAccount)">{{ T.settings.httpOpen }}</MButton>
          <span v-else class="kanade-settings__no-login">{{ T.settings.noLogin }}</span>
        </div>
        <MFooter v-if="accountLoginUrl">{{ T.settings.accountHint }}</MFooter>
        <MFooter v-if="!loadingSettings && !loadError">{{ T.settings.saved }} · {{ T.settings.savedMode }}: {{ savedEnabled ? T.settings.enabled : T.settings.disabled }}</MFooter>
        <MFooter v-if="!loadingSettings && !loadError && savedServiceUrl">{{ T.settings.saved }} · {{ T.settings.serviceUrl }}: {{ savedServiceUrl }}</MFooter>
      </MSection>

      <MSection :title="T.settings.setupTitle">
        <MButton variant="tonal" :disabled="hostBusy" @click="refreshHost">{{ T.action.refresh }}</MButton>
        <p role="status">{{ hostBusy ? T.settings.hostBusy : T.hostPhase[host.phase] }}</p>
        <MBanner v-if="hostError" tone="error">{{ T.settings.hostFailure }}</MBanner>
        <template v-if="savedEnabled && savedServiceUrl && host.enabled">
          <MButton v-if="host.phase === 'consent_required' && httpAccount" :disabled="hostBusy" @click="askHost('consent-http')">{{ T.settings.allowHttp }}</MButton>
          <MButton v-if="host.phase === 'unbound'" :disabled="hostBusy" @click="runHost('prepare')">{{ T.settings.prepare }}</MButton>
          <template v-if="host.phase === 'prepared' && host.publicKey">
            <p>{{ T.settings.submitKey }}</p>
            <p><strong>{{ T.settings.publicKey }}</strong> <code class="kanade-key">{{ host.publicKey }}</code></p>
            <MButton variant="tonal" @click="copyKey">{{ T.settings.copyKey }}</MButton>
            <span role="status">{{ copyNotice }}</span>
            <form @submit.prevent="bindHost">
              <MFieldItem v-model="bindingCode" :label="T.settings.bindingCode" autocomplete="off" :disabled="hostBusy" />
              <MButton type="submit" :disabled="hostBusy || !bindingCode.trim()">{{ T.settings.bind }}</MButton>
            </form>
          </template>
          <p v-if="host.deviceCode && ['offline', 'online'].includes(host.phase)"><strong>{{ T.settings.deviceCode }}</strong> <code>{{ host.deviceCode }}</code></p>
          <template v-if="host.phase === 'online'">
            <MButton variant="tonal" :disabled="hostBusy" @click="askHost('rotate-code')">{{ T.settings.rotate }}</MButton>
            <MFieldItem v-model="addPassword" type="password" autocomplete="new-password" :label="T.settings.addPassword" :disabled="hostBusy" />
            <MButton variant="tonal" :disabled="hostBusy || !addPassword" @click="askHost('set-add-password')">{{ T.settings.addPassword }}</MButton>
            <MGroup v-if="host.pending.length">
              <MItem v-for="item in host.pending" :key="item.id" :title="item.label">
                <template #trail>
                  <MButton variant="tonal" :disabled="hostBusy" @click="askHost('approve', item)">{{ T.settings.approve }}</MButton>
                  <MButton variant="text" :disabled="hostBusy" @click="askHost('deny', item)">{{ T.settings.deny }}</MButton>
                </template>
              </MItem>
            </MGroup>
          </template>
        </template>
      </MSection>
      <MSection :title="T.settings.runtimeTitle">
        <KanadeOnlinePanel :state="state" :busy="busy" :locale="String(locale)" @action="onAction" />
      </MSection>
    </MPage>
    <dialog ref="warning" class="kanade-warning" aria-labelledby="kanade-warning-title" aria-describedby="kanade-warning-description kanade-warning-target" @cancel.prevent="finishHttp(false)">
      <h2 id="kanade-warning-title">{{ decision?.title || T.settings.httpTitle }}</h2>
      <p id="kanade-warning-description">{{ decision?.description || T.settings.httpRisk }}</p>
      <p id="kanade-warning-target"><strong><bdi>{{ decision?.destination }}</bdi></strong></p>
      <div class="kanade-settings__actions">
        <button type="button" autofocus @click="finishHttp(false)">{{ $t('_common.cancel') }}</button>
        <MButton variant="tonal" @click="finishHttp(true)">{{ decision?.title || (decision?.action === 'open' ? T.settings.continueOpen : T.settings.continueSave) }}</MButton>
      </div>
    </dialog>
  </div>
</template>

<script setup>
import { computed, inject, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { useI18n } from 'vue-i18n'
import { MBanner, MButton, MFieldItem, MFooter, MGroup, MIcon, MItem, MPage, MSection, MSwitchItem } from 'foundation-ui/vue'
import KanadeOnlinePanel from '../components/kanade/KanadeOnlinePanel.vue'
import { KANADE_ONLINE_MAX_AGE_MS, KANADE_ONLINE_REFRESH_MS, expireKanadeOnlineState, kanadeOnlineTexts, readKanadeOnlineState } from '../utils/kanadeOnlineMode.js'
import { apiJson } from '../utils/apiFetch.js'
import { consumeHttpDecision, httpDestination, isKanadeServiceOrigin, normalizeKanadeServiceOrigin, kanadePortalUrl, kanadeSettingsFromConfig, saveKanadeSettings } from '../utils/kanadeConfig.js'
import { actOnKanadeHost, readKanadeHost } from '../utils/kanadeHost.js'

// The page deliberately keeps local Core configuration, the independently
// observed host status, and account sign-in as separate concerns. The external
// account link always comes from the last successful GET /api/config, never the
// editable draft, and no cloud credential is collected here.
const TIMEOUT_MS = 6000

const { locale } = useI18n()
const props = defineProps({ params: { type: Object, default: null } })
const shell = inject('webShell', null)
const T = computed(() => kanadeOnlineTexts(String(locale.value)))
const state = ref(readKanadeOnlineState(null, { failure: 'read' }))
const busy = ref(false)
const loadingSettings = ref(true)
watch([() => props.params?.focus, loadingSettings], ([key, loading]) => {
  if (loading || !['kanade_enabled', 'kanade_service_url'].includes(key)) return
  const row = document.querySelector(`.online-mode-page [data-cfg="${key}"]`)
  row?.scrollIntoView({ block: 'nearest' })
  ;(row?.matches('button,input,[role="switch"]') ? row : row?.querySelector('button,input,[role="switch"]'))?.focus()
}, { flush: 'post' })
const saving = ref(false)
const saved = ref(false)
const loadError = ref('')
const saveError = ref('')
const draftEnabled = ref(false)
const draftServiceUrl = ref('')
const savedEnabled = ref(false)
const savedServiceUrl = ref('')
let request = null
let poll = null
let expiration = null

const invalidUrl = computed(() => !isKanadeServiceOrigin(draftServiceUrl.value))
const normalizedDraftUrl = computed(() => normalizeKanadeServiceOrigin(draftServiceUrl.value))
const urlError = computed(() => invalidUrl.value ? T.value.settings.invalidUrl : draftEnabled.value && !draftServiceUrl.value ? T.value.settings.urlRequired : '')
const canSave = computed(() => !loadingSettings.value && !loadError.value && !saving.value && !hostBusy.value && !invalidUrl.value && !(draftEnabled.value && !draftServiceUrl.value))
const accountLoginUrl = computed(() => kanadePortalUrl(savedServiceUrl.value))
const httpAccount = computed(() => httpDestination('open', null, savedServiceUrl.value))
const warning = ref(null)
const decision = ref(null)
function askHttp(target) {
  decision.value = target
  warning.value.showModal()
}
function requestSave() {
  if (!canSave.value) return
  const target = httpDestination('save', draftServiceUrl.value, null)
  if (target) askHttp(target)
  else void saveSettings()
}
function finishHttp(proceed) {
  const hostDecision = decision.value?.hostAction ? decision.value : null
  const result = consumeHttpDecision(decision.value, proceed, draftServiceUrl.value, savedServiceUrl.value)
  decision.value = null
  warning.value.close()
  if (proceed && hostDecision?.origin === savedServiceUrl.value && hostDecision.phase === host.value.phase && (!hostDecision.id || host.value.pending?.some((item) => item.id === hostDecision.id && item.label === hostDecision.destination))) {
    const { hostAction, id } = hostDecision
    const params = hostAction === 'consent-http' ? { origin: hostDecision.origin } : id ? { id } : hostAction === 'set-add-password' ? { password: addPassword.value } : {}
    void runHost(hostAction, params)
  }
  if (hostDecision?.hostAction === 'set-add-password') addPassword.value = ''
  if (result?.action === 'save') void saveSettings(result.origin)
  if (result?.action === 'open') window.open(result.destination, '_blank', 'noopener,noreferrer')
}
const host = ref({ phase: 'disabled' })
const hostBusy = ref(false)
const hostError = ref(false)
const bindingCode = ref('')
const addPassword = ref('')
const copyNotice = ref('')
let hostRefresh = 0
async function refreshHost() {
  const token = ++hostRefresh
  const result = await readKanadeHost(savedServiceUrl.value)
  if (token === hostRefresh) host.value = result
}
async function runHost(action, params = {}) {
  if (hostBusy.value || saving.value || !savedEnabled.value || !savedServiceUrl.value || !host.value.enabled) return
  hostBusy.value = true
  hostError.value = false
  bindingCode.value = ''
  addPassword.value = ''
  try {
    const result = await actOnKanadeHost(action, params)
    if (result === 'unsupported' && action !== 'set-add-password') host.value = { phase: 'unsupported' }
    else {
      hostError.value = result !== 'ok'
      await refreshHost()
    }
  } finally { hostBusy.value = false }
}
function bindHost() {
  if (bindingCode.value.trim() && host.value.phase === 'prepared') void runHost('bind', { code: bindingCode.value.trim() })
}
function askHost(hostAction, item) {
  const titles = { 'consent-http': 'allowHttp', approve: 'approve', deny: 'deny', 'rotate-code': 'rotate', 'set-add-password': 'addPassword' }
  askHttp({ hostAction, phase: host.value.phase, id: item?.id, origin: savedServiceUrl.value, destination: item?.label || savedServiceUrl.value, title: T.value.settings[titles[hostAction]], description: hostAction === 'consent-http' || (hostAction === 'set-add-password' && httpAccount.value) ? T.value.settings.connectorHttpRisk : T.value.settings.confirmHostAction })
}
async function copyKey() {
  try { await navigator.clipboard.writeText(host.value.publicKey); copyNotice.value = T.value.settings.keyCopied }
  catch { copyNotice.value = T.value.settings.copyFailed }
}
watch([draftServiceUrl, draftEnabled, savedServiceUrl], () => {
  if (warning.value?.open) finishHttp(false)
}, { flush: 'sync' })

async function loadSettings() {
  loadingSettings.value = true
  loadError.value = ''
  try {
    const current = await apiJson('/api/config', { cache: 'no-store' })
    const settings = kanadeSettingsFromConfig(current)
    draftEnabled.value = settings.enabled
    draftServiceUrl.value = settings.serviceUrl
    savedEnabled.value = settings.enabled
    savedServiceUrl.value = settings.serviceUrl
  } catch {
    loadError.value = T.value.settings.loadFailed
  } finally {
    loadingSettings.value = false
  }
}

async function saveSettings(confirmedHttpOrigin) {
  if (!canSave.value) return
  saving.value = true
  saved.value = false
  saveError.value = ''
  try {
    const settings = await saveKanadeSettings({ enabled: draftEnabled.value, serviceUrl: normalizedDraftUrl.value, confirmedHttpOrigin })
    ++hostRefresh
    host.value = { phase: 'disabled' }
    savedEnabled.value = settings.enabled
    savedServiceUrl.value = settings.serviceUrl
    saved.value = true
    bindingCode.value = ''
    addPassword.value = ''
    await refreshHost()
  } catch (error) {
    saveError.value = error?.code === 'kanade_config_unsupported'
      ? T.value.settings.unsupported
      : error instanceof TypeError && /valid service origin/.test(error.message)
        ? T.value.settings.invalidUrl
        : error instanceof TypeError && /before enabling/.test(error.message)
          ? T.value.settings.urlRequired
          : T.value.settings.saveFailed
  } finally {
    saving.value = false
  }
}

function expire() {
  clearTimeout(expiration)
  const now = Date.now()
  state.value = expireKanadeOnlineState(state.value, now)
  if (state.value.presence === 'supported') {
    const deadline = Math.min(state.value.updatedAtMs, state.value.readAtMs) + KANADE_ONLINE_MAX_AGE_MS
    expiration = setTimeout(expire, Math.max(1, deadline - now + 1))
  }
}

async function refresh() {
  if (busy.value) return
  busy.value = true
  const controller = new AbortController()
  request = controller
  try {
    const signal = AbortSignal.any([controller.signal, AbortSignal.timeout(TIMEOUT_MS)])
    const trayState = await apiJson('/api/tray/state', { signal, cache: 'no-store' })
    if (!controller.signal.aborted) state.value = readKanadeOnlineState(trayState)
  } catch (error) {
    if (!controller.signal.aborted) state.value = readKanadeOnlineState(null, { failure: error?.name === 'TimeoutError' ? 'timeout' : 'read' })
  } finally {
    request = null
    busy.value = false
    if (!controller.signal.aborted) expire()
  }
}

function onAction(id) {
  if (id === 'refresh') { void refresh(); return }
  // the native PIN is this shell's own page, opened with the request its pair button uses
  if (id === 'native_pin') {
    if (shell?.nav) {
      shell.nav.go('pin')
      shell.pending.value = 'pair'
    }
  }
}

onMounted(() => {
  void loadSettings().then(refreshHost)
  void refresh()
  poll = setInterval(() => { expire(); void refresh(); if (!hostBusy.value && !saving.value && !loadingSettings.value) void refreshHost() }, KANADE_ONLINE_REFRESH_MS)
})
onBeforeUnmount(() => {
  clearInterval(poll)
  clearTimeout(expiration)
  request?.abort()
})
</script>

<style scoped>
.kanade-warning { max-inline-size: min(28rem, 88vw); box-sizing: border-box; border: 1px solid currentColor; border-radius: 16px; padding: 1.5rem; color: CanvasText; background: Canvas; overflow-wrap: anywhere; }
.kanade-warning::backdrop { background: rgb(0 0 0 / 55%); }
.kanade-warning button[autofocus] { padding: .6em 1em; border-radius: 100vw; font: inherit; cursor: pointer; }
.kanade-key { overflow-wrap: anywhere; user-select: all; }
.kanade-settings__intro {
  max-width: 68ch;
  margin: 0 0 18px;
  color: var(--m-color-on-surface-variant, #5f6268);
  line-height: 1.6;
}

.kanade-settings__actions {
  display: flex;
  align-items: center;
  flex-wrap: wrap;
  gap: 14px 22px;
  margin: 18px 0 4px;
}

.kanade-settings__login {
  display: inline-flex;
  align-items: center;
  gap: 8px;
  min-height: 42px;
  padding: 0 14px;
  border: 1px solid color-mix(in srgb, var(--m-color-primary, #6750a4) 35%, transparent);
  border-radius: 999px;
  color: var(--m-color-primary, #6750a4);
  font-weight: 600;
  text-decoration: none;
  transition: background-color 160ms ease, border-color 160ms ease, transform 160ms ease;
}

.kanade-settings__login:hover {
  border-color: var(--m-color-primary, #6750a4);
  background: color-mix(in srgb, var(--m-color-primary, #6750a4) 9%, transparent);
  transform: translateY(-1px);
}

.kanade-settings__login:focus-visible {
  outline: 2px solid var(--m-color-primary, #6750a4);
  outline-offset: 3px;
}

.kanade-settings__no-login {
  color: var(--m-color-on-surface-variant, #5f6268);
  font-size: .9rem;
}

@media (prefers-reduced-motion: reduce) {
  .kanade-settings__login { transition: none; }
  .kanade-settings__login:hover { transform: none; }
}
</style>
