// SPDX-License-Identifier: GPL-3.0-only
// The checks of meta.test.js of foundation-ui that read this product's settings data (the search index and the label tables): they live here because the data does.
import assert from 'node:assert/strict'
import test from 'node:test'
import './helpers/foundationUi.mjs'
const { SEARCH_INDEX, LABELS } = await import('../config/settingsData/index.js')
const { SETTING_META } = await import('foundation-ui/settings/index.js')

test('every searchable setting is registered; the pinned registry may retain the deprecated updater key', () => {
  const ids = SEARCH_INDEX.map((e) => e.id)
  const missing = ids.filter((id) => !SETTING_META[id])
  assert.deepEqual(missing, [], `settings without a registry entry: ${missing.join(', ')}`)
  assert.ok(!ids.includes('notify_pre_releases'), 'the deprecated updater key has no Core control')
  const stray = Object.keys(SETTING_META).filter((id) => !ids.includes(id) && id !== 'notify_pre_releases')
  assert.deepEqual(stray, [], `registry entries without a setting: ${stray.join(', ')}`)
})
