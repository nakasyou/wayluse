#ifndef ATSPI_CONVERT_H
#define ATSPI_CONVERT_H

#include "atspi_node.h"

/* Condensed single-line + indented-children rendering of a node,
 * mirroring sky-compatible's formatAxTree. The caller frees the
 * returned string. NULL on allocation failure or bad input. */
char *atspi_node_format(const struct atspi_node *node);

/* Case-insensitive substring match over role, name, value, and
 * description. Non-zero on match. */
int atspi_node_matches(const struct atspi_node *node, const char *query);

#endif
