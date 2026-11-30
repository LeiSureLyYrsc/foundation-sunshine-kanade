<template>
  <div class="m-app m-root help-page">
    <MPage :title="t('shell.help_about')" :locale="String(locale)">
      <MSection>
        <MGroup>
          <MItem action icon="health_and_safety" :title="doctorTexts(String(locale)).start" @click="shell?.nav.go('doctor', { autostart: true })" />
          <MItem action icon="download" :title="helpTileTexts(String(locale)).downloads" @click="shell?.nav.go('downloads')" />
        </MGroup>
        <MFeedbackCard :locale="String(locale)" />
      </MSection>
      <MSection>
        <MGroup>
          <MItem action icon="info" :title="aboutTexts(String(locale)).title" :text="aboutSub" @click="shell?.nav.go('about')" />
          <MItem action icon="bug_report" :title="t('shell.logs_diagnostics')" @click="shell?.nav.go('troubleshooting')" />
        </MGroup>
      </MSection>
    </MPage>
  </div>
</template>

<script setup>
import { inject, onMounted, ref } from 'vue'
import { useI18n } from 'vue-i18n'
import { MPage, MSection, MGroup, MItem, MFeedbackCard, aboutTexts, doctorTexts } from 'foundation-ui/vue'
import { helpTileTexts } from 'foundation-ui/help-tiles'
import { hostData } from '../composables/hostData.js'

const { t, locale } = useI18n()
const shell = inject('webShell', null)
const aboutSub = ref('')
onMounted(async () => {
  try { aboutSub.value = (await hostData.refresh('config'))?.version || '' } catch { /* the page shows no version */ }
})
</script>
