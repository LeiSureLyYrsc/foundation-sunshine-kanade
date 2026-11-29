<template>
  <div class="kanade-online" role="group" :aria-label="T.panel.title" :aria-busy="busy ? 'true' : 'false'" :data-kanade-presence="presence">
    <!-- A state that could not be read is said in one line, not drawn as eight unknowns that would look like eight answers. -->
    <MBanner v-if="!supported" class="kanade-online__absent" tone="warn" icon="warning">
      <strong>{{ T.panel.title }}</strong>
      <div>{{ presenceText }}</div>
    </MBanner>
    <!-- Each row is the host's word on one thing: ready does not follow from online, and none of them follows from pairing. -->
    <MGroup v-else class="kanade-online__states">
      <MItem v-for="row in rows" :key="row.id" :title="T.field[row.id]" :data-kanade-row="row.id" :data-kanade-level="row.level">
        <template #trail><MChip :tone="row.tone" :icon="row.icon">{{ rowText(row) }}</MChip></template>
      </MItem>
    </MGroup>
    <!-- Account login is a distinct, validated link rendered by OnlineMode. This list contains only host actions. -->
    <MGroup class="kanade-online__actions">
      <MItem
        v-for="action in actions"
        :key="action.id"
        action
        :icon="ACTION_ICONS[action.id]"
        :title="T.action[action.id]"
        :text="action.reason ? T.action_reason[action.reason] : ''"
        :disabled="!action.enabled"
        :data-kanade-action="action.id"
        :data-kanade-enabled="action.enabled ? 'true' : 'false'"
        @click="emitAction(action)"
      />
    </MGroup>
    <!-- The companion handles Kanade account activity; the native PIN is entered in Foundation. -->
    <MFooter>{{ T.panel.description }} {{ T.note.scope }}</MFooter>
    <MFooter>{{ supported ? T.note.per_connection : T.note.absence }}</MFooter>
    <p class="kanade-online__live" role="status" aria-live="polite" aria-atomic="true">{{ liveText }}</p>
  </div>
</template>

<script setup>
import { computed } from 'vue'
import { MBanner, MChip, MFooter, MGroup, MItem } from 'foundation-ui/vue'
import { kanadeOnlineActions, kanadeOnlineRowText, kanadeOnlineRows, kanadeOnlineText, kanadeOnlineTexts } from '../../utils/kanadeOnlineMode.js'

// The online-mode panel of the Web UI, and the same rows a tray port draws: the labels and the row ids come from
// utils/kanadeOnlineMode.js, the reading of the host's answer comes from there too. This component asks nothing of the host
// and starts nothing; it draws the state it was given and emits the id of the action that was pressed.
const props = defineProps({
  /** What readKanadeOnlineState returned. */
  state: { type: Object, default: null },
  /** A read is in flight: the rows stay, the refresh row says so and does not repeat the call. */
  busy: { type: Boolean, default: false },
  /** The language the panel speaks: Chinese for a Chinese locale, English for every other one. */
  locale: { type: String, default: 'en' },
  /** Trusted Core actions, if the shell has any. */
  handlers: { type: Object, default: () => ({}) },
})
const emit = defineEmits(['action'])

const ACTION_ICONS = Object.freeze({ refresh: 'refresh', native_pin: 'dialpad' })

const T = computed(() => kanadeOnlineTexts(props.locale))
const presence = computed(() => String(props.state?.presence || 'unavailable'))
const supported = computed(() => presence.value === 'supported')
const rows = computed(() => kanadeOnlineRows(props.state))
// The paired contract also describes desktop intents. This Web status card only handles refresh and PIN;
// account sign-in is an independent link to the saved service, never a capability derived from this snapshot.
const actions = computed(() => kanadeOnlineActions({ state: props.state, busy: props.busy }).filter(({ id }) => id === 'refresh' || id === 'native_pin'))
const presenceText = computed(() => kanadeOnlineText(T.value, `presence.${presence.value}`))
const rowText = (row) => kanadeOnlineRowText(T.value, row)
// What changes is announced once: the presence of the state, or the in-flight read.
const liveText = computed(() => (props.busy ? T.value.action_reason.busy : presenceText.value))

function emitAction(action) {
  if (!action?.enabled) return
  emit('action', action.id)
}
</script>

<style scoped>
/* the one announcement of a change, read by a screen reader and not drawn */
.kanade-online__live { position: absolute; width: 1px; height: 1px; margin: -1px; padding: 0; overflow: hidden; clip-path: inset(50%); white-space: nowrap; border: 0; }
.kanade-online__absent :deep(.m-banner__text) { display: grid; gap: 2px; }
</style>
