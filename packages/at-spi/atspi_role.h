#ifndef ATSPI_ROLE_H
#define ATSPI_ROLE_H

#include <stdint.h>

/* AT-SPI role ids. Numeric values follow at-spi2-core (atspi-role.h).
 * Only the stable core range is enumerated; unknown wire ids map to
 * ATSPI_ROLE_UNKNOWN so new roles pass through without breaking
 * callers. */

typedef enum atspi_role {
	ATSPI_ROLE_INVALID = 0,
	ATSPI_ROLE_ACCELERATOR_LABEL = 1,
	ATSPI_ROLE_ALERT = 2,
	ATSPI_ROLE_ANIMATION = 3,
	ATSPI_ROLE_ARROW = 4,
	ATSPI_ROLE_CALENDAR = 5,
	ATSPI_ROLE_CANVAS = 6,
	ATSPI_ROLE_CHECK_BOX = 7,
	ATSPI_ROLE_CHECK_MENU_ITEM = 8,
	ATSPI_ROLE_COLOR_CHOOSER = 9,
	ATSPI_ROLE_COLUMN_HEADER = 10,
	ATSPI_ROLE_COMBO_BOX = 11,
	ATSPI_ROLE_DATE_EDITOR = 12,
	ATSPI_ROLE_DESKTOP_ICON = 13,
	ATSPI_ROLE_DESKTOP_FRAME = 14,
	ATSPI_ROLE_DIAL = 15,
	ATSPI_ROLE_DIALOG = 16,
	ATSPI_ROLE_DOCUMENT_FRAME = 17,
	ATSPI_ROLE_EMBEDDED = 18,
	ATSPI_ROLE_ENTRY = 19,
	ATSPI_ROLE_FILE_CHOOSER = 20,
	ATSPI_ROLE_FILLER = 21,
	ATSPI_ROLE_FONT_CHOOSER = 22,
	ATSPI_ROLE_FRAME = 23,
	ATSPI_ROLE_GLASS_PANE = 24,
	ATSPI_ROLE_HTML_CONTAINER = 25,
	ATSPI_ROLE_ICON = 26,
	ATSPI_ROLE_IMAGE = 27,
	ATSPI_ROLE_INTERNAL_FRAME = 28,
	ATSPI_ROLE_LABEL = 29,
	ATSPI_ROLE_LAYERED_PANE = 30,
	ATSPI_ROLE_LIST = 31,
	ATSPI_ROLE_LIST_ITEM = 32,
	ATSPI_ROLE_MENU = 33,
	ATSPI_ROLE_MENU_BAR = 34,
	ATSPI_ROLE_MENU_ITEM = 35,
	ATSPI_ROLE_OPTION_PANE = 36,
	ATSPI_ROLE_PAGE_TAB = 37,
	ATSPI_ROLE_PAGE_TAB_LIST = 38,
	ATSPI_ROLE_PANEL = 39,
	ATSPI_ROLE_PASSWORD_TEXT = 40,
	ATSPI_ROLE_POPUP_MENU = 41,
	ATSPI_ROLE_PROGRESS_BAR = 42,
	ATSPI_ROLE_PUSH_BUTTON = 43,
	ATSPI_ROLE_RADIO_BUTTON = 44,
	ATSPI_ROLE_RADIO_MENU_ITEM = 45,
	ATSPI_ROLE_ROW_HEADER = 46,
	ATSPI_ROLE_SCROLL_BAR = 47,
	ATSPI_ROLE_SCROLL_PANE = 48,
	ATSPI_ROLE_SEPARATOR = 49,
	ATSPI_ROLE_SLIDER = 50,
	ATSPI_ROLE_SPIN_BUTTON = 51,
	ATSPI_ROLE_SPLIT_PANE = 52,
	ATSPI_ROLE_STATUS_BAR = 53,
	ATSPI_ROLE_TABLE = 54,
	ATSPI_ROLE_TABLE_CELL = 55,
	ATSPI_ROLE_TABLE_COLUMN_HEADER = 56,
	ATSPI_ROLE_TABLE_ROW_HEADER = 57,
	ATSPI_ROLE_TEAROFF_MENU_ITEM = 58,
	ATSPI_ROLE_TERMINAL = 59,
	ATSPI_ROLE_TEXT = 60,
	ATSPI_ROLE_TOGGLE_BUTTON = 61,
	ATSPI_ROLE_TOOL_BAR = 62,
	ATSPI_ROLE_TOOL_TIP = 63,
	ATSPI_ROLE_TREE = 64,
	ATSPI_ROLE_TREE_TABLE = 65,
	ATSPI_ROLE_UNKNOWN = 66,
	ATSPI_ROLE_VIEWPORT = 67,
	ATSPI_ROLE_WINDOW = 68,
	ATSPI_ROLE_EXTENDED = 69,
	ATSPI_ROLE_HEADER = 70,
	ATSPI_ROLE_FOOTER = 71,
	ATSPI_ROLE_PARAGRAPH = 72,
	ATSPI_ROLE_RULER = 73,
	ATSPI_ROLE_APPLICATION = 74,
	ATSPI_ROLE_AUTOCOMPLETE = 75,
	ATSPI_ROLE_EDIT_BAR = 76,
	ATSPI_ROLE_EMBEDDED_COMPONENT = 77,
	ATSPI_ROLE_CHART = 78,
	ATSPI_ROLE_NOTIFICATION = 79,
	ATSPI_ROLE_SECTION = 80,
	ATSPI_ROLE_DOCUMENT_WEB = 81,
	ATSPI_ROLE_HEADING = 82,
	ATSPI_ROLE_LINK = 83,
	ATSPI_ROLE_FORM = 84,
	ATSPI_ROLE_TREE_ITEM = 85,
	ATSPI_ROLE_LAST = 86
} atspi_role_t;

/* Lowercase role name, e.g. "push_button". Never NULL. */
const char *atspi_role_name(atspi_role_t role);

/* Map a numeric id (matching this enum) to a role; unknown ids become UNKNOWN. */
atspi_role_t atspi_role_from_id(int id);

/* Map a D-Bus wire Accessible.GetRole() integer to an atspi_role_t. */
atspi_role_t atspi_role_from_wire_id(uint32_t wire_id);

/* Map a D-Bus Accessible.GetRoleName() string (e.g. "push button", "document web")
 * to an atspi_role_t; returns ATSPI_ROLE_UNKNOWN if unrecognized. */
atspi_role_t atspi_role_from_name(const char *role_name);

/* Non-zero when the role / role_name represents an embedded browser/WebView DOM container. */
int atspi_role_is_web_container(atspi_role_t role, const char *role_name);

/* Numeric id of a role, or -1 when out of range. */
int atspi_role_to_id(atspi_role_t role);

#endif
