#include "atspi_state.h"

static const char *const state_names[] = {
	"invalid",
	"active",
	"armed",
	"busy",
	"checked",
	"collapsed",
	"defunct",
	"editable",
	"enabled",
	"expandable",
	"expanded",
	"focusable",
	"focused",
	"has_tooltip",
	"horizontal",
	"iconified",
	"modal",
	"multi_line",
	"multiselectable",
	"opaque",
	"pressed",
	"resizable",
	"selectable",
	"selected",
	"sensitive",
	"showing",
	"single_line",
	"stale",
	"transient",
	"vertical",
	"visible",
	"manages_descendants",
	"indeterminate",
	"required",
	"truncated",
	"animated",
	"invalid_entry",
	"supports_autocompletion",
	"selectable_text",
	"is_default",
	"visited",
	"checkable",
	"has_popup",
	"read_only",
};

const char *atspi_state_name(atspi_state_t state)
{
	if (state < ATSPI_STATE_INVALID || state >= ATSPI_STATE_LAST)
		return "invalid";
	return state_names[state];
}

int atspi_state_is_sky(atspi_state_t state)
{
	switch (state) {
	case ATSPI_STATE_CHECKED:
	case ATSPI_STATE_DEFUNCT:
	case ATSPI_STATE_EDITABLE:
	case ATSPI_STATE_ENABLED:
	case ATSPI_STATE_EXPANDED:
	case ATSPI_STATE_FOCUSABLE:
	case ATSPI_STATE_FOCUSED:
	case ATSPI_STATE_SELECTED:
	case ATSPI_STATE_SENSITIVE:
	case ATSPI_STATE_SHOWING:
	case ATSPI_STATE_VISIBLE:
	case ATSPI_STATE_INDETERMINATE:
	case ATSPI_STATE_CHECKABLE:
		return 1;
	default:
		return 0;
	}
}
