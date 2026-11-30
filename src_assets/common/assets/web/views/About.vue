<template>
  <div class="m-app m-root about-page">
    <MPage :title="T.title" :locale="String(locale)">
      <MSection :title="PRODUCT.name"><MGroup>
        <MItem icon="info" :title="T.version" :text="installed" />
        <MItem v-for="row in rows" :key="row.id" icon="build" :title="row.label" :text="row.value" />
      </MGroup></MSection>
      <MSection :title="T.projectTitle"><MGroup>
        <MItem v-for="link in PROJECT_LINKS" :key="link.id" action :icon="link.icon" :title="linkDetail(link, locale)" @click="open(resolveLink(link, locale))" />
        <MItem action icon="inventory_2" :title="T.thirdParty" @click="open(NOTICE_URL)" />
      </MGroup></MSection>
      <MSection v-if="telemetry" :title="E.consentSection"><MGroup>
        <MSwitchItem v-if="telemetry.errors.value" :model-value="telemetry.errors.value === 'on'" icon="bug_report" :title="E.errorsRow" :text="E.errorsRowText" @update:model-value="(v) => telemetry.setErrors(v ? 'on' : 'off')" />
        <MSwitchItem v-if="telemetry.consent.value" :model-value="telemetry.consent.value === 'on'" icon="query_stats" :title="E.usageRow" :text="E.usageRowText" @update:model-value="(v) => telemetry.answer(v ? 'on' : 'off')" />
      </MGroup>
        <details @toggle="loadPreview"><summary>{{ E.previewRow }}</summary><pre v-if="preview">{{ preview }}</pre></details>
      </MSection>
      <MSection><MGroup><MItem action icon="health_and_safety" :title="doctorTexts(String(locale)).start" @click="shell?.nav.go('doctor', { autostart: true })" /></MGroup></MSection>
      <MFeedbackCard :locale="String(locale)" />
    </MPage>
  </div>
</template>

<script setup>
import { computed, inject, onMounted, ref } from 'vue'
import { useI18n } from 'vue-i18n'
import { MPage, MGroup, MItem, MSection, MSwitchItem, aboutTexts, errorTexts, doctorTexts, MFeedbackCard } from 'foundation-ui/vue'
import { PRODUCT, PROJECT_LINKS, NOTICE_URL, buildRows, linkDetail, resolveLink } from 'foundation-ui/about'
import { hostData } from '../composables/hostData.js'
import { openExternalUrl } from '../utils/helpers.js'
import { apiJson } from '../utils/apiFetch.js'

const { locale } = useI18n()
const T = computed(() => aboutTexts(String(locale.value)))
const E = computed(() => errorTexts(String(locale.value)))
const telemetry = inject('telemetryConsent', null)
const shell = inject('webShell', null)
const installed = ref('')
const preview = ref('')
async function loadPreview(event) {
  if (!event.target.open) return
  try { preview.value = JSON.stringify(await apiJson('/api/telemetry/preview'), null, 2) } catch { preview.value = '' }
}
const build = ref(null) // the build identity the host recorded (GET /api/version of a host that has it); an older host answers without it and the page guesses as before
const rows = computed(() => buildRows(build.value, T.value))
onMounted(async () => {
  try { installed.value = (await hostData.refresh('config'))?.version || '' } catch { /* the page shows no version */ }
  try { const v = await apiJson('/api/version'); build.value = v && typeof v === 'object' && v.commit ? v : null } catch { build.value = null }
})
const open = (url) => { openExternalUrl(url).catch((error) => console.error('Failed to open external URL:', error)) }
</script>
