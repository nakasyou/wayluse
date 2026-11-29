import { defineConfig } from 'wxt'

export default defineConfig({
  srcDir: 'src',
  manifest: {
    name: 'wayluse Browser Bridge',
    version: '0.1.0',
    description:
      'Bridges local clients to browser control via Chrome native messaging (ChatGPT/Codex-compatible protocol).',
    permissions: [
      'nativeMessaging',
      'debugger',
      'tabs',
      'tabGroups',
      'history',
      'bookmarks',
      'topSites',
      'sessions',
      'notifications',
      'alarms',
      'storage',
      'downloads',
      'webNavigation',
      'webRequest',
      'scripting',
      'clipboardRead',
      'clipboardWrite',
    ],
    host_permissions: ['<all_urls>'],
    background: {
      type: 'module',
    },
  },
})
