#include "atspi_convert.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct buf {
	char *data;
	size_t len, cap;
	int failed;
};

static void buf_put(struct buf *b, const char *s, size_t n)
{
	char *next;

	if (b->failed)
		return;
	if (b->len + n + 1 > b->cap) {
		size_t cap = b->cap == 0 ? 256 : b->cap;
		while (cap < b->len + n + 1)
			cap *= 2;
		next = realloc(b->data, cap);
		if (next == NULL) {
			b->failed = 1;
			return;
		}
		b->data = next;
		b->cap = cap;
	}
	memcpy(b->data + b->len, s, n);
	b->len += n;
	b->data[b->len] = '\0';
}

static void buf_str(struct buf *b, const char *s)
{
	buf_put(b, s, strlen(s));
}

static void buf_indent(struct buf *b, int depth)
{
	int i;
	for (i = 0; i < depth; i++)
		buf_str(b, "  ");
}

static void fmt_node(struct buf *b, const struct atspi_node *node, int depth)
{
	size_t i;
	int first = 1;
	char idbuf[64];

	if (node == NULL)
		return;
	buf_indent(b, depth);
	buf_str(b, atspi_role_name(node->role));
	if (node->name != NULL) {
		buf_str(b, " \"");
		buf_str(b, node->name);
		buf_str(b, "\"");
	}
	snprintf(idbuf, sizeof(idbuf), " [id=%s]", node->id != NULL ? node->id : "?");
	buf_str(b, idbuf);
	for (i = 0; i < node->nstates; i++) {
		buf_str(b, first ? " (" : ", ");
		buf_str(b, atspi_state_name(node->states[i]));
		first = 0;
	}
	if (node->nstates > 0)
		buf_str(b, ")");
	first = 1;
	for (i = 0; i < node->nactions; i++) {
		buf_str(b, first ? " {" : ", ");
		buf_str(b, node->actions[i]);
		first = 0;
	}
	if (node->nactions > 0)
		buf_str(b, "}");
	buf_str(b, "\n");
	for (i = 0; i < node->nchildren; i++)
		fmt_node(b, node->children[i], depth + 1);
}

char *atspi_node_format(const struct atspi_node *node)
{
	struct buf b = { NULL, 0, 0, 0 };

	if (node == NULL)
		return NULL;
	fmt_node(&b, node, 0);
	if (b.failed) {
		free(b.data);
		return NULL;
	}
	if (b.data == NULL)
		return NULL;
	/* Strip the trailing newline to match the one-line-per-node text. */
	if (b.len > 0 && b.data[b.len - 1] == '\n')
		b.data[--b.len] = '\0';
	return b.data;
}

static int contains_case(const char *haystack, const char *needle, size_t nlen)
{
	size_t i, hlen;

	if (haystack == NULL || needle == NULL)
		return 0;
	hlen = strlen(haystack);
	if (nlen == 0)
		return 1;
	if (nlen > hlen)
		return 0;
	for (i = 0; i + nlen <= hlen; i++) {
		size_t j;
		for (j = 0; j < nlen; j++) {
			if (tolower((unsigned char)haystack[i + j]) !=
			    tolower((unsigned char)needle[j]))
				break;
		}
		if (j == nlen)
			return 1;
	}
	return 0;
}

int atspi_node_matches(const struct atspi_node *node, const char *query)
{
	size_t nlen;

	if (node == NULL || query == NULL)
		return 0;
	nlen = strlen(query);
	return contains_case(atspi_role_name(node->role), query, nlen) ||
	       contains_case(node->name, query, nlen) ||
	       contains_case(node->value, query, nlen) ||
	       contains_case(node->description, query, nlen);
}
