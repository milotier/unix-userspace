#include <sys/stat.h>
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../util.h"
#include "balloc.h"
#include "table.h"
#include "log.h"
#include "cpp.h"

enum {
	MAC_OBJ,
	MAC_FUNC,
	MAC_BUILTIN
};

struct macro {
	struct token *tokens;
	size_t n_tokens;
	const char **params;
	size_t n_params;
	char type;
	// A flag that is set while evaluating the macro, to make sure that it is not evaluated recursively.
	bool visited;
	bool has_concat;
};

struct value {
	bool is_unsigned;
	union {
		long long s;
		unsigned long long u;
	};
};

static struct table macros;
static struct table files;

#define MAX_FSTACK_SIZE 200
static struct {
	struct pos pos;
	size_t if_nesting;
} file_stack[MAX_FSTACK_SIZE];
static size_t file_stack_size;

static struct token *saved_tokens;
static size_t n_saved_tokens;
static size_t saved_tokens_len;
static size_t saved_tokens_cap;

static struct file *
read_file(const char *path)
{
	struct file *file;
	if ((file = table_get(&files, path)))
		return file;

	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return 0;
	struct stat st;
	if (fstat(fd, &st) < 0)
		return 0;

	file = bmalloc(sizeof(*file));
	file->path = path;
	file->size = st.st_size;
	file->src = bmalloc(file->size + 2);
	// TODO: maybe we should free file->src here?
	if (read(fd, file->src, file->size) != (ssize_t)file->size)
		return 0;

	// Make sure that there is always a terminating newline.
	if (file->src[file->size - 1] != '\n')
		file->src[file->size++] = '\n';
	file->src[file->size] = '\0';

	table_add(&files, path, file);
	return file;
}

static bool
is_symbol(struct token token)
{
	return token.type == TOK_IDENT || token.type == TOK_KEYWORD;
}

// TODO: implement trigraphs.
static char
next_char(bool *joined)
{
	struct pos *cur_pos = &file_stack[file_stack_size - 1].pos;
	const char *src = cur_pos->file->src;

	while (src[cur_pos->idx] == '\\' && src[cur_pos->idx + 1] == '\n') {
		*joined = true;
		cur_pos->idx += 2;
		cur_pos->line++;
	}

	return src[cur_pos->idx++];
}

static char
peek_char(int ahead)
{
	bool joined;
	struct pos tmp = file_stack[file_stack_size - 1].pos;
	for (int i = 0; i < ahead; i++)
		next_char(&joined);
	char c = next_char(&joined);
	file_stack[file_stack_size - 1].pos = tmp;

	return c;
}

// Join together '\'ed lines in the token's source.
static void
join(struct token *token)
{
	size_t len = 0;
	for (size_t i = 0; i < token->len; i++) {
		if (token->src[i] == '\\' && token->src[i + 1] == '\n')
			i += 2;
		len++;
	}

	char *src = bmalloc(len);
	len = 0;
	for (size_t i = 0; i < token->len; i++) {
		if (token->src[i] == '\\' && token->src[i + 1] == '\n')
			i += 2;
		src[len++] = token->src[i];
	}

	token->src = src;
	token->len = len;
}

static struct token
next_raw_(bool escape)
{
	struct token token = {0};
	struct pos *cur_pos = &file_stack[file_stack_size - 1].pos;
	char *src = cur_pos->file->src;
	bool joined = false;
	char c;

	for (;;) {
		c = peek_char(0);
		if (cur_pos->idx >= cur_pos->file->size)
			break;
		if (c == '\n')
			break;
		if (c == '/' && peek_char(1) == '/') {
			next_char(&joined);
			next_char(&joined);
			while (c != '\n')
				c = next_char(&joined);
			cur_pos->line++;
			token.space++;
			continue;
		}
		if (c == '/' && peek_char(1) == '*') {
			next_char(&joined);
			next_char(&joined);
			char *end = strstr(src + cur_pos->idx, "*/");
			if (!end)
				error(*cur_pos, "unterminated comment");
			for (char *p = src + cur_pos->idx; p < end; p++) {
				if (*p == '\n')
					cur_pos->line++;
			}
			cur_pos->idx = (end - src) + 2;
			token.space++;
			continue;
		}
		if (!isspace(c) && c != '\0')
			break;
		next_char(&joined);
		token.space++;
	}
	token.pos = *cur_pos;
	token.src = token.pos.file->src + token.pos.idx;
	if (cur_pos->idx == cur_pos->file->size) {
		token.type = TOK_EOF;
		return token;
	}

	c = next_char(&joined);
	if (isalpha(c) || c == '_') {
		while (isalnum(peek_char(0)) || peek_char(0) == '_')
			next_char(&joined);
		token.len = (src + cur_pos->idx) - token.src;
		if (joined)
			join(&token);
		bool keyword;
		token.src = intern((char *)token.src, token.len, false, &keyword);
		token.type = keyword ? TOK_KEYWORD : TOK_IDENT;
		return token;
	}

	if (c == '\'' || c == '"') {
		char delim = c;
		if (delim == '\'')
			token.type = TOK_CHAR;
		else
			token.type = TOK_STR;
		bool escaped = false;
		while (cur_pos->idx < cur_pos->file->size && (peek_char(0) != delim || escaped)
		    && peek_char(0) != '\n') {
			if (escape && peek_char(0) == '\\')
				escaped = !escaped;
			else
				escaped = false;
			next_char(&joined);
		}
		if (c != delim)
			error(*cur_pos, "unterminated literal");
		next_char(&joined);
		token.len = (src + cur_pos->idx) - token.src;
		if (joined)
			join(&token);
		return token;
	}

	if (c == '.' && isdigit(peek_char(0))) {
		next_char(&joined);
		c = next_char(&joined);
	}
	if (isdigit(c)) {
		token.type = TOK_NUM;
		char prev = '\0';
		c = peek_char(0);
		while (isalnum(c) || c == '_' || c == '.' ||
		    ((c == '+' || c == '-') &&
		    (tolower(prev) == 'e' &&
		    tolower(prev) == 'p'))) {
			prev = c;
			next_char(&joined);
			c = peek_char(0);
		}
		token.len = (src + cur_pos->idx) - token.src;
		if (joined)
			join(&token);
		return token;
	}

	switch (c) {
	case '<':
	case '>':
		if (peek_char(0) == c) {
			next_char(&joined);
			token.type = TOK_TWICE(c);
			if (peek_char(0) == '=') {
				next_char(&joined);
	 			token.type = TOK_EQOP(token.type);
			}
			break;
		} else if (peek_char(0) == '=') {
			next_char(&joined);
			token.type = TOK_EQOP(c);
		} else {
			token.type = c;
		}
		break;

	case '-':
		if (peek_char(0) == '>') {
			next_char(&joined);
			token.type = TOK_ARROW;
			break;
		}
		// fallthrough

	case '&':
	case '|':
	case '+':
		if (peek_char(0) == c) {
			next_char(&joined);
			token.type = TOK_TWICE(c);
			break;
		}
		// fallthrough

	case '*':
	case '/':
	case '%':
	case '^':
	case '=':
	case '!':
		if (peek_char(0) == '=') {
			next_char(&joined);
			token.type = TOK_EQOP(c);
		} else {
			token.type = c;
		}
		break;

	case '#':
		if (peek_char(0) == c) {
			next_char(&joined);
			token.type = TOK_TWICE(c);
			break;
		}
		// fallthrough

	default:
		token.type = c;
	}

	token.len = (src + cur_pos->idx) - token.src;
	if (joined)
		join(&token);
	if (token.type == '\n')
		cur_pos->line++;
	return token;
}

static struct token
next_raw(bool escape)
{
	for (;;) {
		struct token token = next_raw_(escape);
		if (token.type == TOK_EOF && file_stack[file_stack_size - 1].if_nesting)
			error(token.pos, "unterminated #if");
		if (token.type != TOK_EOF || file_stack_size == 1)
			return token;
		file_stack_size--;
	}
}

static struct token
peek_raw()
{
	struct pos pos = file_stack[file_stack_size - 1].pos;
	struct token token = next_raw_(true);
	file_stack[file_stack_size - 1].pos = pos;

	return token;
}

static const char *
stringify(size_t *olen, struct token *tokens, size_t n) {
	size_t len = 2;
	for (size_t i = 0; i < n; i++) {
		struct token token = tokens[i];
		if (i > 0 && token.space)
			len++;
		if (token.type == TOK_STR)
			// The actual length needed to store the escaped version may be smaller,
			// but it is probably not worth trying to figure that out.
			len += 2 * token.len + 4;
		else
			len += token.len;
	}

	char *buf = bmalloc(len + 1);
	len = 0;
	buf[len++] = '"';
	for (size_t i = 0; i < n; i++) {
		struct token token = tokens[i];
		if (i > 0 && token.space)
			buf[len++] = ' ';
		if (token.type == TOK_STR) {
			for (size_t j = 0; j < token.len; j++) {
				if (token.src[j] == '\\') {
					buf[len++] = '\\';
					buf[len++] = '\\';
				} else if (token.src[j] == '"') {
					buf[len++] = '\\';
					buf[len++] = '"';
				} else {
					buf[len++] = token.src[j];
				}
			}
			continue;
		}
		memcpy(buf + len, token.src, token.len);
		len += token.len;
	}
	buf[len++] = '"';
	buf[len] = '\0';
	if (olen)
		*olen = len;

	return intern(buf, len, true, 0);
}

static bool
is_macro(struct token token)
{
	return is_symbol(token) && table_get(&macros, token.src) != 0;
}

static void expand(struct token **out_tokens, size_t *n_out_tokens, const char *name,
	struct macro *macro, struct token *argtokens, size_t nargtokens);

// Does one pass through the token stream to expand all the macros in it.
static bool
expand_stream_once(struct token **out_tokens, size_t *n_out_tokens,
	struct token *tokens, size_t n_tokens)
{
	bool expanded = false;
	for (size_t i = 0; i < n_tokens; i++) {
		struct macro *macro;
		struct token token = tokens[i];
		if (is_symbol(token) && !token.disabled && (macro = table_get(&macros, token.src)) && !macro->visited &&
		    (macro->type != MAC_FUNC || (i + 1 < n_tokens && tokens[i + 1].type == '('))) {
			size_t n_argtokens = 0;
			struct token *argtokens = 0;
			if (macro->type == MAC_FUNC) {
				i += 2;
				argtokens = tokens + i;
				int nesting = 1;
				for (;;) {
					if (i >= n_tokens) {
						*n_out_tokens += n_argtokens + 2;
						*out_tokens = ereallocarray(*out_tokens, *n_out_tokens, sizeof(**out_tokens));
						memcpy(*out_tokens + (*n_out_tokens - n_argtokens - 2), argtokens - 2, (n_argtokens + 2) * sizeof(**out_tokens));
						return expanded;
					}
					token = tokens[i++];
					if (token.type == '(') {
						nesting++;
					} else if (token.type == ')') {
						nesting--;
						if (!nesting) {
							i--;
							break;
						}
					}
					n_argtokens++;
				}
			}
			expand(out_tokens, n_out_tokens, token.src, macro, argtokens, n_argtokens);
			expanded = true;
			continue;
		}
		if (is_symbol(token) && !token.disabled && macro && macro->visited)
			token.disabled = true;

		*out_tokens = ereallocarray(*out_tokens, ++*n_out_tokens, sizeof(**out_tokens));
		(*out_tokens)[*n_out_tokens - 1] = token;
	}

	return expanded;
}

// Continuously expand the given token stream until there are no more macros
// to expand.
// NOTE: this may not be able to expand all macro invocations, since any macro
// could expand to a partial macro invocation, which requires more tokens to
// expand.
static void
expand_stream(struct token **out_tokens, size_t *n_out_tokens,
	struct token *tokens, size_t n_tokens)
{
	struct token *input_tokens = tokens;
	struct token *tmp_tokens = NULL;
	size_t n_tmp_tokens = 0;

	while (expand_stream_once(&tmp_tokens, &n_tmp_tokens, tokens, n_tokens)) {
		if (tokens != input_tokens)
			free(tokens);
		tokens = tmp_tokens;
		n_tokens = n_tmp_tokens;
		tmp_tokens = NULL;
		n_tmp_tokens = 0;
	}

	*n_out_tokens += n_tmp_tokens;
	*out_tokens = ereallocarray(*out_tokens, *n_out_tokens, sizeof(**out_tokens));
	memcpy(*out_tokens + (*n_out_tokens - n_tmp_tokens), tmp_tokens,
		n_tmp_tokens * sizeof(**out_tokens));
	free(tmp_tokens);
}

static bool
isoctal(int c)
{
	return c >= '0' && c <= '7';
}

static bool
ishex(int c)
{
	return isdigit(c) || (tolower(c) >= 'a' && tolower(c) <= 'f');
}

// This assumes that c is ended by some non-escape non-digit character.
char
escape_char(const char *c)
{
	unsigned char val;

	switch (*c) {
	case 'a':
		return '\a';
	case 'b':
		return '\b';
	case 'f':
		return '\f';
	case 'n':
		return '\n';
	case 'r':
		return '\r';
	case 't':
		return '\t';
	case 'v':
		return '\v';
	case 'x':
		c++;
		if (!ishex(*c))
			eprintf("'\\x' sequence without hex digits");
		val = 0;
		while (ishex(*c)) {
			if (isdigit(*c))
				val = (val * 16) + (*c - '0');
			else
				val = (val * 16) + (tolower(*c) - 'a');
			c++;
		}
		return val;
	case '\'':
		return '\'';
	case '"':
		return '"';
	case '?':
		return '?';
	default:
		if (isoctal(*c)) {
			val = 0;
			for (int i = 0; i < 3 && isoctal(*c); i++, c++)
				val = (val * 8) + (*c - '0');
			return val;
		}
		wprintf("ignoring unknown escape sequence '\\%c'", *c);
		return *c;
	}
}

struct value
parse_token(struct token *token)
{
	size_t i;

	if (token->type == TOK_NUM) {
		i = 0;
		int radix = 10;
		if (token->len >= 2 && token->src[0] == '0') {
			i++;
			if (tolower(token->src[1]) == 'x') {
				radix = 16;
				i++;
			} else {
				radix = 8;
			}
		}

		unsigned long long value = 0;
		for (; i < token->len; i++) {
			if (!ishex(token->src[i]))
				break;
			if (radix == 10 && !isdigit(token->src[i]))
				error(token->pos, "invalid decimal digit");
			if (radix == 8 && !isoctal(token->src[i]))
				error(token->pos, "invalid octal digit");
			int digit;
			if (isalpha(token->src[i]))
				digit = tolower(token->src[i]) - 'a' + 10;
			else
				digit = token->src[i] - '0';
			if (value > (ULLONG_MAX - digit) / radix)
				error(token->pos, "integer literal overflows the largest available integer type");
			value = value * radix + digit;
		}

		bool hasu = false;
		bool hasl = false;
		for (; i < token->len; i++) {
			if (tolower(token->src[i]) == 'u') {
				if (hasu)
					error(token->pos, "second 'u' suffix in integer literal");
				hasu = true;
			} else if (tolower(token->src[i]) == 'l') {
				if (hasl)
					error(token->pos, "second 'l' suffix in integer literal");
				if (i + 1 < token->len && tolower(token->src[i + 1]) == 'l')
					i++;
				hasl = true;
			} else {
				error(token->pos, "invalid integer literal suffix");
			}
		}

		if (hasu || value > LLONG_MAX)
			return (struct value) {true, {.u = value}};
		return (struct value) {false, {.s = value}};
	} else if (token->type == TOK_CHAR) {
		struct value val = {false};
		// TODO: should we use all characters?
		if (token->src[1] == '\\')
			val.s = escape_char(token->src + 2);
		else
			val.s = token->src[1];
		return val;
	}

	// unreachable
	abort();
}

static struct value eval_ternary(struct token *tokens, size_t n, size_t *o_next);

static struct value
eval_lit(struct token *tokens, size_t n, size_t *o_next)
{
	if (!n)
		error(file_stack[file_stack_size - 1].pos, "expected integer or character literal");

	struct token token = tokens[0];
	if (token.type == TOK_NUM || token.type == TOK_CHAR) {
		if (o_next)
			*o_next = 1;
		return parse_token(&token);
	} else if (is_symbol(token)) {
		if (o_next)
			*o_next = 1;
		// This is a non-macro identifier, which always gets value 0.
		if (token.src != defined_symbol)
			return (struct value) {false, {.s = 0}};
		if (n < 2)
			error(token.pos, "unterminated 'defined' operator");
		if (o_next)
			*o_next = 2;
		if (is_symbol(tokens[1]))
			return (struct value) {false, {.s = is_macro(tokens[1])}};
		if (tokens[1].type == '(') {
			if (n < 4)
				error(token.pos, "unterminated 'defined' operator");
			if (tokens[3].type != ')')
				error(token.pos, "unterminated 'defined' operator");
			if (o_next)
				*o_next = 4;
			return (struct value) {false, {.s = is_macro(tokens[2])}};
		}
	} else if (token.type == '(') {
		size_t next;
		struct value val = eval_ternary(tokens + 1, n - 1, &next);
		next++;
		if (n < next + 1 || tokens[next].type != ')')
			error(token.pos, "unterminated 'defined' operator");
		if (o_next)
			*o_next = next + 1;
		return val;
	} else {
		error(token.pos, "expected integer or character literal");
	}

	// unreachable
	abort();
}

static struct value
eval_prefix(struct token *tokens, size_t n, size_t *o_next)
{
	if (!n)
		error(file_stack[file_stack_size - 1].pos, "expected integer or character literal");

	struct value val;
	if (tokens[0].type == '+') {
		val = eval_prefix(tokens + 1, n - 1, o_next);
	} else if (tokens[0].type == '-') {
		val = eval_prefix(tokens + 1, n - 1, o_next);
		if (val.is_unsigned)
			val.u = -val.u;
		else
			val.s = -val.s;
	} else if (tokens[0].type == '~') {
		val = eval_prefix(tokens + 1, n - 1, o_next);
		if (val.is_unsigned)
			val.u = ~val.u;
		else
			val.s = ~val.s;
	} else if (tokens[0].type == '!') {
		val = eval_prefix(tokens + 1, n - 1, o_next);
		if (val.is_unsigned) {
			val.s = !val.u;
			val.is_unsigned = false;
		} else {
			val.s = !val.s;
		}
	} else {
		return eval_lit(tokens, n, o_next);
	}
	if (o_next)
		++*o_next;
	return val;
}

static int
precedence(int type)
{
	switch (type) {
	case TOK_TWICE('|'):
		return 0;
	case TOK_TWICE('&'):
		return 1;
	case '|':
		return 2;
	case '^':
		return 3;
	case '&':
		return 4;
	case TOK_EQOP('='):
	case TOK_EQOP('!'):
		return 5;
	case '<':
	case '>':
	case TOK_EQOP('<'):
	case TOK_EQOP('>'):
		return 6;
	case TOK_TWICE('<'):
	case TOK_TWICE('>'):
		return 7;
	case '+':
	case '-':
		return 8;
	case '*':
	case '/':
	case '%':
		return 9;
	}
	// unreachable
	abort();
}

static struct value
apply_op(struct token op_token, struct value left, struct value right)
{
	if (left.is_unsigned || right.is_unsigned) {
		if (!left.is_unsigned)
			left.u = left.s;
		else if (!right.is_unsigned)
			right.u = right.s;
		switch (op_token.type) {
		case TOK_TWICE('|'):
			return (struct value) {true, {.u = left.u || right.u}};
		case TOK_TWICE('&'):
			return (struct value) {true, {.u = left.u && right.u}};
		case '|':
			return (struct value) {true, {.u = left.u | right.u}};
		case '^':
			return (struct value) {true, {.u = left.u ^ right.u}};
		case '&':
			return (struct value) {true, {.u = left.u & right.u}};
		// NOTE: the result of comparison operators always has type int.
		case TOK_EQOP('='):
			return (struct value) {false, {.s = left.u == right.u}};
		case TOK_EQOP('!'):
			return (struct value) {false, {.s = left.u != right.u}};
		case '<':
			return (struct value) {false, {.s = left.u < right.u}};
		case '>':
			return (struct value) {false, {.s = left.u > right.u}};
		case TOK_EQOP('<'):
			return (struct value) {false, {.s = left.u <= right.u}};
		case TOK_EQOP('>'):
			return (struct value) {false, {.s = left.u >= right.u}};
		case TOK_TWICE('<'):
			if (right.u >= sizeof(right.u) * CHAR_BIT)
				warning(op_token.pos, "right-hand side of '<<' operator is larger than the maximum bit width");
			return (struct value) {true, {.u = left.u << right.u}};
		case TOK_TWICE('>'):
			if (right.u >= sizeof(right.u) * CHAR_BIT)
				warning(op_token.pos, "right-hand side of '>>' operator is larger than the maximum bit width");
			return (struct value) {true, {.u = left.u >> right.u}};
		case '+':
			if (right.u > ULLONG_MAX - left.u)
				warning(op_token.pos, "result of '+' operator overflows to %llu", left.u + right.u);
			return (struct value) {true, {.u = left.u + right.u}};
		case '-':
			if (right.u > left.u)
				warning(op_token.pos, "result of '-' operator underflows to %llu", left.u - right.u);
			return (struct value) {true, {.u = left.u - right.u}};
		case '*':
			if (right.u > ULLONG_MAX / left.u)
				warning(op_token.pos, "result of '*' operator overflows to %llu", left.u * right.u);
			return (struct value) {true, {.u = left.u * right.u}};
		case '/':
			if (!right.u)
				error(op_token.pos, "division by zero");
			return (struct value) {true, {.u = left.u / right.u}};
		case '%':
			if (!right.u)
				error(op_token.pos, "division by zero");
			return (struct value) {true, {.u = left.u % right.u}};
		}
	} else {
		long long value;
		switch (op_token.type) {
		case TOK_TWICE('|'):
			return (struct value) {false, {.s = left.s || right.s}};
		case TOK_TWICE('&'):
			return (struct value) {false, {.s = left.s && right.s}};
		case '|':
			return (struct value) {false, {.s = left.s | right.s}};
		case '^':
			return (struct value) {false, {.s = left.s ^ right.s}};
		case '&':
			return (struct value) {false, {.s = left.s & right.s}};
		case TOK_EQOP('='):
			return (struct value) {false, {.s = left.s == right.s}};
		case TOK_EQOP('!'):
			return (struct value) {false, {.s = left.s != right.s}};
		case '<':
			return (struct value) {false, {.s = left.s < right.s}};
		case '>':
			return (struct value) {false, {.s = left.s > right.s}};
		case TOK_EQOP('<'):
			return (struct value) {false, {.s = left.s <= right.s}};
		case TOK_EQOP('>'):
			return (struct value) {false, {.s = left.s >= right.s}};
		case TOK_TWICE('<'):
			if (right.s < 0)
				error(op_token.pos, "right-hand side of '<<' operator is negative");
			if (right.s >= (int)sizeof(right.s) * CHAR_BIT - 1)
				error(op_token.pos, "right-hand side of '<<' operator is larger than the maximum bit width");
			return (struct value) {false, {.s = left.s << right.s}};
		case TOK_TWICE('>'):
			if (right.s < 0)
				error(op_token.pos, "right-hand side of '>>' operator is negative");
			if (right.s >= (int)sizeof(right.s) * CHAR_BIT - 1)
				error(op_token.pos, "right-hand side of '>>' operator is larger than the maximum bit width");
			return (struct value) {false, {.s = left.s >> right.s}};
		case '+':
			if (left.s > 0 && right.s > LLONG_MAX - left.s) {
				value = LLONG_MIN + right.s - (LLONG_MAX - left.s + 1);
				error(op_token.pos, "result of '+' operator overflows to %lld", value);
			} else if (left.s < 0 && right.s < LLONG_MIN - left.s) {
				value = LLONG_MAX + right.s - (LLONG_MIN - left.s - 1);
				error(op_token.pos, "result of '+' operator underflows to %lld", value);
			}
			return (struct value) {false, {.s = left.s + right.s}};
		case '-':
			if (left.s > 0 && right.s < left.s - LLONG_MAX) {
				value = LLONG_MIN + right.s + (LLONG_MAX - left.s + 1);
				error(op_token.pos, "result of '-' operator overflows to %lld", value);
			} else if (left.s < 0 && right.s > left.s - LLONG_MIN) {
				value = LLONG_MAX + right.s + (LLONG_MIN - left.s - 1);
				error(op_token.pos, "result of '-' operator underflows to %lld", value);
			}
			return (struct value) {false, {.s = left.s - right.s}};
		case '*':
			if (left.s > 0) {
				if (right.s > 0 && left.s > LLONG_MAX / right.s)
					error(op_token.pos, "result of '*' operator overflows");
				else if (right.s < 0 && right.s < LLONG_MIN / left.s)
					error(op_token.pos, "result of '*' operator underflows");
			} else if (left.s < 0) {
				if (right.s > 0 && left.s < LLONG_MIN / right.s)
					error(op_token.pos, "result of '*' operator overflows");
				else if (right.s < 0 && right.s < LLONG_MAX / left.s)
					error(op_token.pos, "result of '*' operator underflows");
			}
			return (struct value) {false, {.s = left.s * right.s}};
		case '/':
			if (!right.s)
				error(op_token.pos, "division by zero");
			// NOTE: this check assumes 2's complement.
			if (left.s == LLONG_MIN && right.s == -1)
				error(op_token.pos, "result of '/' operator overflows to 0");
			return (struct value) {false, {.s = left.s / right.s}};
		case '%':
			if (!right.s)
				error(op_token.pos, "division by zero");
			// NOTE: this check assumes 2's complement.
			if (left.s == LLONG_MIN && right.s == -1)
				error(op_token.pos, "result of '%%' operator overflows to 0");
			return (struct value) {false, {.s = left.s % right.s}};
		}
	}
	// unreachable
	abort();
}

static bool
is_op(int type)
{
	switch (type) {
	case TOK_TWICE('|'):
	case TOK_TWICE('&'):
	case '|':
	case '^':
	case '&':
	case TOK_EQOP('='):
	case TOK_EQOP('!'):
	case '<':
	case '>':
	case TOK_EQOP('<'):
	case TOK_EQOP('>'):
	case TOK_TWICE('<'):
	case TOK_TWICE('>'):
	case '+':
	case '-':
	case '*':
	case '/':
	case '%':
		return true;
	default:
		return false;
	}
}

static struct value
eval_infix(struct token *tokens, size_t n, size_t *o_next, int prec)
{
	size_t next;
	struct value val = eval_prefix(tokens, n, &next);

	for (;;) {
		if (n < next + 1 || !is_op(tokens[next].type) || precedence(tokens[next].type) < prec) {
			if (o_next)
				*o_next = next;
			return val;
		}
		struct token left_op_token = tokens[next];

		size_t len;
		struct value right_val = eval_infix(tokens + next + 1,
			n - next - 1, &len, precedence(left_op_token.type) + 1);
		next += 1 + len;
		val = apply_op(left_op_token, val, right_val);
	}
	if (o_next)
		*o_next += next + 1;
	return val;
}

static struct value
eval_ternary(struct token *tokens, size_t n, size_t *o_next)
{
	size_t next;
	struct value cond = eval_infix(tokens, n, &next, 0);
	if (n < next + 2 || tokens[next].type != '?') {
		if (o_next)
			*o_next = next;
		return cond;
	}

	size_t start = next + 1;
	struct value left = eval_ternary(tokens + start, n - start, &next);
	next += start;
	if (n < next + 2 || tokens[next].type != ':')
		error(tokens[next].pos, "expected ':' in ternary expression");

	start = next + 1;
	struct value right = eval_ternary(tokens + start, n - start, o_next);
	if (o_next)
		*o_next += next + 1;

	bool condbool;
	if (cond.is_unsigned) condbool = !!cond.u;
	else		      condbool = !!cond.s;

	if (left.is_unsigned || right.is_unsigned) {
		if (!left.is_unsigned) {
			left.u = left.s;
			left.is_unsigned = true;
		}
		if (!right.is_unsigned) {
			right.u = right.s;
			right.is_unsigned = true;
		}
	}
	return condbool ? left : right;
}

// TODO: handle overflow in the same way as the compiler.
static bool
eval_if_expr()
{
	struct token *tokens = 0;
	size_t n_tokens = 0;
	bool is_defined = false;
	for (;;) {
		struct token token = next_raw(true);
		if (token.type == '\n')
			break;
		// Don't expand macro names inside a 'defined' operator.
		if (is_defined)
			token.disabled = true;
		// Take the optional parentheses into account.
		if (token.type != '(')
			is_defined = false;

		tokens = ereallocarray(tokens, ++n_tokens, sizeof(*tokens));
		tokens[n_tokens - 1] = token;

		if (is_symbol(token) && token.src == defined_symbol)
			is_defined = true;
	}

	struct token *expanded_tokens = NULL;
	size_t n_expanded_tokens = 0;
	expand_stream(&expanded_tokens, &n_expanded_tokens, tokens, n_tokens);
	free(tokens);

	struct value val = eval_ternary(expanded_tokens, n_expanded_tokens, NULL);
	free(expanded_tokens);

	if (val.is_unsigned)
		return !!val.u;
	else
		return !!val.s;
}

void handle_directive();

// This should only be called when the current lexing positions is at a new line.
void
skip_if_body(bool skip_all, bool accept_else)
{
	struct token prev = {.type = '\n'};
	int nesting = 0;
	// This is so that next_raw() knows that we are in a #if directive.
	file_stack[file_stack_size - 1].if_nesting++;
	for (;;) {
		struct token token = next_raw(true);
		if (prev.type == '\n' && token.type == '#') {
			token = peek_raw();
			if (!is_symbol(token))
				continue;
			if (!nesting && !accept_else && token.src == else_symbol)
				error(token.pos, "#else after #else");
			if (!nesting && !accept_else && token.src == elif_symbol)
				error(token.pos, "#elif after #else");
			if (token.src == ifndef_symbol || token.src == ifdef_symbol
			    || token.src == if_symbol) {
				next_raw(true);
				while (token.type != '\n')
					token = next_raw(true);
				nesting++;
			}
			if (!nesting && !skip_all && token.src == elif_symbol) {
				next_raw(true);
				if (eval_if_expr())
					return;
			}
			if (!nesting && !skip_all && token.src == else_symbol) {
				next_raw(true);
				token = next_raw(true);
				if (token.type != '\n')
					error(token.pos, "unexpected token after #else");
				return;
			}
			if (token.src == endif_symbol) {
				next_raw(true);
				if (!nesting) {
					token = next_raw(true);
					if (token.type != '\n')
						error(token.pos, "unexpected token after #endif");
					if (skip_all)
						file_stack[file_stack_size - 1].if_nesting--;
					break;
				}
				// When skipping over code, we don't check
				// the #endif directive for trailing tokens either.
				while (token.type != '\n')
					token = next_raw(true);
				nesting--;
			}
		}
		prev = token;
	}
	file_stack[file_stack_size - 1].if_nesting--;
}

void
handle_directive()
{
	struct token token = next_raw(true);
	if (token.type == '\n')
		return;
	if (!is_symbol(token))
		error(token.pos, "invalid preprocessing directive");

	if (token.src == define_symbol) {
		struct macro *macro = bmalloc(sizeof(*macro));

		token = next_raw(true);
		if (!is_symbol(token))
			error(token.pos, "invalid macro name '%.*s'", (int)token.len, token.src);
		const char *macro_name = token.src;

		*macro = (struct macro){0};
		macro->type = MAC_OBJ;

		if (peek_raw().type == '(' && !peek_raw().space) {
			next_raw(true);
			macro->type = MAC_FUNC;
			macro->params = 0;
			macro->n_params = 0;
			for (;;) {
				token = next_raw(true);
				if (token.type == ')')
					break;
				if (!is_symbol(token))
					error(token.pos, "invalid macro parameter name");
				macro->params = ereallocarray(macro->params,
				    ++macro->n_params, sizeof(*macro->params));
				macro->params[macro->n_params - 1] = token.src;
				token = next_raw(true);
				if (token.type == ')')
					break;
				if (token.type != ',')
					error(token.pos, "expected comma");
			}
		}

		token = next_raw(true);
		bool stringified = false;
		while (token.type != '\n') {
			if (token.type == '#') {
				if (macro->type != MAC_FUNC)
					error(token.pos, "'#' operator in non-function macro");
				stringified = true;
				token = next_raw(true);
				continue;
			}
			if (token.type == TOK_TWICE('#')) {
				token.type = TOK_CONCAT;
				macro->has_concat = true;
			}
			if (macro->type == MAC_FUNC && is_symbol(token)) {
				for (size_t i = 0; i < macro->n_params; i++) {
					if (token.src != macro->params[i])
						continue;
					if (stringified)
						token.type = TOK_STRPARAM;
					else
						token.type = TOK_PARAM;
					token.i = i;
					stringified = false;
					break;
				}
			}
			if (stringified)
				error(token.pos, "expected macro parameter after '#' operator");
			macro->tokens = ereallocarray(macro->tokens,
				++macro->n_tokens, sizeof(*macro->tokens));
			macro->tokens[macro->n_tokens - 1] = token;
			token = next_raw(true);
		}
		if (macro->n_tokens && (macro->tokens[0].type == TOK_CONCAT ||
		    macro->tokens[macro->n_tokens - 1].type == TOK_CONCAT))
			error(token.pos, "'##' must appear between two tokens");
		if (stringified)
			error(token.pos, "expected macro parameter after '#' operator");

		struct macro *prev_macro;
		if ((prev_macro = table_get(&macros, macro_name))) {
			if (prev_macro->type != macro->type)
				warning(token.pos, "incompatible redefinition of macro %s", macro_name);
			// TODO: check whether the paramerers and/or body are the same.
		}
		table_add(&macros, macro_name, macro);
	} else if (token.src == undef_symbol) {
		token = next_raw(true);
		if (!is_symbol(token))
			error(token.pos, "expected identifier after #undef");
		table_remove(&macros, token.src);
		token = next_raw(true);
		if (token.type != '\n')
			error(token.pos, "unexpected argument to #undef");
	} else if (token.src == include_symbol) {
		if (file_stack_size == MAX_FSTACK_SIZE)
			error(token.pos, "too many nested #include's");

		token = next_raw(false);
		struct file *file = 0;
		const char *path;
		size_t path_len;
		if (token.type == TOK_STR) {
			path = token.src + 1;
			path_len = token.len - 2;
			// TODO: this is a bad name, really it is the end of the base.
			char *base = strrchr(file_stack[file_stack_size - 1].pos.file->path, '/');
			const char *abs_path;
			if (base) {
				size_t base_len = (base - file_stack[file_stack_size - 1].pos.file->path) + 1;
				char *tmp = bmalloc(base_len + path_len + 1);
				memcpy(tmp, file_stack[file_stack_size - 1].pos.file->path, base_len);
				memcpy(tmp + base_len, path, path_len);
				tmp[base_len + path_len] = '\0';
				abs_path = tmp;
			} else {
				char *tmp = bmalloc(path_len + 1);
				memcpy(tmp, path, path_len);
				tmp[path_len] = '\0';
				abs_path = tmp;
			}
			file = read_file(abs_path);
		} else if (token.type == '<') {
			char *buf = 0;
			path_len = 0;
			while (token.type != '>') {
				token = next_raw(false);
				buf = ereallocarray(buf, path_len + token.space + token.len, sizeof(*buf));
				for (size_t i = 0; i < token.space; i++)
					buf[path_len++] = ' ';
				for (size_t i = 0; i < token.len; i++)
					buf[path_len++] = token.src[i];
			}
			buf[--path_len] = '\0';
			path = buf;
		} else {
			// TODO: implement computed includes.
			error(token.pos, "computed includes are not yet implemented");
		}

		token = next_raw(true);
		if (token.type != '\n')
			error(token.pos, "unexpected token after file name");

		char *include_path[] = {"include/", "/usr/include/"};
		for (size_t i = 0; !file && i < LEN(include_path); i++) {
			char *abs_path = bmalloc(strlen(include_path[i]) + path_len + 1);
			memcpy(abs_path, include_path[i], strlen(include_path[i]));
			memcpy(abs_path + strlen(include_path[i]), path, path_len);
			abs_path[strlen(include_path[i]) + path_len] = '\0';

			file = read_file(abs_path);
		}
		if (!file)
			error(token.pos, "cannot open file '%s'", path);

		file_stack[file_stack_size].pos.file = file;
		file_stack[file_stack_size].pos.idx = 0;
		file_stack[file_stack_size].pos.line = 1;
		file_stack[file_stack_size].if_nesting = 0;
		file_stack_size++;
	} else if (token.src == ifdef_symbol) {
		struct token macro_token = next_raw(true);
		if (!is_symbol(macro_token))
			error(macro_token.pos, "expected macro name in #ifdef");

		token = next_raw(true);
		if (token.type != '\n')
			error(token.pos, "unexpected token in #ifdef");

		if (is_macro(macro_token))
			file_stack[file_stack_size - 1].if_nesting++;
		else
			skip_if_body(false, true);
	} else if (token.src == ifndef_symbol) {
		struct token macro_token = next_raw(true);
		if (!is_symbol(macro_token))
			error(macro_token.pos, "expected macro name in #ifndef");

		token = next_raw(true);
		if (token.type != '\n')
			error(token.pos, "unexpected token in #ifndef");

		if (!is_macro(macro_token))
			file_stack[file_stack_size - 1].if_nesting++;
		else
			skip_if_body(false, true);
	} else if (token.src == if_symbol) {
		if (eval_if_expr())
			file_stack[file_stack_size - 1].if_nesting++;
		else
			skip_if_body(false, true);
	} else if (token.src == elif_symbol) {
		eval_if_expr();
		if (!file_stack[file_stack_size - 1].if_nesting)
			error(token.pos, "#elif without matching #if");
		skip_if_body(true, true);
	} else if (token.src == else_symbol) {
		token = next_raw(true);
		if (token.type != '\n')
			error(token.pos, "unexpected token after #else");
		if (!file_stack[file_stack_size - 1].if_nesting)
			error(token.pos, "#else without matching #if");
		skip_if_body(true, false);
	} else if (token.src == endif_symbol) {
		token = next_raw(true);
		if (token.type != '\n')
			error(token.pos, "unexpected token after #endif");
		if (!file_stack[file_stack_size - 1].if_nesting)
			error(token.pos, "#endif without matching #if");
		file_stack[file_stack_size - 1].if_nesting--;
	} else if (token.src == error_symbol) {
		struct pos pos = token.pos;
		char *buf = 0;
		size_t buf_len = 0;
		token = next_raw(true);
		while (token.type != '\n') {
			buf = erealloc(buf, buf_len + !!token.space + token.len);
			if (token.space)
				buf[buf_len++] = ' ';
			memcpy(buf + buf_len, token.src, token.len);
			buf_len += token.len;
			token = next_raw(true);
		}
		error(pos, "#error%.*s", (int)buf_len, buf);
	} else {
		error(token.pos, "invalid preprocessing directive '%s'", token.src);
	}
}

static void
concat(struct token **o_tokens, size_t *o_ntokens, bool do_free)
{
	struct token *tokens = *o_tokens;
	size_t n_tokens = *o_ntokens;

	// The maximum length of new_tokens is n_tokens - 2.
	struct token *new_tokens = emallocarray(n_tokens - 2, sizeof(*new_tokens));
	size_t new_n_tokens = 0;
	for (size_t i = 0; i < n_tokens; i++) {
		if (tokens[i + 1].type != TOK_CONCAT) {
			new_tokens[new_n_tokens++] = tokens[i];
			continue;
		}

		struct token left = tokens[i];
		struct token right = tokens[i + 2];
		if (left.type == TOK_STR)
			error(left.pos, "string tokens cannot be concatenated");
		if (right.type == TOK_STR)
			error(right.pos, "string tokens cannot be concatenated");
		if (left.type == TOK_CHAR)
			error(left.pos, "character tokens cannot be concatenated");
		if (right.type == TOK_CHAR)
			error(right.pos, "character tokens cannot be concatenated");

		struct token new = tokens[i];
		new.type = left.type;
		new.len = left.len + right.len;
		char *new_src = bmalloc(new.len + 1);
		memcpy(new_src, left.src, left.len);
		memcpy(new_src + left.len, right.src, right.len);
		new_src[new.len] = '\0';
		if (is_symbol(left)) {
			bool keyword;
			new.src = intern(new_src, new.len, true, &keyword);
			new.type = keyword ? TOK_KEYWORD : TOK_IDENT;
		} else {
			new.src = new_src;
		}
		if ((left.type == '>' || left.type == '<' || left.type == '#' || left.type == '+'
		    || left.type == '-' || left.type == '&' || left.type == '|')
		    && right.type == left.type)
			new.type = TOK_TWICE(left.type);
		else if ((left.type == '+' || left.type == '-' || left.type == '*' || left.type == '/'
		    || left.type == '%' || left.type == '&' || left.type == '|' || left.type == '^'
		    || left.type == '=' || left.type == '!' || left.type == '<' || left.type == '>'
		    || left.type == TOK_TWICE('<') || left.type == TOK_TWICE('>')) && right.type == '=')
			new.type = TOK_EQOP(left.type);

		new_tokens[new_n_tokens++] = new;

		i += 2;
	}

	if (do_free)
		free(tokens);

	*o_tokens = new_tokens;
	*o_ntokens = new_n_tokens;
}

// NOTE: `name` only has to be valid if the macro is a builtin.
static void
expand(struct token **out_tokens, size_t *n_out_tokens, const char *name,
	struct macro *macro, struct token *argtokens, size_t nargtokens)
{
	if (macro->type == MAC_FUNC) {
		struct token **args = emallocarray(macro->n_params, sizeof(*args));
		size_t *n_args = emallocarray(macro->n_params, sizeof(*n_args));

		for (size_t i = 0; i < macro->n_params; i++) {
			args[i] = 0;
			n_args[i] = 0;
		}

		if (macro->n_params)
			args[0] = argtokens;

		int nesting = 0;
		size_t argi = 0;
		struct token token = {0};
		for (size_t i = 0; i < nargtokens; i++) {
			token = argtokens[i];
			if (token.type == '(') {
				nesting++;
			} else if (token.type == ')') {
				assert(nesting);
				nesting--;
			}
			if (token.type == ',' && !nesting) {
				argi++;
				if (argi >= macro->n_params)
					error(token.pos, "too many macro arguments");
				args[argi] = argtokens + i + 1;
			} else {
				n_args[argi]++;
			}
		}
		if (macro->n_params && argi < macro->n_params - 1)
			error(token.pos, "too few macro arguments, expected %zu got %zu", macro->n_params, argi);

		struct token **expanded_args = emallocarray(macro->n_params, sizeof(*expanded_args));
		size_t *n_expanded_args = emallocarray(macro->n_params, sizeof(*n_expanded_args));
		for (size_t i = 0; i < macro->n_params; i++) {
			expanded_args[i] = NULL;
			n_expanded_args[i] = 0;
			expand_stream(&expanded_args[i], &n_expanded_args[i], args[i], n_args[i]);
		}

		struct token *expanded_body = 0;
		size_t n_expanded_body = 0;
		for (size_t i = 0; i < macro->n_tokens; i++) {
			struct token token = macro->tokens[i];
			if (token.type == TOK_PARAM) {
				n_expanded_body += n_expanded_args[token.i];
				expanded_body = ereallocarray(expanded_body, n_expanded_body, sizeof(*expanded_body));
				memcpy(expanded_body + (n_expanded_body - n_expanded_args[token.i]),
				    expanded_args[token.i], n_expanded_args[token.i] * sizeof(**expanded_args));
				if (n_expanded_args[token.i])
					expanded_body[n_expanded_body - n_expanded_args[token.i]].space = token.space;
				continue;
			}
			if (token.type == TOK_STRPARAM) {
				token.type = TOK_STR;
				token.src = stringify(&token.len, args[token.i], n_args[token.i]);
				expanded_body = ereallocarray(expanded_body, ++n_expanded_body, sizeof(*expanded_body));
				expanded_body[n_expanded_body - 1] = token;
				continue;
			}

			expanded_body = ereallocarray(expanded_body, ++n_expanded_body, sizeof(*expanded_body));
			expanded_body[n_expanded_body - 1] = token;
		}

		if (macro->has_concat)
			concat(&expanded_body, &n_expanded_body, true);

		macro->visited = true;
		expand_stream(out_tokens, n_out_tokens, expanded_body, n_expanded_body);

		free(args);
		free(n_args);
		free(expanded_args);
		free(n_expanded_args);
		free(expanded_body);
	} else if (macro->type == MAC_OBJ) {
		struct token *expanded_body = macro->tokens;
		size_t n_expanded_body = macro->n_tokens;
		if (macro->has_concat)
			concat(&expanded_body, &n_expanded_body, false);
		macro->visited = true;
		expand_stream(out_tokens, n_out_tokens, expanded_body, n_expanded_body);
		if (macro->has_concat)
			free(expanded_body);
	} else {
		struct token token;
		if (name == __line___symbol) {
			token.type = TOK_NUM;
			char *src = bmalloc(11);
			sprintf(src, "%u", file_stack[file_stack_size - 1].pos.line);
			token.src = src;
		} else if (name == __file___symbol) {
			token.type = TOK_STR;
			const char *path = file_stack[file_stack_size - 1].pos.file->path;
			size_t pathlen = strlen(path);
			token.len = 2 + pathlen;
			char *src = bmalloc(token.len + 1);
			src[0] = '"';
			memcpy(src + 1, path, pathlen);
			src[token.len - 1] = '"';
			src[token.len] = '\0';
			token.src = src;
		}
		*out_tokens = ereallocarray(*out_tokens, ++*n_out_tokens, sizeof(**out_tokens));
		(*out_tokens)[*n_out_tokens - 1] = token;
	}

	macro->visited = false;
}

void
init_lexer(const char *path)
{
	struct file *file = read_file(path);
	if (!file)
		eprintf("failed to open '%s':");
	file_stack[0].pos.file = file;
	file_stack[0].pos.line = 1;
	file_stack_size = 1;

	struct macro builtin = {.type = MAC_BUILTIN};
	table_add(&macros, __line___symbol, &builtin);
	table_add(&macros, __file___symbol, &builtin);
}

struct token
next_token()
{
	size_t start = file_stack[file_stack_size - 1].pos.idx;

	if (n_saved_tokens)
		return saved_tokens[saved_tokens_len - n_saved_tokens--];
	saved_tokens_len = 0;

	for (;;) {
		struct token token = next_raw(true);
		unsigned int newlines = 0;
		while (start == 0 || token.type == '\n') {
			if (token.type == '\n') {
				newlines++;
				token = next_raw(true);
			}
			while (token.type == '#') {
				newlines++;
				handle_directive();
				token = next_raw(true);
			}
			start = file_stack[file_stack_size - 1].pos.idx;
		}

		struct macro *macro;
		if (is_symbol(token) && (macro = table_get(&macros, token.src))) {
			struct token *tokens = NULL;
			size_t n_tokens = 0;
			int nesting = 1;
			bool first_iter = true;
			for (;;) {
				if (macro->type == MAC_FUNC) {
					if (first_iter && peek_raw().type != '(') {
						token.newlines = newlines;
						return token;
					}
					if (first_iter)
						next_raw(true);
					for (;;) {
						token = next_raw(true);
						if (token.type == TOK_EOF)
							error(token.pos, "unterminated macro invocation");
						if (token.type == '(') {
							nesting++;
						} else if (token.type == ')') {
							nesting--;
							if (!nesting)
								break;
						}
						tokens = ereallocarray(tokens, ++n_tokens, sizeof(*tokens));
						tokens[n_tokens - 1] = token;
					}
				}
				size_t n_prev_saved_tokens = saved_tokens_len;
				expand(&saved_tokens, &saved_tokens_len, token.src, macro, tokens, n_tokens);
				// Check for yet more macro's here, since the
				// previous macro could expand to a partial
				// macro invocation.
				bool new_macro = false;
				for (size_t i = n_prev_saved_tokens; i < saved_tokens_len; i++) {
					token = saved_tokens[i];
					if (is_symbol(token) && !token.disabled && (macro = table_get(&macros, token.src))
					    && ((i + 1 < saved_tokens_len && saved_tokens[i + 1].type == '(' )
					    || (i == saved_tokens_len - 1 || peek_raw().type == '('))) {
						if (i == saved_tokens_len - 1) {
							next_raw(true);
							n_tokens = saved_tokens_len - i - 1;
						} else {
							n_tokens = saved_tokens_len - i - 2;
						}
						tokens = ereallocarray(tokens, n_tokens, sizeof(*tokens));
						memcpy(tokens, saved_tokens + i + 2, n_tokens * sizeof(*tokens));
						saved_tokens_len = i;
						new_macro = true;
						nesting = 1;
						continue;
					}
					if (token.type == '(')
						nesting++;
					else if (token.type == ')')
						nesting--;
				}
				if (!new_macro)
					break;
				first_iter = false;
			}

			saved_tokens_cap = n_saved_tokens = saved_tokens_len;
			free(tokens);
			if (!saved_tokens_len)
				continue;
			token = saved_tokens[saved_tokens_len - n_saved_tokens--];
			token.newlines = newlines;
			return token;
		}

		token.newlines = newlines;
		return token;
	}
}
