<template>
  <div class="m-app m-root component-status-page">
    <MComponentStatus :status="status" />
  </div>
</template>

<script setup>
import { MComponentStatus } from 'foundation-ui/vue'
import { useComponentStatus } from '../composables/useComponentStatus.js'

const status = useComponentStatus()
</script>
