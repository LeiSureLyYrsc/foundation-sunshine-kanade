import test from 'node:test'
import assert from 'node:assert/strict'
import fs from 'node:fs'

// 帮助与关于 of the Web UI: the four tiles first, then the way to 关于; the About page keeps its own layout (no tiles)
const read = (p) => fs.readFileSync(new URL(p, import.meta.url), 'utf8')

test('packaged Web UI entry points do not fetch application releases or post updater messages', () => {
  for (const path of ['../views/WebShell.vue', '../views/Home.vue', '../views/About.vue', '../views/Help.vue',
    '../composables/useComponentStatus.js', '../composables/useGuide.js']) {
    assert.doesNotMatch(read(path), /useUpdateStatus|useVersion\.js|fetchVersions|\/Sunshine\/releases|native-updat|VersionCard/, path)
  }
  assert.equal(fs.existsSync(new URL('../composables/useVersion.js', import.meta.url)), false)
})

test('the help rail opens 帮助与关于 (the tiles and the way to 关于); 关于 opens over it', () => {
  const shell = read('../views/WebShell.vue')
  const help = shell.indexOf("'help-page': { rail: 'help', list: false")
  const about = shell.indexOf("  about: { rail: 'help', rootRail: 'about', list: false, push: true")
  assert.ok(help > 0 && about > help, 'the help page is the first page of the help rail, so the rail opens it')
  assert.match(shell, /'help-page': lazy\(\(\) => import\('\.\/Help\.vue'\)\)/)
  assert.match(shell, /'help-page': 'help' \}/)
})

test('the tiles are on 帮助与关于 and nowhere else: not on the About page', () => {
  const help = read('../views/Help.vue')
  assert.match(help, /@click="shell\?\.nav\.go\('doctor', \{ autostart: true \}\)"/)
  assert.match(help, /@click="shell\?\.nav\.go\('downloads'\)"/)
  assert.match(help, /<MFeedbackCard/)
  const about = read('../views/About.vue')
  assert.doesNotMatch(help + about, /MHelpTiles|MAbout|open-update|useUpdateStatus|VersionCard/)
  assert.match(about, /\/api\/version/)
  assert.match(about, /PROJECT_LINKS/)
})
