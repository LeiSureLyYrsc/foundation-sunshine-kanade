import { kanadeOnlineTexts } from '../../utils/kanadeOnlineMode.js'

// Controls on the standalone online-mode page are not configuration-tab rows.
// Supply them to the same unified setting search without pretending they live on a tab.
export function searchableCoreSettings(tabEntries, locale) {
  const text = kanadeOnlineTexts(locale)
  const alt = kanadeOnlineTexts(/^zh/i.test(locale) ? 'en' : 'zh')
  const online = [['kanade_enabled', 'mode'], ['kanade_service_url', 'serviceUrl']].map(([keyName, field]) => ({
    id: keyName, keyName, title: text.settings[field], path: text.settings.title,
    icon: 'public', keywords: `Kanade ${keyName.replaceAll('_', ' ')} ${alt.settings[field]} ${alt.settings.title}`,
    route: 'online-mode', params: { focus: keyName },
  }))
  return [...tabEntries, ...online]
}
