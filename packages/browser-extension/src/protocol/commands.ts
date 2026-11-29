/**
 * The browser-use command vocabulary. Commands are flat objects —
 * `{type: <commandType>, browser_id, tab_id, ...}` — extracted from the
 * ChatGPT extension / Codex browser-client bundle (94 commands).
 *
 * Field types transcribed from the shipped zod schemas (see
 * generated/command-schemas.json for the JSON-Schema dump).
 */

export type Modifier = 'Alt' | 'Control' | 'ControlOrMeta' | 'Meta' | 'Shift'
export type MouseButtonName = 'left' | 'right' | 'middle'

export interface BrowserInfo {
  id: string
  name: string
  type: 'iab' | 'extension' | 'cdp' | 'mcpapps'
  family?: string
  profileName?: string
  metadata?: { extensionInstanceId?: string; codexSessionId?: string }
  apiSupportOverrides?: Record<string, boolean>
  capabilities?: {
    browser?: Array<{ id: string; description: string }>
    tab?: Array<{ id: string; description: string }>
  }
}

export interface TabSummary {
  id: string
  providerTabId?: string
  url?: string
  title?: string
}

interface CommandSpec<P, R> {
  payload: P
  result: R
}

/** command type → {payload, result} */
export interface CommandTable {
  // browsers
  list_browsers: CommandSpec<Record<string, never>, BrowserInfo[]>
  get_browser: CommandSpec<{ id: string }, BrowserInfo>
  get_default_browser: CommandSpec<Record<string, never>, BrowserInfo>
  get_browser_for_url: CommandSpec<{ url: string }, BrowserInfo>
  get_browser_documentation: CommandSpec<{ browser_id: string }, { markdown: string }>
  get_documentation: CommandSpec<{ name: string }, { markdown: string }>
  runtime_config: CommandSpec<{ browser_id: string }, { display_truncate_max_chars?: number }>

  // tabs
  create_tab: CommandSpec<{ browser_id: string }, { id: string }>
  close_tab: CommandSpec<{ browser_id: string; tab_id: string }, Record<string, never>>
  get_tab: CommandSpec<
    { browser_id: string; tab_id: string },
    { id: string; title?: string; url?: string }
  >
  list_tabs: CommandSpec<{ browser_id: string }, { tabs: TabSummary[] }>
  selected_tab: CommandSpec<{ browser_id: string }, { id?: string }>
  mark_tab: CommandSpec<
    { browser_id: string; tab_id: string; status: 'handoff' | 'deliverable' },
    Record<string, never>
  >
  name_session: CommandSpec<{ browser_id: string; name: string }, Record<string, never>>
  navigate_tab_url: CommandSpec<
    { browser_id: string; tab_id: string; url: string },
    Record<string, never>
  >
  navigate_tab_back: CommandSpec<{ browser_id: string; tab_id: string }, Record<string, never>>
  navigate_tab_forward: CommandSpec<{ browser_id: string; tab_id: string }, Record<string, never>>
  navigate_tab_reload: CommandSpec<{ browser_id: string; tab_id: string }, Record<string, never>>
  tab_manual_handoff_request: CommandSpec<
    { browser_id: string; tab_id: string },
    Record<string, never>
  >

  // browser user surface
  browser_user_claim_tab: CommandSpec<
    { browser_id: string; tab_id: string },
    { id: string; title?: string; url?: string }
  >
  browser_user_get_tab_context: CommandSpec<
    { browser_id: string; tab_id?: string },
    | {
        kind: 'library_file'
        libraryFileId: string
        fileId: string
        fileName: string
        mimeType: string
        title: string
        url: string
      }
    | { kind: 'text'; text: string; title: string; truncated: boolean; url: string }
    | { kind: 'document'; dataBase64?: string; fileName?: string; [k: string]: unknown }
  >
  browser_user_open_tabs: CommandSpec<
    { browser_id: string },
    {
      tabs: Array<{
        id: string
        providerTabId?: string
        title?: string
        url?: string
        lastOpened?: string
        tabGroup?: string
      }>
    }
  >
  browser_user_history: CommandSpec<
    { browser_id: string; queries?: string[]; limit?: number; from?: string; to?: string },
    { items: Array<{ url: string; title?: string; dateVisited: string }> }
  >

  // computer use
  cua_click: CommandSpec<
    { browser_id: string; tab_id: string; x: number; y: number; button?: number; keys?: string[] },
    Record<string, never>
  >
  cua_double_click: CommandSpec<
    { browser_id: string; tab_id: string; x: number; y: number; keys?: string[] },
    Record<string, never>
  >
  cua_move: CommandSpec<
    { browser_id: string; tab_id: string; x: number; y: number; keys?: string[] },
    Record<string, never>
  >
  cua_drag: CommandSpec<
    { browser_id: string; tab_id: string; path: Array<{ x: number; y: number }>; keys?: string[] },
    Record<string, never>
  >
  cua_scroll: CommandSpec<
    {
      browser_id: string
      tab_id: string
      x: number
      y: number
      scroll_x: number
      scroll_y: number
      keys?: string[]
    },
    Record<string, never>
  >
  cua_type: CommandSpec<{ browser_id: string; tab_id: string; text: string }, Record<string, never>>
  cua_keypress: CommandSpec<
    { browser_id: string; tab_id: string; keys: string[] },
    Record<string, never>
  >
  cua_download_media: CommandSpec<
    { browser_id: string; tab_id: string; x: number; y: number; timeout_ms?: number },
    { path: string }
  >

  // dom computer use
  dom_cua_click: CommandSpec<
    { browser_id: string; tab_id: string; node_id: number },
    Record<string, never>
  >
  dom_cua_double_click: CommandSpec<
    { browser_id: string; tab_id: string; node_id: number },
    Record<string, never>
  >
  dom_cua_type: CommandSpec<
    { browser_id: string; tab_id: string; text: string },
    Record<string, never>
  >
  dom_cua_keypress: CommandSpec<
    { browser_id: string; tab_id: string; keys: string[] },
    Record<string, never>
  >
  dom_cua_scroll: CommandSpec<
    { browser_id: string; tab_id: string; scroll_x: number; scroll_y: number; node_id?: number },
    Record<string, never>
  >
  dom_cua_download_media: CommandSpec<
    { browser_id: string; tab_id: string; node_id: number; timeout_ms?: number },
    { path: string }
  >
  dom_cua_get_visible_dom: CommandSpec<{ browser_id: string; tab_id: string }, { dom: string }>

  // playwright
  playwright_evaluate: CommandSpec<
    {
      browser_id: string
      tab_id: string
      script: string
      selector?: string
      selector_mode?: string
      timeout_ms?: number
    },
    { value?: unknown }
  >
  playwright_dom_snapshot: CommandSpec<{ browser_id: string; tab_id: string }, { snapshot: string }>
  playwright_element_info: CommandSpec<
    {
      browser_id: string
      tab_id: string
      x: number
      y: number
      include_non_interactable?: boolean
    },
    { elements: Array<Record<string, unknown>> }
  >
  playwright_element_screenshot: CommandSpec<
    {
      browser_id: string
      tab_id: string
      x: number
      y: number
      include_non_interactable?: boolean
    },
    { data: string }
  >
  playwright_wait_for_url: CommandSpec<
    { browser_id: string; tab_id: string; url: string; wait_until?: string; timeout_ms?: number },
    Record<string, never>
  >
  playwright_wait_for_load_state: CommandSpec<
    { browser_id: string; tab_id: string; state?: string; timeout_ms?: number },
    Record<string, never>
  >
  playwright_wait_for_timeout: CommandSpec<
    { browser_id: string; tab_id: string; timeout_ms: number },
    Record<string, never>
  >
  playwright_wait_for_download: CommandSpec<
    { browser_id: string; tab_id: string; timeout_ms?: number },
    { download_id: string }
  >
  playwright_download_path: CommandSpec<
    { browser_id: string; tab_id: string; download_id: string; timeout_ms?: number },
    { path: string }
  >
  playwright_wait_for_file_chooser: CommandSpec<
    { browser_id: string; tab_id: string; timeout_ms?: number },
    { file_chooser_id: string }
  >
  playwright_file_chooser_set_files: CommandSpec<
    {
      browser_id: string
      tab_id: string
      file_chooser_id: string
      files: string[]
      timeout_ms?: number
    },
    Record<string, never>
  >
  playwright_locator_click: CommandSpec<
    {
      browser_id: string
      tab_id: string
      selector: string
      modifiers?: Modifier[]
      button?: MouseButtonName
      force?: boolean
      timeout_ms?: number
    },
    Record<string, never>
  >
  playwright_locator_dblclick: CommandSpec<
    {
      browser_id: string
      tab_id: string
      selector: string
      modifiers?: Modifier[]
      button?: MouseButtonName
      force?: boolean
      timeout_ms?: number
    },
    Record<string, never>
  >
  playwright_locator_fill: CommandSpec<
    {
      browser_id: string
      tab_id: string
      selector: string
      value: string
      replace?: boolean
      timeout_ms?: number
    },
    Record<string, never>
  >
  playwright_locator_press: CommandSpec<
    { browser_id: string; tab_id: string; selector: string; value: string; timeout_ms?: number },
    Record<string, never>
  >
  playwright_locator_press_sequentially: CommandSpec<
    { browser_id: string; tab_id: string; selector: string; value: string; timeout_ms?: number },
    Record<string, never>
  >
  playwright_locator_wait_for: CommandSpec<
    { browser_id: string; tab_id: string; selector: string; state: string; timeout_ms?: number },
    Record<string, never>
  >
  playwright_locator_count: CommandSpec<
    { browser_id: string; tab_id: string; selector: string },
    { count: number }
  >
  playwright_locator_select_option: CommandSpec<
    {
      browser_id: string
      tab_id: string
      selector: string
      selections: Array<string | { value?: string; label?: string; index?: number }>
      timeout_ms?: number
    },
    { values: string[] }
  >
  playwright_locator_set_checked: CommandSpec<
    {
      browser_id: string
      tab_id: string
      selector: string
      checked: boolean
      force?: boolean
      timeout_ms?: number
    },
    Record<string, never>
  >
  playwright_locator_is_visible: CommandSpec<
    { browser_id: string; tab_id: string; selector: string },
    { visible: boolean }
  >
  playwright_locator_is_enabled: CommandSpec<
    { browser_id: string; tab_id: string; selector: string },
    { enabled: boolean }
  >
  playwright_locator_all_text_contents: CommandSpec<
    { browser_id: string; tab_id: string; selector: string; timeout_ms?: number },
    { values: string[] }
  >
  playwright_locator_text_content: CommandSpec<
    { browser_id: string; tab_id: string; selector: string; timeout_ms?: number },
    { value: string | null }
  >
  playwright_locator_inner_text: CommandSpec<
    { browser_id: string; tab_id: string; selector: string; timeout_ms?: number },
    { value: string }
  >
  playwright_locator_get_attribute: CommandSpec<
    { browser_id: string; tab_id: string; selector: string; name: string; timeout_ms?: number },
    { value: string | null }
  >
  playwright_locator_read_all: CommandSpec<
    {
      browser_id: string
      tab_id: string
      selector: string
      relative_selector?: string
      timeout_ms?: number
    },
    { values: unknown[] }
  >
  playwright_locator_download_media: CommandSpec<
    { browser_id: string; tab_id: string; selector: string; timeout_ms?: number },
    { path: string }
  >

  // accessibility
  tab_ax_get_state: CommandSpec<
    {
      browser_id: string
      tab_id: string
      content: 'axState' | 'screenshot' | 'axStateAndScreenshot'
      disable_diffing?: boolean
    },
    {
      state?: string
      data?: string
      screenshot_unavailable?: string
      snapshotId?: string
      documentKey?: string
    }
  >
  tab_ax_action: CommandSpec<
    {
      browser_id: string
      tab_id: string
      action: {
        kind:
          | 'click'
          | 'drag'
          | 'paste'
          | 'perform_secondary_action'
          | 'press_key'
          | 'scroll'
          | 'select_text'
          | 'set_value'
          | 'type_text'
        node_id?: string
        element_index?: number | null
        target?: number | [number, number]
        from?: [number, number]
        to?: [number, number]
        mouse_button?: 'left' | 'right' | 'middle' | 'l' | 'r' | 'm'
        click_count?: number
        key?: string
        duration?: number
        direction?: 'up' | 'down' | 'left' | 'right' | 'u' | 'd' | 'l' | 'r'
        pages?: number
        text?: string
        format?: 'text' | 'md' | 'html'
        prefix?: string
        suffix?: string
        selection_type?: 'text' | 'cursor_before' | 'cursor_after'
        value?: string
        action?: string
        [k: string]: unknown
      }
    },
    Record<string, never>
  >

  // cdp
  tab_cdp_call: CommandSpec<
    {
      browser_id: string
      tab_id: string
      method: string
      params?: Record<string, unknown>
      target?: Record<string, unknown>
      timeout_ms?: number
    },
    unknown
  >
  tab_cdp_events: CommandSpec<
    {
      browser_id: string
      tab_id: string
      after_sequence?: number
      limit?: number
      methods?: string[]
      target?: Record<string, unknown>
      timeout_ms?: number
    },
    { events: Array<{ sequence: number; method: string; params: unknown }> }
  >

  // clipboard
  tab_clipboard_read_text: CommandSpec<{ browser_id: string; tab_id: string }, { text: string }>
  tab_clipboard_write_text: CommandSpec<
    { browser_id: string; tab_id: string; text: string },
    Record<string, never>
  >
  tab_clipboard_read: CommandSpec<
    { browser_id: string; tab_id: string },
    { items: Array<Record<string, unknown>> }
  >
  tab_clipboard_write: CommandSpec<
    { browser_id: string; tab_id: string; items: Array<Record<string, unknown>> },
    Record<string, never>
  >

  // content
  tab_content_export: CommandSpec<
    { browser_id: string; tab_id: string },
    { markdown?: string; [k: string]: unknown }
  >
  tab_content_export_gsuite: CommandSpec<
    { browser_id: string; tab_id: string; format: string },
    Record<string, unknown>
  >
  tab_content_export_youtube_transcript: CommandSpec<
    { browser_id: string; tab_id: string },
    Record<string, unknown>
  >
  tabs_content: CommandSpec<
    { browser_id: string; urls: string[]; content_type: string; timeout_ms?: number },
    { items: Array<Record<string, unknown>> }
  >

  // dialogs
  tab_get_js_dialog: CommandSpec<
    { browser_id: string; tab_id: string },
    { dialog?: { id: string; type: string; message?: string; default_prompt?: string } }
  >
  tab_handle_js_dialog: CommandSpec<
    {
      action: 'accept' | 'dismiss'
      browser_id: string
      dialog_id: string
      prompt_text?: string
      tab_id: string
    },
    Record<string, never>
  >

  // misc
  tab_dev_logs: CommandSpec<
    {
      browser_id: string
      tab_id: string
      filter?: string
      levels?: string[]
      limit?: number
      clear?: boolean
    },
    { logs: Array<Record<string, unknown>>; total?: number; cleared?: boolean }
  >
  tab_screenshot: CommandSpec<
    {
      browser_id: string
      tab_id: string
      fullPage?: boolean
      cropX?: number
      cropY?: number
      cropWidth?: number
      cropHeight?: number
    },
    { data: string }
  >
  tab_bot_detection_report: CommandSpec<
    { reason: string; browser_id: string; tab_id: string },
    Record<string, never>
  >
  tab_browser_auth_handoff: CommandSpec<Record<string, never>, Record<string, never>>
  tab_page_assets_list: CommandSpec<
    { browser_id: string; tab_id: string },
    { assets: Array<Record<string, unknown>>; inventoryId?: string }
  >
  tab_page_assets_bundle: CommandSpec<
    {
      browser_id: string
      tab_id: string
      inventoryId: string
      assetIds?: string[]
      kinds?: string[]
    },
    Record<string, unknown>
  >

  // webmcp
  webmcp_list_tools: CommandSpec<
    { browser_id: string; tab_id: string },
    {
      tools: Array<{
        name: string
        call_name: string
        description?: string
        title?: string
        input_schema?: unknown
        registration_id?: string
        [k: string]: unknown
      }>
    }
  >
  webmcp_invoke_tool: CommandSpec<
    {
      browser_id: string
      tab_id: string
      tool_name: string
      registration_id: string
      tool_description?: string
      tool_origin?: string
      tool_title?: string
      input?: unknown
      timeout_ms?: number
    },
    { result?: unknown }
  >

  // browser capability commands (executeUnhandledCommand surface)
  browser_viewport_set: CommandSpec<
    { browser_id: string; height: number; width: number },
    Record<string, never>
  >
  browser_viewport_reset: CommandSpec<{ browser_id: string }, Record<string, never>>
  browser_visibility_get: CommandSpec<{ browser_id: string }, { visible: boolean }>
  browser_visibility_set: CommandSpec<
    { browser_id: string; visible: boolean },
    Record<string, never>
  >
  browser_management_call: CommandSpec<
    { browser_id: string; namespace: string; method: string; args: unknown[] },
    { value: unknown }
  >
  browser_management_get_audit_trail: CommandSpec<
    { browser_id: string },
    { changes: Array<Record<string, unknown>> }
  >
  browser_bootstrap_grant: CommandSpec<Record<string, unknown>, Record<string, unknown>>
  browser_offline: CommandSpec<{ browser_id: string }, Record<string, unknown>>
  browser_side_chat: CommandSpec<Record<string, unknown>, Record<string, unknown>>
  browser_side_chat_prompt_prefill: CommandSpec<Record<string, unknown>, Record<string, unknown>>
  browser_tab_context: CommandSpec<Record<string, unknown>, Record<string, unknown>>
  browser_tab_mentions_invalidated: CommandSpec<Record<string, unknown>, Record<string, unknown>>
}

export type CommandType = keyof CommandTable
export type CommandPayload<T extends CommandType> = CommandTable[T]['payload']
export type CommandResult<T extends CommandType> = CommandTable[T]['result']

/** A command on the wire: `{type, ...payload}` (plus optional client_timeout_ms). */
export type Command<T extends CommandType = CommandType> = { type: T } & CommandPayload<T>

export const COMMAND_TYPES = [
  'list_browsers',
  'get_browser',
  'get_default_browser',
  'get_browser_for_url',
  'get_browser_documentation',
  'get_documentation',
  'runtime_config',
  'create_tab',
  'close_tab',
  'get_tab',
  'list_tabs',
  'selected_tab',
  'mark_tab',
  'name_session',
  'navigate_tab_url',
  'navigate_tab_back',
  'navigate_tab_forward',
  'navigate_tab_reload',
  'tab_manual_handoff_request',
  'browser_user_claim_tab',
  'browser_user_get_tab_context',
  'browser_user_open_tabs',
  'browser_user_history',
  'cua_click',
  'cua_double_click',
  'cua_move',
  'cua_drag',
  'cua_scroll',
  'cua_type',
  'cua_keypress',
  'cua_download_media',
  'dom_cua_click',
  'dom_cua_double_click',
  'dom_cua_type',
  'dom_cua_keypress',
  'dom_cua_scroll',
  'dom_cua_download_media',
  'dom_cua_get_visible_dom',
  'playwright_evaluate',
  'playwright_dom_snapshot',
  'playwright_element_info',
  'playwright_element_screenshot',
  'playwright_wait_for_url',
  'playwright_wait_for_load_state',
  'playwright_wait_for_timeout',
  'playwright_wait_for_download',
  'playwright_download_path',
  'playwright_wait_for_file_chooser',
  'playwright_file_chooser_set_files',
  'playwright_locator_click',
  'playwright_locator_dblclick',
  'playwright_locator_fill',
  'playwright_locator_press',
  'playwright_locator_press_sequentially',
  'playwright_locator_wait_for',
  'playwright_locator_count',
  'playwright_locator_select_option',
  'playwright_locator_set_checked',
  'playwright_locator_is_visible',
  'playwright_locator_is_enabled',
  'playwright_locator_all_text_contents',
  'playwright_locator_text_content',
  'playwright_locator_inner_text',
  'playwright_locator_get_attribute',
  'playwright_locator_read_all',
  'playwright_locator_download_media',
  'tab_ax_get_state',
  'tab_ax_action',
  'tab_cdp_call',
  'tab_cdp_events',
  'tab_clipboard_read_text',
  'tab_clipboard_write_text',
  'tab_clipboard_read',
  'tab_clipboard_write',
  'tab_content_export',
  'tab_content_export_gsuite',
  'tab_content_export_youtube_transcript',
  'tabs_content',
  'tab_get_js_dialog',
  'tab_handle_js_dialog',
  'tab_dev_logs',
  'tab_screenshot',
  'tab_bot_detection_report',
  'tab_browser_auth_handoff',
  'tab_page_assets_list',
  'tab_page_assets_bundle',
  'webmcp_list_tools',
  'webmcp_invoke_tool',
  'browser_viewport_set',
  'browser_viewport_reset',
  'browser_visibility_get',
  'browser_visibility_set',
  'browser_management_call',
  'browser_management_get_audit_trail',
  'browser_bootstrap_grant',
  'browser_offline',
  'browser_side_chat',
  'browser_side_chat_prompt_prefill',
  'browser_tab_context',
  'browser_tab_mentions_invalidated',
] as const satisfies readonly CommandType[]

/** The result of an `execute` call may carry displayable side effects. */
export interface ExecuteResult {
  side_effects?: string[]
  [key: string]: unknown
}
