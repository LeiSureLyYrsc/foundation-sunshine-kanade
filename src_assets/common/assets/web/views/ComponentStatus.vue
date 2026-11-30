<template>
  <div class="m-app m-root component-status-page">
    <MComponentStatus :status="status" />
    <MSection v-if="shell"><MGroup>
      <MItem action icon="info" :title="aboutTexts(String(locale)).title" @click="shell.nav.go('about')" />
    </MGroup></MSection>
  </div>
</template>

<script setup>
import { inject } from 'vue'
import { useI18n } from 'vue-i18n'
import { MComponentStatus, MGroup, MItem, MSection, aboutTexts } from 'foundation-ui/vue'
import { useComponentStatus } from '../composables/useComponentStatus.js'

const status = useComponentStatus()
const shell = inject('webShell', null)
const { locale } = useI18n()
</script>
