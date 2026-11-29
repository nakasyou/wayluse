#include "atspi_role.h"

#include <ctype.h>
#include <stddef.h>
#include <string.h>

static const char *const role_names[] = {
	"invalid",		 /* 0 */
	"accelerator_label",	 /* 1 */
	"alert",		 /* 2 */
	"animation",		 /* 3 */
	"arrow",		 /* 4 */
	"calendar",		 /* 5 */
	"canvas",		 /* 6 */
	"check_box",		 /* 7 */
	"check_menu_item",	 /* 8 */
	"color_chooser",	 /* 9 */
	"column_header",	 /* 10 */
	"combo_box",		 /* 11 */
	"date_editor",		 /* 12 */
	"desktop_icon",		 /* 13 */
	"desktop_frame",	 /* 14 */
	"dial",			 /* 15 */
	"dialog",		 /* 16 */
	"document_frame",	 /* 17 */
	"embedded",		 /* 18 */
	"entry",		 /* 19 */
	"file_chooser",		 /* 20 */
	"filler",		 /* 21 */
	"font_chooser",		 /* 22 */
	"frame",		 /* 23 */
	"glass_pane",		 /* 24 */
	"html_container",	 /* 25 */
	"icon",			 /* 26 */
	"image",		 /* 27 */
	"internal_frame",	 /* 28 */
	"label",		 /* 29 */
	"layered_pane",		 /* 30 */
	"list",			 /* 31 */
	"list_item",		 /* 32 */
	"menu",			 /* 33 */
	"menu_bar",		 /* 34 */
	"menu_item",		 /* 35 */
	"option_pane",		 /* 36 */
	"page_tab",		 /* 37 */
	"page_tab_list",	 /* 38 */
	"panel",		 /* 39 */
	"password_text",	 /* 40 */
	"popup_menu",		 /* 41 */
	"progress_bar",		 /* 42 */
	"push_button",		 /* 43 */
	"radio_button",		 /* 44 */
	"radio_menu_item",	 /* 45 */
	"row_header",		 /* 46 */
	"scroll_bar",		 /* 47 */
	"scroll_pane",		 /* 48 */
	"separator",		 /* 49 */
	"slider",		 /* 50 */
	"spin_button",		 /* 51 */
	"split_pane",		 /* 52 */
	"status_bar",		 /* 53 */
	"table",		 /* 54 */
	"table_cell",		 /* 55 */
	"table_column_header",	 /* 56 */
	"table_row_header",	 /* 57 */
	"tearoff_menu_item",	 /* 58 */
	"terminal",		 /* 59 */
	"text",			 /* 60 */
	"toggle_button",	 /* 61 */
	"tool_bar",		 /* 62 */
	"tool_tip",		 /* 63 */
	"tree",			 /* 64 */
	"tree_table",		 /* 65 */
	"unknown",		 /* 66 */
	"viewport",		 /* 67 */
	"window",		 /* 68 */
	"extended",		 /* 69 */
	"header",		 /* 70 */
	"footer",		 /* 71 */
	"paragraph",		 /* 72 */
	"ruler",		 /* 73 */
	"application",		 /* 74 */
	"autocomplete",		 /* 75 */
	"edit_bar",		 /* 76 */
	"embedded_component",	 /* 77 */
	"chart",		 /* 78 */
	"notification",		 /* 79 */
	"section",		 /* 80 */
	"document_web",		 /* 81 */
	"heading",		 /* 82 */
	"link",			 /* 83 */
	"form",			 /* 84 */
	"tree_item",		 /* 85 */
};

const char *atspi_role_name(atspi_role_t role)
{
	if (role < ATSPI_ROLE_INVALID || role >= ATSPI_ROLE_LAST)
		return "unknown";
	return role_names[role];
}

atspi_role_t atspi_role_from_id(int id)
{
	if (id < ATSPI_ROLE_INVALID || id >= ATSPI_ROLE_LAST)
		return ATSPI_ROLE_UNKNOWN;
	return (atspi_role_t)id;
}

atspi_role_t atspi_role_from_wire_id(uint32_t wire_id)
{
	switch (wire_id) {
	case 0: return ATSPI_ROLE_INVALID;
	case 1: return ATSPI_ROLE_ACCELERATOR_LABEL;
	case 2: return ATSPI_ROLE_ALERT;
	case 3: return ATSPI_ROLE_ANIMATION;
	case 4: return ATSPI_ROLE_ARROW;
	case 5: return ATSPI_ROLE_CALENDAR;
	case 6: return ATSPI_ROLE_CANVAS;
	case 7: return ATSPI_ROLE_CHECK_BOX;
	case 8: return ATSPI_ROLE_CHECK_MENU_ITEM;
	case 9: return ATSPI_ROLE_COLOR_CHOOSER;
	case 10: return ATSPI_ROLE_COLUMN_HEADER;
	case 11: return ATSPI_ROLE_COMBO_BOX;
	case 12: return ATSPI_ROLE_DATE_EDITOR;
	case 13: return ATSPI_ROLE_DESKTOP_ICON;
	case 14: return ATSPI_ROLE_DESKTOP_FRAME;
	case 15: return ATSPI_ROLE_DIAL;
	case 16: return ATSPI_ROLE_DIALOG;
	case 17: return ATSPI_ROLE_PANEL; /* DirectoryPane */
	case 18: return ATSPI_ROLE_CANVAS; /* DrawingArea */
	case 19: return ATSPI_ROLE_FILE_CHOOSER;
	case 20: return ATSPI_ROLE_FILLER;
	case 21: return ATSPI_ROLE_PANEL; /* FocusTraversable */
	case 22: return ATSPI_ROLE_FONT_CHOOSER;
	case 23: return ATSPI_ROLE_FRAME;
	case 24: return ATSPI_ROLE_GLASS_PANE;
	case 25: return ATSPI_ROLE_HTML_CONTAINER;
	case 26: return ATSPI_ROLE_ICON;
	case 27: return ATSPI_ROLE_IMAGE;
	case 28: return ATSPI_ROLE_INTERNAL_FRAME;
	case 29: return ATSPI_ROLE_LABEL;
	case 30: return ATSPI_ROLE_LAYERED_PANE;
	case 31: return ATSPI_ROLE_LIST;
	case 32: return ATSPI_ROLE_LIST_ITEM;
	case 33: return ATSPI_ROLE_MENU;
	case 34: return ATSPI_ROLE_MENU_BAR;
	case 35: return ATSPI_ROLE_MENU_ITEM;
	case 36: return ATSPI_ROLE_OPTION_PANE;
	case 37: return ATSPI_ROLE_PAGE_TAB;
	case 38: return ATSPI_ROLE_PAGE_TAB_LIST;
	case 39: return ATSPI_ROLE_PANEL;
	case 40: return ATSPI_ROLE_PASSWORD_TEXT;
	case 41: return ATSPI_ROLE_POPUP_MENU;
	case 42: return ATSPI_ROLE_PROGRESS_BAR;
	case 43: return ATSPI_ROLE_PUSH_BUTTON;
	case 44: return ATSPI_ROLE_RADIO_BUTTON;
	case 45: return ATSPI_ROLE_RADIO_MENU_ITEM;
	case 46: return ATSPI_ROLE_PANEL; /* RootPane */
	case 47: return ATSPI_ROLE_ROW_HEADER;
	case 48: return ATSPI_ROLE_SCROLL_BAR;
	case 49: return ATSPI_ROLE_SCROLL_PANE;
	case 50: return ATSPI_ROLE_SEPARATOR;
	case 51: return ATSPI_ROLE_SLIDER;
	case 52: return ATSPI_ROLE_SPIN_BUTTON;
	case 53: return ATSPI_ROLE_SPLIT_PANE;
	case 54: return ATSPI_ROLE_STATUS_BAR;
	case 55: return ATSPI_ROLE_TABLE;
	case 56: return ATSPI_ROLE_TABLE_CELL;
	case 57: return ATSPI_ROLE_TABLE_COLUMN_HEADER;
	case 58: return ATSPI_ROLE_TABLE_ROW_HEADER;
	case 59: return ATSPI_ROLE_TEAROFF_MENU_ITEM;
	case 60: return ATSPI_ROLE_TERMINAL;
	case 61: return ATSPI_ROLE_TEXT;
	case 62: return ATSPI_ROLE_TOGGLE_BUTTON;
	case 63: return ATSPI_ROLE_TOOL_BAR;
	case 64: return ATSPI_ROLE_TOOL_TIP;
	case 65: return ATSPI_ROLE_TREE;
	case 66: return ATSPI_ROLE_TREE_TABLE;
	case 67: return ATSPI_ROLE_UNKNOWN;
	case 68: return ATSPI_ROLE_VIEWPORT;
	case 69: return ATSPI_ROLE_WINDOW;
	case 70: return ATSPI_ROLE_EXTENDED;
	case 71: return ATSPI_ROLE_HEADER;
	case 72: return ATSPI_ROLE_FOOTER;
	case 73: return ATSPI_ROLE_PARAGRAPH;
	case 74: return ATSPI_ROLE_RULER;
	case 75: return ATSPI_ROLE_APPLICATION;
	case 76: return ATSPI_ROLE_AUTOCOMPLETE;
	case 77: return ATSPI_ROLE_EDIT_BAR;
	case 78: return ATSPI_ROLE_EMBEDDED;
	case 79: return ATSPI_ROLE_ENTRY;
	case 80: return ATSPI_ROLE_CHART;
	case 81: return ATSPI_ROLE_LABEL; /* Caption */
	case 82: return ATSPI_ROLE_DOCUMENT_FRAME;
	case 83: return ATSPI_ROLE_HEADING;
	case 84: return ATSPI_ROLE_PANEL; /* Page */
	case 85: return ATSPI_ROLE_SECTION;
	case 86: return ATSPI_ROLE_FILLER; /* RedundantObject */
	case 87: return ATSPI_ROLE_FORM;
	case 88: return ATSPI_ROLE_LINK;
	case 89: return ATSPI_ROLE_WINDOW; /* InputMethodWindow */
	case 90: return ATSPI_ROLE_LIST_ITEM; /* TableRow */
	case 91: return ATSPI_ROLE_TREE_ITEM;
	case 92: return ATSPI_ROLE_DOCUMENT_FRAME; /* DocumentSpreadsheet */
	case 93: return ATSPI_ROLE_DOCUMENT_FRAME; /* DocumentPresentation */
	case 94: return ATSPI_ROLE_DOCUMENT_FRAME; /* DocumentText */
	case 95: return ATSPI_ROLE_DOCUMENT_WEB;
	case 96: return ATSPI_ROLE_DOCUMENT_FRAME; /* DocumentEmail */
	case 98: return ATSPI_ROLE_LIST; /* ListBox */
	case 99: return ATSPI_ROLE_PANEL; /* Grouping */
	case 101: return ATSPI_ROLE_NOTIFICATION;
	case 102: return ATSPI_ROLE_ALERT; /* InfoBar */
	case 103: return ATSPI_ROLE_PROGRESS_BAR; /* LevelBar */
	case 104: return ATSPI_ROLE_HEADER; /* TitleBar */
	case 116: return ATSPI_ROLE_LABEL; /* Static */
	case 129: return ATSPI_ROLE_PUSH_BUTTON; /* PushButtonMenu */
	default: return ATSPI_ROLE_UNKNOWN;
	}
}

static void normalize_role_buf(const char *src, char *dst, size_t cap)
{
	size_t i = 0;

	if (!src || !cap)
		return;
	while (*src && i + 1 < cap) {
		unsigned char c = (unsigned char)*src++;
		if (c == ' ' || c == '-')
			dst[i++] = '_';
		else
			dst[i++] = (char)tolower(c);
	}
	dst[i] = '\0';
}

atspi_role_t atspi_role_from_name(const char *role_name)
{
	char norm[128];
	size_t i;

	if (!role_name || !role_name[0])
		return ATSPI_ROLE_UNKNOWN;
	normalize_role_buf(role_name, norm, sizeof(norm));
	for (i = 0; i < (size_t)ATSPI_ROLE_LAST; i++) {
		if (strcmp(norm, role_names[i]) == 0)
			return (atspi_role_t)i;
	}
	if (strcmp(norm, "button") == 0 || strcmp(norm, "push_button_menu") == 0)
		return ATSPI_ROLE_PUSH_BUTTON;
	if (strcmp(norm, "web_document") == 0)
		return ATSPI_ROLE_DOCUMENT_WEB;
	if (strcmp(norm, "document_spreadsheet") == 0 ||
	    strcmp(norm, "document_presentation") == 0 ||
	    strcmp(norm, "document_text") == 0 ||
	    strcmp(norm, "document_email") == 0)
		return ATSPI_ROLE_DOCUMENT_FRAME;
	if (strcmp(norm, "list_box") == 0)
		return ATSPI_ROLE_LIST;
	if (strcmp(norm, "static") == 0 || strcmp(norm, "caption") == 0)
		return ATSPI_ROLE_LABEL;
	if (strcmp(norm, "grouping") == 0)
		return ATSPI_ROLE_PANEL;
	if (strcmp(norm, "redundant_object") == 0)
		return ATSPI_ROLE_FILLER;
	if (strcmp(norm, "info_bar") == 0)
		return ATSPI_ROLE_ALERT;
	if (strcmp(norm, "level_bar") == 0)
		return ATSPI_ROLE_PROGRESS_BAR;
	if (strcmp(norm, "title_bar") == 0)
		return ATSPI_ROLE_HEADER;
	if (strcmp(norm, "root_pane") == 0)
		return ATSPI_ROLE_PANEL;
	if (strcmp(norm, "table_row") == 0)
		return ATSPI_ROLE_LIST_ITEM;
	return ATSPI_ROLE_UNKNOWN;
}

int atspi_role_is_web_container(atspi_role_t role, const char *role_name)
{
	if (role == ATSPI_ROLE_DOCUMENT_WEB ||
	    role == ATSPI_ROLE_DOCUMENT_FRAME ||
	    role == ATSPI_ROLE_HTML_CONTAINER ||
	    role == ATSPI_ROLE_EMBEDDED)
		return 1;
	if (role_name && role_name[0]) {
		char norm[128];
		normalize_role_buf(role_name, norm, sizeof(norm));
		if (strcmp(norm, "document_web") == 0 ||
		    strcmp(norm, "web_document") == 0 ||
		    strcmp(norm, "document_frame") == 0 ||
		    strcmp(norm, "html_container") == 0 ||
		    strcmp(norm, "embedded") == 0)
			return 1;
	}
	return 0;
}

int atspi_role_to_id(atspi_role_t role)
{
	if (role < ATSPI_ROLE_INVALID || role >= ATSPI_ROLE_LAST)
		return -1;
	return (int)role;
}
