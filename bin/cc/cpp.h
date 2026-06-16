#ifndef CPP_H
#define CPP_H

#include <stddef.h>

#include "common.h"

#define TOK_EQOP(x) ((x) + 256)
#define TOK_TWICE(x) ((x) + 512)
enum {
	TOK_EOF = 1024,
	TOK_ARROW,
	TOK_NUM,
	TOK_CHAR,
	TOK_STR,
	TOK_IDENT,
	TOK_TYPE, // An typedef'd identifier. This is used only by the parser.
	TOK_KEYWORD,
	TOK_CONCAT, // A '##' token inside a macro replacement list.
	TOK_PARAM,
	TOK_STRPARAM // A parameter that is stringified.
};

struct token {
	struct pos pos;
	// Usually this is the same as the source indicated by pos,
	// but not when there are trigraphs or line escapes or
	// when the token was formed by stringification or pasting.
	const char *src;
	size_t len;
	union {
		unsigned long long i;
		struct decl *decl; // Used for holding the typedef of a TOK_TYPE.
	};
	int type;
	unsigned int space;
	unsigned int newlines;
	bool disabled;
};

void init_lexer(const char *path);
struct token next_token();

#endif
