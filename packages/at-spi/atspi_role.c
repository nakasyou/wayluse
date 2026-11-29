#include "atspi_role.h"

#include <stddef.h>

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

int atspi_role_to_id(atspi_role_t role)
{
	if (role < ATSPI_ROLE_INVALID || role >= ATSPI_ROLE_LAST)
		return -1;
	return (int)role;
}
