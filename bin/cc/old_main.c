// The old version of main.c, with the tree-like AST for statements and expressions.
#if 0
#include <assert.h>
#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../util.h"
#include "log.h"
#include "balloc.h"
#include "table.h"
#include "cpp.h"

enum {
	TF_UNSIGNED = 1 << 0,

	// These flags are not useful after having parsing the type.
	TF_SIGNED = 1 << 1,
	TF_SHORT = 1 << 2,
	TF_LONG = 1 << 3,
	TF_LLONG = 1 << 4,

	TF_CONST = 1 << 5,
	TF_VOLATILE = 1 << 6,
};

enum {
	T_VOID,

	// These must be ordered in this way.
	T_CHAR,
	T_SHORT,
	T_INT,
	T_LONG,
	T_LLONG,

	T_FLOAT,
	T_DOUBLE,
	T_PTR,
	T_ARRAY,
	T_FUNC,
	T_TYPEDEF,
};

struct type {
	union {
		struct type *child; // The child type in the case of a pointer, array or function type.
		struct decl *tdef; // The type that a typedef refers to.
	};

	struct decl *params; // The types of the parameters of a function.
	size_t nparams;

	unsigned char flags;
	char kind;
};

struct scope {
	struct scope *parent;
	struct table idents;
	struct table tags;
};

enum {
	AST_INT,
	AST_IDENT,
	AST_UNOP,
	AST_BINOP,
	AST_CAST,
	AST_COND,
	AST_DECL,
	AST_RETURN,
	AST_IF,
};

struct ast {
	struct pos pos;
	unsigned int sethi_ullman; // The Sethi-Ullman number of the node.
	unsigned char kind;
};

struct ast_array {
	struct ast **asts;
	size_t nasts;
};

struct return_stmt {
	struct ast ast;
	struct expr *value;
};

struct if_stmt {
	struct ast ast;
	struct expr *cond;
	struct ast *if_branch, *else_branch;
};

struct expr {
	struct ast ast;
	struct type type;
};

struct int_expr {
	struct expr header;

	// The folded value of the entire expression.
	union {
		signed char sc;
		unsigned char uc;
		short ss;
		unsigned short us;
		int si;
		unsigned int ui;
		long sl;
		unsigned long ul;
		long long sll;
		unsigned long long ull;
	};
};

struct int_val {
	bool is_unsigned;
	union {
		long long s;
		unsigned long long u;
	};
};

struct ident {
	struct expr header;
	const char *ident;
	struct decl *decl;
};

enum {
	// NOTE: the other types of unary operators use the characters
        // used in the source code for their type.
	UNOP_PREINC = 128,
	UNOP_PREDEC,
	UNOP_POSTINC,
	UNOP_POSTDEC,
};
struct unop {
	struct expr header;
	struct expr *child;
	unsigned char op;
};

struct binop {
	struct expr header;
	struct expr *left, *right;
	int op; // This is the same as the type of the operator token.
};

struct cond {
	struct expr header;
	struct expr *cond, *left, *right;
};

struct cast {
	struct expr header;
	struct expr *child;
};

struct func {
	struct scope scope;
	struct ast_array asts;
	struct ast_array vars; // An array of all of the local variables.
	size_t code_off;
};

enum {
	STORE_DEFAULT,
	STORE_EXTERN,
	STORE_STATIC,
	STORE_TYPEDEF,
};

struct decl {
	struct ast header;
	// NOTE: storing this here means that the identifier is stored twice when a decl is in a table.
	const char *ident;
	struct type type;
	union {
		struct expr *value;
		struct func *body; // The function body, if this is a function definition.
	};
	size_t frame_off; // The offset into the function's stack frame, if this is a local variable of a function.
	char storage;
};

static struct token peeked_tokens[5];
static int n_peeked_tokens;

void
add_ast(struct ast_array *array, struct ast *ast)
{
	array->asts = ereallocarray(array->asts, array->nasts + 1, sizeof(*array->asts));
	array->asts[array->nasts++] = ast;
}

struct decl *
lookup(struct scope *scope, const char *ident)
{
	while (scope) {
		struct decl *decl = table_get(&scope->idents, ident);
		if (decl)
			return decl;
		scope = scope->parent;
	}
	return NULL;
}

// Returns the type's size, in bytes.
size_t
type_size(struct type *type)
{
	// NOTE: sizeof(void) is illegal, as is declaring things with type void.
	//       sizeof(<function type>) is also illegal.
	assert(type->kind != T_VOID);
	assert(type->kind != T_FUNC);
	switch (type->kind) {
	case T_CHAR: return 1;
	case T_SHORT: return 2;
	case T_INT: return 4;
	case T_LONG: return 8;
	case T_LLONG: return 8;
	case T_PTR: return 8;
	case T_FLOAT: return 4;
	case T_DOUBLE: return 8;
	default: assert(false);
	}
	return 0;
}

size_t
type_align(struct type *type)
{
	// NOTE: alignof(void) is illegal, as is declaring things with type void.
	//       alignof(<function type>) is also illegal.
	assert(type->kind != T_VOID);
	assert(type->kind != T_FUNC);
	switch (type->kind) {
	case T_CHAR: return 1;
	case T_SHORT: return 2;
	case T_INT: return 4;
	case T_LONG: return 8;
	case T_LLONG: return 8;
	case T_PTR: return 8;
	default: assert(false);
	}
	return 0;
}

size_t
decl_align(struct decl *decl)
{
	// TODO: the reason this function exists is to handle alignas(), so implement that.
	return type_align(&decl->type);
}

bool
types_equal(struct type *left, struct type *right)
{
	if (left->kind != right->kind)
		return false;
	if (left->kind == T_PTR)
		return types_equal(left->child, right->child);
	if (left->kind == T_FUNC)
		// TODO: check parameter types.
		return types_equal(left->child, right->child);
	if (left->kind == T_ARRAY)
		// TODO: check sizes.
		return types_equal(left->child, right->child);
	return true;
}

bool
is_int_type(struct type *type)
{
	return type->kind >= T_CHAR && type->kind <= T_LLONG;
}

// TODO: make these functions more portable?
long long
min_val_signed(int kind)
{
	if (kind == T_CHAR)
		return CHAR_MIN;
	if (kind == T_SHORT)
		return SHRT_MIN;
	if (kind == T_INT)
		return INT_MIN;
	if (kind == T_LONG)
		return LONG_MIN;
	return LLONG_MIN;
}

long long
max_val_signed(int kind)
{
	if (kind == T_CHAR)
		return CHAR_MAX;
	if (kind == T_SHORT)
		return SHRT_MAX;
	if (kind == T_INT)
		return INT_MAX;
	if (kind == T_LONG)
		return LONG_MAX;
	return LLONG_MAX;
}

unsigned long long
max_val_unsigned(int kind)
{
	if (kind == T_CHAR)
		return UCHAR_MAX;
	if (kind == T_SHORT)
		return USHRT_MAX;
	if (kind == T_INT)
		return UINT_MAX;
	if (kind == T_LONG)
		return ULONG_MAX;
	return ULLONG_MAX;
}

// NOTE: type must be an integer type.
void
promote(struct type *type)
{
	if (type->kind < T_INT) {
		type->kind = T_INT;
		type->flags &= ~TF_UNSIGNED;
	}
}

struct token
next_(struct scope *scope)
{
	struct token token = next_token();
	while (token.type == '\n')
		token = next_token();
	if (token.type == TOK_IDENT) {
		struct decl *decl = lookup(scope, token.src);
		if (decl && decl->storage == STORE_TYPEDEF) {
			token.type = TOK_TYPE;
			token.decl = decl;
		}
	}
	return token;
}

struct token
next(struct scope *scope)
{
	if (n_peeked_tokens) {
		struct token token = peeked_tokens[0];
		memmove(peeked_tokens, peeked_tokens + 1, (n_peeked_tokens - 1) * sizeof(struct token));
		n_peeked_tokens--;
		return token;
	}

	return next_(scope);
}

struct token
peek(struct scope *scope, int n)
{
	while (n_peeked_tokens < n)
		peeked_tokens[n_peeked_tokens++] = next_(scope);
	return peeked_tokens[n - 1];
}

void
addtype(struct type **first, struct type **parent, struct type **child, struct type *type)
{
	if (!*first)
		*first = type;
	if (!(*parent)->child) {
		*parent = type;
	} else {
		(*parent)->child = type;
		*parent = type;
	}
	type->child = *child;
}

void
parse_declarator_(struct scope *scope, struct type **first, struct type **parent, struct type **child, const char **oident)
{
	struct token token = peek(scope, 1);
	if (token.type == '*') {
		next(scope);
		parse_declarator_(scope, first, parent, child, oident);
		struct type *ptr = bmalloc(sizeof(*ptr));
		*ptr = (struct type){.kind = T_PTR};
		addtype(first, parent, child, ptr);
		return;
	}

	if (token.type == '(') {
		struct token tok2 = peek(scope, 2);
		if (tok2.type == TOK_IDENT || tok2.type == '(' || tok2.type == '*') {
			next(scope);
			parse_declarator_(scope, first, parent, child, oident);
			token = next(scope);
			if (token.type != ')')
				error(token.pos, "expected matching ')'");
		}
	} else if (token.type == TOK_IDENT) {
		next(scope);
		*oident = token.src;
	}

	while (peek(scope, 1).type == '[' || peek(scope, 1).type == '(') {
		token = next(scope);
		if (token.type == '[') {
			struct type *array = bmalloc(sizeof(*array));
			*array = (struct type){.kind = T_ARRAY};
			addtype(first, parent, child, array);
			token = next(scope);
			if (token.type != ']')
				error(token.pos, "expected ']'");
		} else {
			struct type *func = bmalloc(sizeof(*func));
			*func = (struct type){.kind = T_FUNC};
			addtype(first, parent, child, func);
			token = next(scope);
			if (token.type != ')')
				error(token.pos, "expected ')'");
		}
	}
}

// NOTE: base should point to a heap-allocated type.
struct type
parse_declarator(struct scope *scope, struct type *base, const char **oident)
{
	*oident = NULL;
	struct type *first = NULL;
	struct type *parent = base;
	struct type *child = base;
	parse_declarator_(scope, &first, &parent, &child, oident);
	return first ? *first : *base;
}

struct decl
parse_decl_base(struct scope *scope)
{
	struct decl decl = {0};
	decl.storage = STORE_DEFAULT;

	struct token token = peek(scope, 1);
	if (token.type != TOK_KEYWORD && token.type != TOK_TYPE)
		error(token.pos, "expected data type");
	while (peek(scope, 1).type == TOK_KEYWORD || peek(scope, 1).type == TOK_TYPE) {
		token = next(scope);
		if (token.type == TOK_TYPE) {
			decl.type.kind = T_TYPEDEF;
			decl.type.tdef = token.decl;
		} else if (token.src == typedef_symbol) {
			if (decl.storage)
				error(token.pos, "you can only specify one storage class for declarations");
			decl.storage = STORE_TYPEDEF;
		} else if (token.src == static_symbol) {
			if (decl.storage)
				error(token.pos, "you can only specify one storage class for declarations");
			decl.storage = STORE_STATIC;
		} else if (token.src == extern_symbol) {
			if (decl.storage)
				error(token.pos, "you can only specify one storage class for declarations");
			decl.storage = STORE_EXTERN;
		} else if (token.src == short_symbol) {
			if (decl.type.flags & TF_SHORT)
				error(token.pos, "just use 'char' if you want something shorter");
			decl.type.flags |= TF_SHORT;
		} else if (token.src == long_symbol) {
			if (decl.type.flags & TF_LLONG)
				error(token.pos, "'long long long' is too long");
			if (decl.type.flags & TF_LONG)
				decl.type.flags |= TF_LLONG;
			else
				decl.type.flags |= TF_LONG;
		} else if (token.src == const_symbol) {
			if (decl.type.flags & TF_CONST)
				error(token.pos, "what do you mean, 'const const'?");
			decl.type.flags |= TF_CONST;
		} else if (token.src == unsigned_symbol) {
			if (decl.type.flags & TF_UNSIGNED)
				error(token.pos, "just one 'unsigned' will do");
			if (decl.type.flags & TF_SIGNED)
				error(token.pos, "what do you want, signed or unsigned?");
			decl.type.flags |= TF_UNSIGNED;
		} else if (token.src == signed_symbol) {
			if (decl.type.flags & TF_SIGNED)
				error(token.pos, "just one 'signed' will do");
			if (decl.type.flags & TF_UNSIGNED)
				error(token.pos, "what do you want, signed or unsigned?");
			decl.type.flags |= TF_SIGNED;
		} else if (token.src == void_symbol) {
			if (decl.type.kind)
				error(token.pos, "please pick just one data type");
			decl.type.kind = T_VOID;
		} else if (token.src == char_symbol) {
			if (decl.type.kind)
				error(token.pos, "please pick just one data type");
			decl.type.kind = T_CHAR;
		} else if (token.src == int_symbol) {
			if (decl.type.kind)
				error(token.pos, "please pick just one data type");
			decl.type.kind = T_INT;
		} else if (token.src == float_symbol) {
			if (decl.type.kind)
				error(token.pos, "please pick just one data type");
			decl.type.kind = T_FLOAT;
		} else if (token.src == double_symbol) {
			if (decl.type.kind)
				error(token.pos, "please pick just one data type");
			decl.type.kind = T_DOUBLE;
		} else {
			error(token.pos, "unexpected '%s' in declaration", token.src);
		}
	}
	if (!decl.type.kind)
		decl.type.kind = T_INT;
	if ((decl.type.flags & TF_LONG) && (decl.type.flags & TF_SHORT))
		error(token.pos, "pick either short or long; you can't have both");
	if (decl.type.kind != T_INT && decl.type.kind != T_CHAR && ((decl.type.flags & TF_UNSIGNED)
	    || (decl.type.flags & TF_SIGNED)))
		error(token.pos, "floating-point numbers are always signed");
	if (decl.type.kind == T_INT) {
		if (decl.type.flags & TF_LLONG)
			decl.type.kind = T_LLONG;
		else if (decl.type.flags & TF_LONG)
			decl.type.kind = T_LONG;
		else if (decl.type.flags & TF_SHORT)
			decl.type.kind = T_SHORT;
	}

	return decl;
}

bool
starts_decl(struct token token)
{
	if (token.type == TOK_TYPE)
		return true;

	const char *keywords[] = {
		void_symbol, char_symbol, short_symbol, int_symbol, long_symbol, float_symbol, double_symbol, signed_symbol, unsigned_symbol, bool_symbol,
		struct_symbol, union_symbol, enum_symbol, typedef_symbol, extern_symbol, static_symbol, auto_symbol, register_symbol,
		const_symbol, restrict_symbol, volatile_symbol, inline_symbol,
	};
	if (token.type == TOK_KEYWORD) {
		for (size_t i = 0; i < LEN(keywords); i++) {
			if (token.src == keywords[i])
				return true;
		}
	}

	return false;
}

struct int_val
get_int_value(struct int_expr *expr)
{
	struct type *type = &expr->header.type;
	if (type->flags & TF_UNSIGNED) {
		if (type->kind == T_CHAR)
			return (struct int_val) {true, {.u = expr->uc}};
		if (type->kind == T_SHORT)
			return (struct int_val) {true, {.u = expr->us}};
		if (type->kind == T_INT)
			return (struct int_val) {true, {.u = expr->ui}};
		if (type->kind == T_LONG)
			return (struct int_val) {true, {.u = expr->ul}};
		if (type->kind == T_LLONG)
			return (struct int_val) {true, {.u = expr->ull}};
		assert(false);
	} else {
		if (type->kind == T_CHAR)
			return (struct int_val) {false, {.s = expr->sc}};
		if (type->kind == T_SHORT)
			return (struct int_val) {false, {.s = expr->ss}};
		if (type->kind == T_INT)
			return (struct int_val) {false, {.s = expr->si}};
		if (type->kind == T_LONG)
			return (struct int_val) {false, {.s = expr->sl}};
		if (type->kind == T_LLONG)
			return (struct int_val) {false, {.s = expr->sll}};
		assert(false);
	}
	return (struct int_val){0};
}

void
set_int_value(struct int_expr *expr, struct int_val value)
{
	struct type *type = &expr->header.type;
	if (type->flags & TF_UNSIGNED) {
		unsigned long long v;
		if (value.is_unsigned) v = value.u;
		else                   v = value.s;
		if (v > max_val_unsigned(type->kind))
			warning(expr->header.ast.pos, "constant expression overflows its type's maximum value");
		if (type->kind == T_CHAR)
			expr->uc = (unsigned char)v;
		else if (type->kind == T_SHORT)
			expr->us = (unsigned short)v;
		else if (type->kind == T_INT)
			expr->ui = (unsigned int)v;
		else if (type->kind == T_LONG)
			expr->ul = (unsigned long)v;
		else if (type->kind == T_LLONG)
			expr->ull = v;
		else
			assert(false);
	} else {
		long long v;
		if (value.is_unsigned) v = value.u;
		else                   v = value.s;
		if (v > max_val_signed(type->kind))
			warning(expr->header.ast.pos, "constant expression overflows its type's maximum value");
		if (v < min_val_signed(type->kind))
			warning(expr->header.ast.pos, "constant expression underflows its type's minimum value");
		if (type->kind == T_CHAR)
			expr->sc = v;
		else if (type->kind == T_SHORT)
			expr->ss = v;
		else if (type->kind == T_INT)
			expr->si = v;
		else if (type->kind == T_LONG)
			expr->sl = v;
		else if (type->kind == T_LLONG)
			expr->sll = v;
		else
			assert(false);
	}
}

struct type
parse_typename(struct scope *scope)
{
	struct pos pos = peek(scope, 1).pos;
	struct decl decl = parse_decl_base(scope);
	if (decl.storage)
		error(pos, "the storage class may not be specified in a type name");

	struct type *base_type = bmalloc(sizeof(*base_type));
	*base_type = decl.type;
	const char *ident;
	struct type type = parse_declarator(scope, base_type, &ident);
	if (ident)
		error(pos, "a type name may not contain an identifier");

	return type;
}

bool
is_digit_in_base(int c, int base)
{
	if (base == 8)
		return c >= '0' && c <= '7';
	if (base == 10)
		return c >= '0' && c <= '9';
	if (base == 16)
		return (c >= '0' && c <= '9') || (tolower(c) >= 'a' && tolower(c) <= 'f');
	assert(false);
	return false;
}

int
digit_value(int c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	return tolower(c) - 'a' + 10;
}

// TODO: currently, the expression parser wastes a lot of memory when folding constant expressions,
//       because it first allocates the subexpressions, and then throws them away.
struct expr *parse_expr(struct scope *);

struct expr *
parse_lit_expr(struct scope *scope)
{
	struct token token = next(scope);
	if (token.type == TOK_NUM) {
		struct int_expr *expr = bmalloc(sizeof(*expr));
		*expr = (struct int_expr){0};
		expr->header.ast.kind = AST_INT;
		expr->header.ast.pos = token.pos;

		int base = 10;
		size_t i = 0;
		if (token.len >= 2 && token.src[0] == '0' && tolower(token.src[1] == 'x')) {
			base = 16;
			i = 2;
		} else if (token.len >= 2 && token.src[0] == '0') {
			base = 8;
			i = 1;
		}

		// TODO: error on overflow.
		unsigned long long value = 0;
		for (; i < token.len; i++) {
			char c = tolower(token.src[i]);
			if (c == 'u' || c == 'l')
				break;
			if (!is_digit_in_base(c, base))
				error(token.pos, "TODO: handle parsing of more complex number literals");
			value = (value * base) + digit_value(c);
		}

		bool sign = true;
		bool is_unsigned = base != 10;
		if (i < token.len && tolower(token.src[i]) == 'u') {
			is_unsigned = true;
			sign = false;
			i++;
		}

		unsigned char min_kind = T_INT;
		if (i < token.len && tolower(token.src[i]) == 'l') {
			min_kind = T_LONG;
			i++;
			if (i < token.len && tolower(token.src[i]) == 'l') {
				min_kind = T_LLONG;
				i++;
			}
		}

		if (i < token.len && tolower(token.src[i]) == 'u') {
			if (is_unsigned)
				error(token.pos, "integer literal has multiple 'u' suffixes");
			is_unsigned = true;
			sign = false;
			i++;
		}

		if (i < token.len)
			error(token.pos, "extraenous suffix characters on integer literals");

		char value_kind;
		bool value_unsigned = false;
		if (value > LLONG_MAX) {
			if (!is_unsigned)
				error(token.pos, "the integer literal is too large for any signed type; use the 'u' suffix instead");
			value_kind = T_LLONG;
			value_unsigned = true;
		} else if (is_unsigned && value > LONG_MAX && value <= ULONG_MAX) {
			value_kind = T_LONG;
			value_unsigned = true;
		} else if (sign && value > LONG_MAX) {
			value_kind = T_LLONG;
		} else if (is_unsigned && value > INT_MAX && value <= UINT_MAX) {
			value_kind = T_INT;
			value_unsigned = true;
		} else if (sign && value > INT_MAX) {
			value_kind = T_LONG;
		} else {
			value_kind = T_INT;
			value_unsigned = !sign;
		}

		expr->header.type.kind = MAX(min_kind, value_kind);
		expr->header.type.flags |= value_unsigned ? TF_UNSIGNED : 0;

		set_int_value(expr, (struct int_val) {true, {.u = value}});
		return &expr->header;
	}
	if (token.type == TOK_CHAR) {
		// TODO: handle escape sequences.
		if (token.len > 3)
			error(token.pos, "TODO: multibyte character literals are not yet supported");

		struct int_expr *expr = bmalloc(sizeof(*expr));
		*expr = (struct int_expr){0};
		expr->header.ast.kind = AST_INT; // TODO: should character literals have a different AST node type?
		expr->header.ast.pos = token.pos;
		expr->header.type.kind = T_INT;
		set_int_value(expr, (struct int_val) {true, {.u = token.src[1]}});
		return &expr->header;
	}
	if (token.type == TOK_IDENT) {
		struct decl *decl = lookup(scope, token.src);
		if (!decl)
			error(token.pos, "use of undeclared identifier '%.*s'", (int)token.len, token.src);

		struct ident *ident = bmalloc(sizeof(*ident));
		*ident = (struct ident){0};
		ident->header.ast.kind = AST_IDENT;
		ident->header.ast.pos = token.pos;
		ident->header.type = decl->type;
		ident->ident = token.src;
		ident->decl = decl;
		return &ident->header;
	}
	if (token.type == '(') {
		struct expr *expr = parse_expr(scope);
		token = next(scope);
		if (token.type != ')')
			error(token.pos, "expected a matching ')' to close the expression");
		return expr;
	}
	error(token.pos, "TODO: handle more types of literals");
}

struct expr *parse_cast_expr(struct scope *);

struct expr *
parse_unary_expr(struct scope *scope)
{
	struct token token = peek(scope, 1);
	if (token.type == '&' || token.type == '*' || token.type == '+' ||
	    token.type == '-' || token.type == '~' || token.type == '!' ||
	    token.type == TOK_TWICE('+') || token.type == TOK_TWICE('-')) {
		next(scope);

		struct expr *child = parse_cast_expr(scope);
		struct expr header = {0};
		header.ast.kind = AST_UNOP;
		header.ast.pos = token.pos;
		if (token.type == '!') {
			header.type.kind = T_INT;
		} else {
			header.type = child->type;
			if (!is_int_type(&header.type))
				error(header.ast.pos, "only integer operands are supported for unary expressions");
			promote(&header.type);
		}

		if (child->ast.kind == AST_INT &&
		    (token.type == '+' || token.type == '-' || token.type == '~' || token.type == '!')) {
			struct int_val int_val = get_int_value((struct int_expr *)child);
			struct int_expr *expr = bmalloc(sizeof(*expr));
			*expr = (struct int_expr) {0};
			expr->header = header;
			expr->header.ast.kind = AST_INT;
			switch (token.type) {
			case '+':
				break;
			case '-':
				if (int_val.is_unsigned) int_val.u = -int_val.u;
				else                     int_val.s = -int_val.s;
				break;
			case '~':
				if (int_val.is_unsigned) int_val.u = ~int_val.u;
				else                     int_val.s = ~int_val.s;
				break;
			case '!':
				if (int_val.is_unsigned) int_val.u = !int_val.u;
				else                     int_val.s = !int_val.s;
				break;
			default: assert(false); // unreachable
			}
			set_int_value(expr, int_val);
			return &expr->header;
		} else {
			struct unop *unop = bmalloc(sizeof(*unop));
			*unop = (struct unop) {0};
			unop->header = header;
			if (token.type == TOK_TWICE('+'))
				unop->op = UNOP_PREINC;
			else if (token.type == TOK_TWICE('-'))
				unop->op = UNOP_PREDEC;
			else
				unop->op = token.type;
			unop->child = child;
			return &unop->header;
		}
	}
	return parse_lit_expr(scope);
}

struct expr *
parse_cast_expr(struct scope *scope)
{
	// NOTE: we use starts_decl here even though storage classes are not allowed to be specified,
	//       since we want to report a good error message when that happens.
	if (peek(scope, 1).type == '(' && starts_decl(peek(scope, 2))) {
		struct token token = next(scope);

		struct expr header = {0};
		header.ast.kind = AST_CAST;
		header.ast.pos = token.pos;
		header.type = parse_typename(scope);
		if (header.type.kind == T_FUNC)
			error(header.ast.pos, "casting to a function type is not allowed");
		if (!is_int_type(&header.type))
			error(header.ast.pos, "non-integer casts are not supported right now");

		token = next(scope);
		if (token.type != ')')
			error(token.pos, "expected matching ')' in type cast");

		struct expr *child = parse_cast_expr(scope);
		if (!is_int_type(&child->type))
			error(header.ast.pos, "non-integer casts are not supported right now");

		if (child->ast.kind == AST_INT) {
			// NOTE: the cast is automatically handled by get_int_value/set_int_value.
			struct int_expr *expr = bmalloc(sizeof(*expr));
			*expr = (struct int_expr) {0};
			expr->header = header;
			expr->header.ast.kind = AST_INT;
			struct int_val int_val = get_int_value((struct int_expr *)child);
			set_int_value(expr, int_val);
			return &expr->header;
		} else {
			struct cast *cast = bmalloc(sizeof(*cast));
			*cast = (struct cast) {0};
			cast->header = header;
			cast->child = child;
			return &cast->header;
		}
	}
	return parse_unary_expr(scope);
}

// TODO: this is (almost) a copypasta from cpp.c, there is probably a better place to put this
int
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
	return -1;
}

bool
is_comparison(int type)
{
	switch (type) {
	case TOK_EQOP('='):
	case TOK_EQOP('!'):
	case '<':
	case '>':
	case TOK_EQOP('<'):
	case TOK_EQOP('>'):
		return true;
	default:
		return false;
	}
}

struct type
convert(struct type *ltype, struct type *rtype)
{
	struct type type;
	assert(is_int_type(ltype));
	assert(is_int_type(rtype));
	bool same_signedness = (ltype->flags & TF_UNSIGNED) == (rtype->flags & TF_UNSIGNED);
	if (ltype->kind == rtype->kind && same_signedness) {
		// If both operands have the same type, then no further conversion is needed.
		type = *ltype;
	} else if (same_signedness) {
		// Otherwise, if both operands have signed integer types or both have unsigned
		// integer types, the operand with the type of lesser integer conversion rank is
		// converted to the type of the operand with greater rank.
		type.kind = MAX(ltype->kind, rtype->kind);
		type.flags |= ltype->flags & TF_UNSIGNED;
	} else {
		struct type *unsign = ltype->flags & TF_UNSIGNED ? ltype : rtype;
		struct type *sign = ltype->flags & TF_UNSIGNED ? rtype : ltype;
		if (unsign->kind >= sign->kind) {
			// Otherwise, if the operand that has unsigned integer type has rank greater or
			// equal to the rank of the type of the other operand, then the operand with
			// signed integer type is converted to the type of the operand with unsigned
			// integer type.
			type = *unsign;
		} else if (max_val_signed(sign->kind) >= max_val_signed(unsign->kind)) {
			// Otherwise, if the type of the operand with signed integer type can represent
			// all of the values of the type of the operand with unsigned integer type, then
			// the operand with unsigned integer type is converted to the type of the
			// operand with signed integer type.
			type = *sign;
		} else {
			// Otherwise, both operands are converted to the unsigned integer type
			// corresponding to the type of the operand with signed integer type.
			type = *sign;
			type.flags |= TF_UNSIGNED;
		}
	}
	promote(&type);
	return type;
}

// Makes sure that either none or both int_vals are unsigned.
void
convert_signedness(struct int_val *left, struct int_val *right)
{
	if (left->is_unsigned || right->is_unsigned) {
		if (!left->is_unsigned)  left->u = left->s;
		if (!right->is_unsigned) right->u = right->s;
	}
}

struct expr *
parse_infix_expr(struct scope *scope, int prec)
{
	struct expr *left = parse_cast_expr(scope);

	for (;;) {
		struct token op = peek(scope, 1);
		int lprec = precedence(op.type);
		if (lprec < prec)
			break;
		next(scope);

		struct expr header = {0};
		header.ast.kind = AST_BINOP;
		header.ast.pos = op.pos;

		struct expr *right = parse_infix_expr(scope, lprec + 1);
		if (!is_int_type(&left->type) || !is_int_type(&right->type))
			error(header.ast.pos, "currently only integer types are supported in infix expressions");

		if (is_comparison(op.type))
			header.type.kind = T_INT;
		else
			header.type = convert(&left->type, &right->type);

		if (left->ast.kind == AST_INT && right->ast.kind == AST_INT) {
			struct int_expr *expr = bmalloc(sizeof(*expr));
			*expr = (struct int_expr) {0};
			expr->header = header;
			expr->header.ast.kind = AST_INT;

			struct int_val leftval = get_int_value((struct int_expr *)left);
			struct int_val rightval = get_int_value((struct int_expr *)right);
			convert_signedness(&leftval, &rightval);
			bool is_unsigned = leftval.is_unsigned;
			struct int_val result = {.is_unsigned = is_unsigned};
			if (is_unsigned) {
				switch (op.type) {
				case '+':
					if (rightval.u > ULLONG_MAX - leftval.u)
						warning(op.pos, "result of '+' operator overflows to %llu", leftval.u + rightval.u);
					result.u = leftval.u + rightval.u;
					break;
				case '-':
					if (rightval.u > leftval.u)
						warning(op.pos, "result of '-' operator underflows to %llu", leftval.u - rightval.u);
					result.u = leftval.u - rightval.u;
					break;
				case '*':
					if (rightval.u > ULLONG_MAX / leftval.u)
						warning(op.pos, "result of '*' operator overflows to %llu", leftval.u * rightval.u);
					result.u = leftval.u * rightval.u;
					break;
				case '/':
					if (!rightval.u)
						error(op.pos, "division by zero");
					result.u = leftval.u / rightval.u;
					break;
				case '%':
					if (!rightval.u)
						error(op.pos, "division by zero");
					result.u = leftval.u % rightval.u;
					break;
				case TOK_TWICE('<'):
					if (rightval.u >= sizeof(rightval.u) * CHAR_BIT)
						warning(op.pos, "right-hand side of '<<' operator is larger than the maximum bit width");
					result.u = leftval.u << rightval.u;
					break;
				case TOK_TWICE('>'):
					if (rightval.u >= sizeof(rightval.u) * CHAR_BIT)
						warning(op.pos, "right-hand side of '>>' operator is larger than the maximum bit width");
					result.u = leftval.u >> rightval.u;
					break;
				case '&':
					result.u = leftval.u & rightval.u;
					break;
				case '|':
					result.u = leftval.u | rightval.u;
					break;
				case '^':
					result.u = leftval.u ^ rightval.u;
					break;
				case TOK_EQOP('='):
					result.u = leftval.u == rightval.u;
					break;
				case TOK_EQOP('!'):
					result.u = leftval.u != rightval.u;
					break;
				case '<':
					result.u = leftval.u < rightval.u;
					break;
				case '>':
					result.u = leftval.u > rightval.u;
					break;
				case TOK_EQOP('<'):
					result.u = leftval.u <= rightval.u;
					break;
				case TOK_EQOP('>'):
					result.u = leftval.u >= rightval.u;
					break;
				case TOK_TWICE('&'):
					result.u = leftval.u && rightval.u;
					break;
				case TOK_TWICE('|'):
					result.u = leftval.u || rightval.u;
					break;
				}
			} else {
				long long value;
				// TODO: should these be warnings instead of errors?
				switch (op.type) {
				case '+':
					if (leftval.s > 0 && rightval.s > LLONG_MAX - leftval.s) {
						value = LLONG_MIN + rightval.s - (LLONG_MAX - leftval.s + 1);
						error(op.pos, "result of '+' operator overflows to %lld", value);
					} else if (leftval.s < 0 && rightval.s < LLONG_MIN - leftval.s) {
						value = LLONG_MAX + rightval.s - (LLONG_MIN - leftval.s - 1);
						error(op.pos, "result of '+' operator underflows to %lld", value);
					}
					result.s = leftval.s + rightval.s;
					break;
				case '-':
					if (leftval.s > 0 && rightval.s < leftval.s - LLONG_MAX) {
						value = LLONG_MIN + rightval.s + (LLONG_MAX - leftval.s + 1);
						error(op.pos, "result of '-' operator overflows to %lld", value);
					} else if (leftval.s < 0 && rightval.s > leftval.s - LLONG_MIN) {
						value = LLONG_MAX + rightval.s + (LLONG_MIN - leftval.s - 1);
						error(op.pos, "result of '-' operator underflows to %lld", value);
					}
					result.s = leftval.s - rightval.s;
					break;
				case '*':
					if (leftval.s > 0) {
						if (rightval.s > 0 && leftval.s > LLONG_MAX / rightval.s)
							error(op.pos, "result of '*' operator overflows");
						else if (rightval.s < 0 && rightval.s < LLONG_MIN / leftval.s)
							error(op.pos, "result of '*' operator underflows");
					} else if (leftval.s < 0) {
						if (rightval.s > 0 && leftval.s < LLONG_MIN / rightval.s)
							error(op.pos, "result of '*' operator overflows");
						else if (rightval.s < 0 && rightval.s < LLONG_MAX / leftval.s)
							error(op.pos, "result of '*' operator underflows");
					}
					result.s = leftval.s * rightval.s;
					break;
				case '/':
					if (!rightval.s)
						error(op.pos, "division by zero");
					// NOTE: this check assumes 2's complement.
					if (leftval.s == LLONG_MIN && rightval.s == -1)
						error(op.pos, "result of '/' operator overflows to 0");
					result.s = leftval.s / rightval.s;
					break;
				case '%':
					if (!rightval.s)
						error(op.pos, "division by zero");
					// NOTE: this check assumes 2's complement.
					if (leftval.s == LLONG_MIN && rightval.s == -1)
						error(op.pos, "result of '%%' operator overflows to 0");
					result.s = leftval.s % rightval.s;
					break;
				case TOK_TWICE('<'):
					if (rightval.s < 0)
						error(op.pos, "right-hand side of '<<' operator is negative");
					if (rightval.s >= (int)sizeof(rightval.s) * CHAR_BIT - 1)
						error(op.pos, "right-hand side of '<<' operator is larger than the maximum bit width");
					result.s = leftval.s << rightval.s;
					break;
				case TOK_TWICE('>'):
					if (rightval.s < 0)
						error(op.pos, "right-hand side of '>>' operator is negative");
					if (rightval.s >= (int)sizeof(rightval.s) * CHAR_BIT - 1)
						error(op.pos, "right-hand side of '>>' operator is larger than the maximum bit width");
					result.s = leftval.s >> rightval.s;
					break;
				case '&':
					result.s = leftval.s & rightval.s;
					break;
				case '|':
					result.s = leftval.s | rightval.s;
					break;
				case '^':
					result.s = leftval.s ^ rightval.s;
					break;
				case TOK_EQOP('='):
					result.s = leftval.s == rightval.s;
					break;
				case TOK_EQOP('!'):
					result.s = leftval.s != rightval.s;
					break;
				case '<':
					result.s = leftval.s < rightval.s;
					break;
				case '>':
					result.s = leftval.s > rightval.s;
					break;
				case TOK_EQOP('<'):
					result.s = leftval.s <= rightval.s;
					break;
				case TOK_EQOP('>'):
					result.s = leftval.s >= rightval.s;
					break;
				case TOK_TWICE('&'):
					result.s = leftval.s && rightval.s;
					break;
				case TOK_TWICE('|'):
					result.s = leftval.s || rightval.s;
					break;
				}
			}
			set_int_value(expr, result);
			left = &expr->header;
		} else {
			struct binop *binop = bmalloc(sizeof(*binop));
			*binop = (struct binop) {0};
			binop->header = header;
			binop->op = op.type;
			binop->left = left;
			binop->right = right;
			left = &binop->header;
		}
	}

	return left;
}

struct expr *
parse_cond_expr(struct scope *scope)
{
	struct expr *cond = parse_infix_expr(scope, 0);

	struct token token = peek(scope, 1);
	if (token.type != '?')
		return cond;
	next(scope);

	struct expr header = {0};
	header.ast.kind = AST_COND;
	header.ast.pos = token.pos;

	struct expr *left = parse_expr(scope);

	token = next(scope);
	if (token.type != ':')
		error(token.pos, "expected ':' in conditional expression");

	struct expr *right = parse_cond_expr(scope);

	if (!is_int_type(&cond->type) 
		|| !is_int_type(&left->type) 
		|| !is_int_type(&right->type))
		error(cond->ast.pos, "non-integer types are not yet supported in conditional expressions");
	header.type = convert(&left->type, &right->type);

	if (cond->ast.kind == AST_INT && left->ast.kind == AST_INT && right->ast.kind == AST_INT) {
		struct int_expr *expr = bmalloc(sizeof(*expr));
		*expr = (struct int_expr) {0};
		expr->header = header;
		expr->header.ast.kind = AST_INT;

		struct int_val cond_val = get_int_value((struct int_expr *)cond);
		struct int_val left_val = get_int_value((struct int_expr *)left);
		struct int_val right_val = get_int_value((struct int_expr *)right);
		convert_signedness(&left_val, &right_val);
		bool cond_bool = cond_val.is_unsigned ? !!cond_val.u : !!cond_val.s;
		set_int_value(expr, cond_bool ? left_val : right_val);

		return &expr->header;
	} else {
		struct cond *cond_expr = bmalloc(sizeof(*cond_expr));
		*cond_expr = (struct cond) {0};
		cond_expr->header = header;
		cond_expr->cond = cond;
		cond_expr->left = left;
		cond_expr->right = right;
		return &cond_expr->header;
	}
}

bool
is_assign_op(int type)
{
	switch (type) {
	case '=':
	case TOK_EQOP('+'):
	case TOK_EQOP('-'):
	case TOK_EQOP('*'):
	case TOK_EQOP('/'):
	case TOK_EQOP('%'):
	case TOK_EQOP('&'):
	case TOK_EQOP('|'):
	case TOK_EQOP('^'):
	case TOK_EQOP(TOK_TWICE('<')):
	case TOK_EQOP(TOK_TWICE('>')):
		return true;
	default:
		return false;
	}
}

struct expr *
parse_assign_expr(struct scope *scope)
{
	struct expr *left = parse_cond_expr(scope);

	struct token token = peek(scope, 1);
	if (!is_assign_op(token.type))
		return left;
	next(scope);

	// TODO: check if left is an lvalue.
	struct binop *binop = bmalloc(sizeof(*binop));
	*binop = (struct binop) {0};
	binop->header.ast.kind = AST_BINOP;
	binop->header.ast.pos = token.pos;
	binop->op = token.type;
	binop->left = left;
	binop->right = parse_assign_expr(scope);
	binop->header.type = left->type;

	return &binop->header;
}

struct expr *
parse_expr(struct scope *scope)
{
	return parse_assign_expr(scope);
}

void parse_decl(struct scope *, struct ast_array *, struct func *);

struct ast *
parse_stmt(struct scope *scope)
{
	struct token token = peek(scope, 1);
	struct token first_token = token;
	if (token.type == TOK_KEYWORD && token.src == return_symbol) {
		next(scope);

		struct return_stmt *stmt = bmalloc(sizeof(*stmt));
		stmt->ast.kind = AST_RETURN;
		stmt->ast.pos = first_token.pos;
		stmt->value = NULL;

		token = peek(scope, 1);
		if (token.type != ';') {
			stmt->value = parse_expr(scope);
			token = peek(scope, 1);
			if (token.type != ';')
				error(token.pos, "expected ';' after return statement");
		}
		next(scope);

		return &stmt->ast;
	} else if (token.type == TOK_KEYWORD && token.src == if_symbol) {
		next(scope);

		token = next(scope);
		if (token.type != '(')
			error(token.pos, "expected '(' after if");

		struct expr *cond = parse_expr(scope);

		token = next(scope);
		if (token.type != ')')
			error(token.pos, "expected ')' after if condition");

		struct ast *if_branch = parse_stmt(scope);

		struct if_stmt *stmt = bmalloc(sizeof(*stmt));
		stmt->ast.kind = AST_IF;
		stmt->ast.pos = first_token.pos;
		stmt->cond = cond;
		stmt->if_branch = if_branch;
		stmt->else_branch = NULL;

		token = peek(scope, 1);
		if (token.type == TOK_KEYWORD && token.src == else_symbol) {
			next(scope);
			stmt->else_branch = parse_stmt(scope);
		}

		return &stmt->ast;
	}

	struct expr *expr = parse_expr(scope);
	token = next(scope);
	if (token.type != ';')
		error(token.pos, "expected ';' after an expression");

	return &expr->ast;
}

void
parse_ast(struct scope *scope, struct ast_array *array, struct func *func)
{
	if (starts_decl(peek(scope, 1))) {
		parse_decl(scope, array, func);
		return;
	}

	struct ast *stmt = parse_stmt(scope);
	add_ast(array, stmt);
}

// Parses declarations, and adds them to the given scope and array (the array is optional and may be NULL).
// If a local variable is declared, it is added to func->vars.
void
parse_decl(struct scope *scope, struct ast_array *array, struct func *func)
{
	struct decl base_decl = parse_decl_base(scope);
	struct type *base_type = bmalloc(sizeof(*base_type));
	*base_type = base_decl.type;

	int declnum = 0;
	bool func_def = false;
	struct token token = peek(scope, 1);
	do {
		struct decl *new_decl = bmalloc(sizeof(*new_decl));
		*new_decl = base_decl;
		new_decl->header.kind = AST_DECL;
		new_decl->header.pos = peek(scope, 1).pos;

		new_decl->type = parse_declarator(scope, base_type, &new_decl->ident);
		if (new_decl->type.child && !new_decl->ident)
			error(new_decl->header.pos, "please name your variables", new_decl->type.kind);
		if (new_decl->type.kind == T_VOID)
			error(new_decl->header.pos, "declarations with type 'void' are not allowed");

#if 0
		printf("declaring %s with type %d\n", new_decl->ident, new_decl->type.kind);
		for (struct type *child = new_decl->type.child; child; child = child->child)
			printf("    child type %d\n", child->kind);
#endif

		func_def = new_decl->type.kind == T_FUNC && peek(scope, 1).type == '{';
		if (func_def && scope->parent)
			error(new_decl->header.pos, "functions may only be defined at the top-level scope");

		struct decl *prev_decl = table_get(&scope->idents, new_decl->ident);
		if (prev_decl) {
			if (func_def && prev_decl->body)
				error(new_decl->header.pos, "redefinition of function '%s'", new_decl->ident);
			// TODO: double declarations are also not allowed if there are initializers
			//       or if we're not at file scope.
			if (!types_equal(&new_decl->type, &prev_decl->type))
				error(new_decl->header.pos, "incompatible redeclaration of '%s'", new_decl->ident);
		}
		table_add(&scope->idents, new_decl->ident, new_decl);
		if (array)
			add_ast(array, &new_decl->header);
		if (func && new_decl->type.kind != T_FUNC)
			add_ast(&func->vars, &new_decl->header);

		if (func_def) {
			if (declnum > 0)
				error(new_decl->header.pos, "you can't declare variables before a function definition");

			new_decl->body = bmalloc(sizeof(*new_decl->body));
			*new_decl->body = (struct func){0};
			new_decl->body->scope.parent = scope;

			next(scope);
			while (peek(scope, 1).type != '}')
				parse_ast(&new_decl->body->scope, &new_decl->body->asts, new_decl->body);
			next(scope);
			break;
		}

		token = next(scope);

		declnum++;
	} while (token.type == ',');

	if (!func_def && token.type != ';')
		error(token.pos, "expected ';'");
}

/////////////////////////
// X64 code generation
/////////////////////////

enum {
	// Zero means no operand.
	OP_REG = 1,
	OP_REG8,
	OP_REG16,
	OP_REG32,
	OP_REG64,
	OP_IMM,
	OP_IMM8,
	OP_IMM16,
	OP_IMM32,
	OP_IMM64,
	OP_MEM,
	OP_RM8,
	OP_RM16,
	OP_RM32,
	OP_RM64,
};

enum x64_reg {
	// Generic registers
	X64REG_GA,
	X64REG_GC,
	X64REG_GD,
	X64REG_GB,
	X64REG_GSP,
	X64REG_GBP,
	X64REG_GSI,
	X64REG_GDI,
	X64REG_G8,
	X64REG_G9,
	X64REG_G10,
	X64REG_G11,
	X64REG_G12,
	X64REG_G13,
	X64REG_G14,
	X64REG_G15,

	X64REG_REG = 7, // TODO: rename this, it refers to the non-extended register value used in instruction encoding.
	X64REG_BASE = 15,
	X64REG_EXT = 1 << 3,
	X64REG_SIZE = 7 << 4,
	X64REG_8BIT = 0 << 4,
	X64REG_16BIT = 1 << 4,
	X64REG_32BIT = 2 << 4,
	X64REG_64BIT = 3 << 4,

	X64REG_EAX = X64REG_GA | X64REG_32BIT,
	X64REG_ECX = X64REG_GC | X64REG_32BIT,
	X64REG_EDX = X64REG_GD | X64REG_32BIT,
	X64REG_EBX = X64REG_GB | X64REG_32BIT,
	X64REG_ESP = X64REG_GSP | X64REG_32BIT,
	X64REG_EBP = X64REG_GBP | X64REG_32BIT,
	X64REG_ESI = X64REG_GSI | X64REG_32BIT,
	X64REG_EDI = X64REG_GDI | X64REG_32BIT,

	X64REG_RAX = X64REG_GA | X64REG_64BIT,
	X64REG_RCX = X64REG_GC | X64REG_64BIT,
	X64REG_RDX = X64REG_GD | X64REG_64BIT,
	X64REG_RBX = X64REG_GB | X64REG_64BIT,
	X64REG_RSP = X64REG_GSP | X64REG_64BIT,
	X64REG_RBP = X64REG_GBP | X64REG_64BIT,
	X64REG_RSI = X64REG_GSI | X64REG_64BIT,
	X64REG_RDI = X64REG_GDI | X64REG_64BIT,
};

int
reg_size(enum x64_reg reg) 
{
	switch (reg & X64REG_SIZE) {
	case X64REG_8BIT:
		return 1;
	case X64REG_16BIT:
		return 2;
	case X64REG_32BIT:
		return 4;
	case X64REG_64BIT:
		return 8;
	default:
		assert(false);
	}
}

enum x64_reg
reg_with_size(enum x64_reg base, int size) 
{
	if (size == 1)
		return base | X64REG_8BIT;
	if (size == 2)
		return base | X64REG_16BIT;
	if (size == 4)
		return base | X64REG_32BIT;
	if (size == 8)
		return base | X64REG_64BIT;
	assert(false);
}

struct x64_operand {
	char type;
	union {
		enum x64_reg reg;
		unsigned long long imm;
	};
	int off, size;
};

enum {
	X64_RET,

	X64_MOV,
	X64_MOVSX,
	X64_MOVZX,

	X64_NOT,
	X64_NEG,

	X64_CDQ,
	X64_CQO,

	X64_ADD,
	X64_SUB,
	X64_IMUL,
	X64_DIV,
	X64_IDIV,
	X64_AND,
	X64_OR,
	X64_XOR,

	X64_CMP,
	X64_SETE,
};

enum {
	X64P_RM,
	X64P_REG,
};

struct x64_opform {
	char type;
	char place;
	bool add_to_opcode;
};

struct x64_instrform {
	unsigned short opcode;
	char opcode_ext;
	struct x64_opform op1, op2, op3;
} instr_forms[][20] = {
	[X64_RET] = {
		{.opcode = 0xC3},
	},
	[X64_MOV] = {
		{.opcode = 0xB7, .op1 = {.type = OP_REG8, .add_to_opcode = true}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0xB8, .op1 = {.type = OP_REG16, .add_to_opcode = true}, .op2 = {.type = OP_IMM16}},
		{.opcode = 0xB8, .op1 = {.type = OP_REG32, .add_to_opcode = true}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0xB8, .op1 = {.type = OP_REG64, .add_to_opcode = true}, .op2 = {.type = OP_IMM64}},
		{.opcode = 0xC6, .op1 = {.type = OP_RM8, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0xC7, .op1 = {.type = OP_RM16, .place = X64P_RM}, .op2 = {.type = OP_IMM16}},
		{.opcode = 0xC7, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0xC7, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0x88, .op1 = {.type = OP_RM8, .place = X64P_RM}, .op2 = {.type = OP_REG8, .place = X64P_REG}},
		{.opcode = 0x89, .op1 = {.type = OP_RM16, .place = X64P_RM}, .op2 = {.type = OP_REG16, .place = X64P_REG}},
		{.opcode = 0x89, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_REG32, .place = X64P_REG}},
		{.opcode = 0x89, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_REG64, .place = X64P_REG}},
		{.opcode = 0x8A, .op1 = {.type = OP_REG8, .place = X64P_REG}, .op2 = {.type = OP_RM8, .place = X64P_RM}},
		{.opcode = 0x8B, .op1 = {.type = OP_REG16, .place = X64P_REG}, .op2 = {.type = OP_RM16, .place = X64P_RM}},
		{.opcode = 0x8B, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0x8B, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}},
	},
	[X64_MOVSX] = {
		{.opcode = 0x0FBE, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM8, .place = X64P_RM}},
		{.opcode = 0x0FBE, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM8, .place = X64P_RM}},
		{.opcode = 0x0FBF, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM16, .place = X64P_RM}},
		{.opcode = 0x0FBF, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM16, .place = X64P_RM}},
		{.opcode = 0x63, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}},
	},
	[X64_MOVZX] = {
		{.opcode = 0x0FB6, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM8, .place = X64P_RM}},
		{.opcode = 0x0FB6, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM8, .place = X64P_RM}},
		{.opcode = 0x0FB7, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM16, .place = X64P_RM}},
		{.opcode = 0x0FB7, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM16, .place = X64P_RM}},
	},
	[X64_NOT] = {
		{.opcode = 0xF7, .opcode_ext = 2, .op1 = {.type = OP_RM32}},
		{.opcode = 0xF7, .opcode_ext = 2, .op1 = {.type = OP_RM64}},
	},
	[X64_NEG] = {
		{.opcode = 0xF7, .opcode_ext = 3, .op1 = {.type = OP_RM32}},
		{.opcode = 0xF7, .opcode_ext = 3, .op1 = {.type = OP_RM64}},
	},
	[X64_CDQ] = {
		{.opcode = 0x99},
	},
	[X64_CQO] = {
		{.opcode = 0x4899},
	},
	[X64_ADD] = {
		{.opcode = 0x01, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_REG32, .place = X64P_REG}},
		{.opcode = 0x01, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_REG64, .place = X64P_REG}},
		{.opcode = 0x02, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0x02, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}},
		{.opcode = 0x83, .opcode_ext = 0, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0x83, .opcode_ext = 0, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0x81, .opcode_ext = 0, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0x81, .opcode_ext = 0, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
	},
	[X64_SUB] = {
		{.opcode = 0x2B, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0x2B, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}},
		{.opcode = 0x83, .opcode_ext = 5, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0x83, .opcode_ext = 5, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0x81, .opcode_ext = 5, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0x81, .opcode_ext = 5, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
	},
	[X64_IMUL] = {
		{.opcode = 0x6B, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}, .op3 = {.type = OP_IMM8}},
		{.opcode = 0x6B, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}, .op3 = {.type = OP_IMM8}},
		{.opcode = 0x69, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}, .op3 = {.type = OP_IMM32}},
		{.opcode = 0x69, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}, .op3 = {.type = OP_IMM32}},
		{.opcode = 0x0FAF, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0x0FAF, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}},
	},
	[X64_DIV] = {
		{.opcode = 0xF6, .opcode_ext = 6, .op1 = {.type = OP_RM8, .place = X64P_RM}},
		{.opcode = 0xF7, .opcode_ext = 6, .op1 = {.type = OP_RM16, .place = X64P_RM}},
		{.opcode = 0xF7, .opcode_ext = 6, .op1 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0xF7, .opcode_ext = 6, .op1 = {.type = OP_RM64, .place = X64P_RM}},
	},
	[X64_IDIV] = {
		{.opcode = 0xF6, .opcode_ext = 7, .op1 = {.type = OP_RM8, .place = X64P_RM}},
		{.opcode = 0xF7, .opcode_ext = 7, .op1 = {.type = OP_RM16, .place = X64P_RM}},
		{.opcode = 0xF7, .opcode_ext = 7, .op1 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0xF7, .opcode_ext = 7, .op1 = {.type = OP_RM64, .place = X64P_RM}},
	},
	[X64_AND] = {
		{.opcode = 0x21, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_REG32, .place = X64P_REG}},
		{.opcode = 0x21, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_REG64, .place = X64P_REG}},
		{.opcode = 0x22, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0x22, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}},
		{.opcode = 0x83, .opcode_ext = 4, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0x83, .opcode_ext = 4, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0x81, .opcode_ext = 4, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0x81, .opcode_ext = 4, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
	},
	[X64_OR] = {
		{.opcode = 0x09, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_REG32, .place = X64P_REG}},
		{.opcode = 0x09, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_REG64, .place = X64P_REG}},
		{.opcode = 0x0A, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0x0A, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}},
		{.opcode = 0x83, .opcode_ext = 1, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0x83, .opcode_ext = 1, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0x81, .opcode_ext = 1, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0x81, .opcode_ext = 1, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
	},
	[X64_XOR] = {
		{.opcode = 0x31, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_REG32, .place = X64P_REG}},
		{.opcode = 0x31, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_REG64, .place = X64P_REG}},
		{.opcode = 0x32, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0x32, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}},
		{.opcode = 0x83, .opcode_ext = 6, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0x83, .opcode_ext = 6, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0x81, .opcode_ext = 6, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0x81, .opcode_ext = 6, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
	},
	[X64_CMP] = {
		{.opcode = 0x83, .opcode_ext = 7, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0x83, .opcode_ext = 7, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0x81, .opcode_ext = 7, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0x81, .opcode_ext = 7, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
	},
	[X64_SETE] = {
		{.opcode = 0x0F94, .op1 = {.type = OP_RM8, .place = X64P_RM}},
	},
};

struct x64_instr {
	unsigned short op;
	struct x64_operand op1, op2, op3;
};

struct code_buf {
	unsigned char *data;
	size_t len, cap;
};

void
codebuf_add(struct code_buf *buf, unsigned char byte)
{
	if (buf->len == buf->cap) {
		buf->cap = MAX(buf->cap * 2, 4096);
		buf->data = erealloc(buf->data, buf->cap);
	}

	buf->data[buf->len++] = byte;
}

bool
op_compatible(struct x64_opform *form, struct x64_operand *op)
{
	if (!form->type && !op->type)
		return true;
	if (form->type == OP_REG8 && op->type == OP_REG && (op->reg & X64REG_SIZE) == X64REG_8BIT)
		return true;
	if (form->type == OP_REG16 && op->type == OP_REG && (op->reg & X64REG_SIZE) == X64REG_16BIT)
		return true;
	if (form->type == OP_REG32 && op->type == OP_REG && (op->reg & X64REG_SIZE) == X64REG_32BIT)
		return true;
	if (form->type == OP_REG64 && op->type == OP_REG && (op->reg & X64REG_SIZE) == X64REG_64BIT)
		return true;
	if (form->type == OP_RM8 && op->type == OP_REG && (op->reg & X64REG_SIZE) == X64REG_8BIT)
		return true;
	if (form->type == OP_RM16 && op->type == OP_REG && (op->reg & X64REG_SIZE) == X64REG_16BIT)
		return true;
	if (form->type == OP_RM32 && op->type == OP_REG && (op->reg & X64REG_SIZE) == X64REG_32BIT)
		return true;
	if (form->type == OP_RM64 && op->type == OP_REG && (op->reg & X64REG_SIZE) == X64REG_64BIT)
		return true;
	if (form->type == OP_RM8 && op->type == OP_MEM && op->size == 1)
		return true;
	if (form->type == OP_RM16 && op->type == OP_MEM && op->size == 2)
		return true;
	if (form->type == OP_RM32 && op->type == OP_MEM && op->size == 4)
		return true;
	if (form->type == OP_RM64 && op->type == OP_MEM && op->size == 8)
		return true;
	if (form->type == OP_IMM8 && op->type == OP_IMM && (op->imm <= UINT8_MAX || (long long)op->imm >= INT8_MIN))
		return true;
	if (form->type == OP_IMM16 && op->type == OP_IMM && (op->imm <= UINT16_MAX || (long long)op->imm >= INT16_MIN))
		return true;
	if (form->type == OP_IMM32 && op->type == OP_IMM && (op->imm <= UINT32_MAX || (long long)op->imm >= INT32_MIN))
		return true;
	if (form->type == OP_IMM64 && op->type == OP_IMM)
		return true;
	return false;
}

struct x64instr_data {
	unsigned short op;

	bool op_size_override;

	bool has_rex;
	bool rex_w, rex_r, rex_x, rex_b;

	bool has_modrm;
	unsigned char modrm_mod, modrm_rm, modrm_reg;

	bool has_sib;
	unsigned char sib_scale, sib_index, sib_base;

	char imm_size;
	unsigned long long imm;
	char disp_size;
	unsigned long long disp;
};

void
handle_op(struct x64instr_data *data, struct x64_opform form_op, struct x64_operand instr_op)
{
	if (form_op.type == OP_REG16 || form_op.type == OP_RM16)
		data->op_size_override = true;
	if (form_op.type == OP_REG64 || form_op.type == OP_RM64) {
		data->has_rex = true;
		data->rex_w = true;
	}
	if (form_op.type >= OP_REG8 && form_op.type <= OP_REG64) {
		if (form_op.add_to_opcode) {
			data->op += instr_op.reg & X64REG_REG;
		} else {
			data->has_modrm = true;
			if (form_op.place == X64P_RM)
				data->modrm_rm = instr_op.reg & X64REG_REG;
			else if (form_op.place == X64P_REG)
				data->modrm_reg = instr_op.reg & X64REG_REG;
			else
				assert(false);
		}
	} else if (form_op.type >= OP_RM8 && form_op.type <= OP_RM64) {
		data->has_modrm = true;
		if (instr_op.type == OP_MEM) {
			data->modrm_mod = 0;
			if ((instr_op.reg & X64REG_REG) == X64REG_GSP) {
				data->has_sib = true;
				data->sib_index = X64REG_GSP;
				data->sib_base = X64REG_GSP;
				if (instr_op.off > 0xFF) {
					data->modrm_mod = 2;
					data->disp_size = 4;
					data->disp = instr_op.off;
				} else if (instr_op.off) {
					data->modrm_mod = 1;
					data->disp_size = 1;
					data->disp = instr_op.off;
				}
			}
		}
		if (form_op.place == X64P_RM)
			data->modrm_rm = instr_op.reg & X64REG_REG;
		else if (form_op.place == X64P_REG)
			data->modrm_reg = instr_op.reg & X64REG_REG;
		else
			assert(false);
	} else if (form_op.type == OP_IMM8) {
		data->imm_size = 1;
		data->imm = instr_op.imm;
	} else if (form_op.type == OP_IMM16) {
		data->imm_size = 2;
		data->imm = instr_op.imm;
	} else if (form_op.type == OP_IMM32) {
		data->imm_size = 4;
		data->imm = instr_op.imm;
	} else if (form_op.type == OP_IMM64) {
		data->imm_size = 8;
		data->imm = instr_op.imm;
	} else if (form_op.type) {
		assert(false);
	}
}

void
emit_x64instr(struct code_buf *buf, struct x64_instr instr)
{
	for (size_t i = 0; i < LEN(instr_forms[instr.op]); i++) {
		struct x64_instrform *form = &instr_forms[instr.op][i];
		if (!op_compatible(&form->op1, &instr.op1) || !op_compatible(&form->op2, &instr.op2) ||
		    !op_compatible(&form->op3, &instr.op3))
			continue;

		struct x64instr_data data = {0};
		data.op = form->opcode;
		data.modrm_mod = 3;
		if (form->opcode_ext) {
			data.has_modrm = true;
			data.modrm_reg = form->opcode_ext;
		}

		handle_op(&data, form->op1, instr.op1);
		handle_op(&data, form->op2, instr.op2);
		handle_op(&data, form->op3, instr.op3);

		if (instr.op != X64_MOVSX && instr.op != X64_MOVZX && data.op_size_override)
			codebuf_add(buf, 0x66);
		if (data.has_rex)
			codebuf_add(buf, (4 << 4) | (data.rex_w << 3) | (data.rex_r << 2) | (data.rex_x << 1) | data.rex_b);
		if (data.op > 0xFF) {
			codebuf_add(buf, (data.op >> 8) & 0xFF);
			codebuf_add(buf, data.op & 0xFF);
		} else {
			codebuf_add(buf, data.op);
		}
		if (data.has_modrm)
			codebuf_add(buf, (data.modrm_mod << 6) | (data.modrm_reg << 3) | data.modrm_rm);
		if (data.has_sib)
			codebuf_add(buf, (data.sib_scale << 6) | (data.sib_index << 3) | data.sib_base);
		if (data.disp_size == 4) {
			codebuf_add(buf, data.disp & 0xFF);
			codebuf_add(buf, (data.disp >> 8) & 0xFF);
			codebuf_add(buf, (data.disp >> 16) & 0xFF);
			codebuf_add(buf, (data.disp >> 24) & 0xFF);
		} else if (data.disp_size == 1) {
			codebuf_add(buf, data.disp);
		} else if (data.disp_size) {
			assert(false);
		}
		if (data.imm_size == 8) {
			codebuf_add(buf, data.imm & 0xFF);
			codebuf_add(buf, (data.imm >> 8) & 0xFF);
			codebuf_add(buf, (data.imm >> 16) & 0xFF);
			codebuf_add(buf, (data.imm >> 24) & 0xFF);
			codebuf_add(buf, (data.imm >> 32) & 0xFF);
			codebuf_add(buf, (data.imm >> 40) & 0xFF);
			codebuf_add(buf, (data.imm >> 48) & 0xFF);
			codebuf_add(buf, (data.imm >> 56) & 0xFF);
		} else if (data.imm_size == 4) {
			codebuf_add(buf, data.imm & 0xFF);
			codebuf_add(buf, (data.imm >> 8) & 0xFF);
			codebuf_add(buf, (data.imm >> 16) & 0xFF);
			codebuf_add(buf, (data.imm >> 24) & 0xFF);
		} else if (data.imm_size == 2) {
			codebuf_add(buf, data.imm & 0xFF);
			codebuf_add(buf, (data.imm >> 8) & 0xFF);
		} else if (data.imm_size == 1) {
			codebuf_add(buf, data.imm & 0xFF);
		} else if (data.imm_size) {
			assert(false);
		}

		return;
	}
	fprintf(stderr, "operation: %d\n", instr.op);
	assert(false);
}

struct generator {
	struct code_buf *buf;
	struct decl *func;
	struct type return_type;
	size_t frame_size;
	bool registers[16];
};

enum x64_reg
alloc_reg(struct generator *gen)
{
	for (size_t i = 0; i < LEN(gen->registers); i++) {
		if (i == X64REG_GA || i == X64REG_GD || i == X64REG_GSP)
			continue;
		if (!gen->registers[i]) {
			gen->registers[i] = true;
			return i;
		}
	}
	assert(false);
	return 0;
}

void
dealloc_reg(struct generator *gen, enum x64_reg reg)
{
	gen->registers[reg & X64REG_BASE] = false;
}

void
dealloc_if_reg(struct generator *gen, struct x64_operand op)
{
	if (op.type == OP_REG)
		dealloc_reg(gen, op.reg);
}

// Recursively compute the Sethi-Ullman number for every node.
unsigned int
number_ast(struct ast *ast, bool rhs)
{
	if (ast->kind == AST_RETURN) {
		struct return_stmt *ret = (struct return_stmt *)ast;
		return ret->ast.sethi_ullman = number_ast(&ret->value->ast, false);
	} else if (ast->kind == AST_IF) {
		struct if_stmt *stmt = (struct if_stmt *)ast;
		unsigned int cond = number_ast(&stmt->cond->ast, false);
		unsigned int if_branch = number_ast(stmt->if_branch, false);
		unsigned int else_branch = stmt->else_branch ? number_ast(stmt->else_branch, false) : 0;
		return stmt->ast.sethi_ullman = MAX(MAX(cond, if_branch), else_branch);
	} else if (ast->kind == AST_INT) {
		struct int_expr *expr = (struct int_expr *)ast;
		return expr->header.ast.sethi_ullman = 0;
	} else if (ast->kind == AST_IDENT) {
		struct ident *ident = (struct ident *)ast;
		return ident->header.ast.sethi_ullman = !rhs;
	} else if (ast->kind == AST_UNOP) {
		struct unop *unop = (struct unop *)ast;
		return unop->header.ast.sethi_ullman = MAX(number_ast(&unop->child->ast, false), 1);
	} else if (ast->kind == AST_BINOP) {
		struct binop *binop = (struct binop *)ast;
		unsigned int left = number_ast(&binop->left->ast, false);
		unsigned int right = number_ast(&binop->right->ast, true);
		return binop->header.ast.sethi_ullman = left == right ? left + 1 : MAX(left, right);
	} else if (ast->kind == AST_CAST) {
		struct cast *cast = (struct cast *)ast;
		unsigned int child_val = number_ast(&cast->child->ast, false);
		return cast->header.ast.sethi_ullman = MAX(child_val, 1);
	} else if (ast->kind == AST_DECL) {
		return 0;
	} else {
		assert(!"unhandled ast type in number_ast");
		return 0;
	}
}

struct x64_operand gen_ast(struct generator *, struct ast *);

struct x64_operand
gen_to_reg_(struct generator *gen, struct expr *expr, enum x64_reg *base, int size, bool all)
{
	struct x64_operand op = gen_ast(gen, &expr->ast);
	if (op.type == OP_MEM) {
		enum x64_reg reg = reg_with_size(base ? *base : alloc_reg(gen), size);
		struct x64_operand new_op = {.type = OP_REG, .reg = reg};
		if (op.size < size && !(expr->type.flags & TF_UNSIGNED)) {
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = X64_MOVSX,
				.op1 = new_op,
				.op2 = op,
			});
		} else if (op.size < size && size < 8) {
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = X64_MOVZX,
				.op1 = new_op,
				.op2 = op,
			});
		} else {
			if (op.size > size)
				op.size = size;
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = X64_MOV,
				.op1 = new_op,
				.op2 = op,
			});
		}
		dealloc_if_reg(gen, op);
		return new_op;
	} else if (op.type == OP_REG) {
		if (reg_size(op.reg) < size) {
			if (!(expr->type.flags & TF_UNSIGNED)) {
				enum x64_reg reg = reg_with_size(op.reg & X64REG_BASE, size);
				struct x64_operand new_op = {.type = OP_REG, .reg = reg};
				emit_x64instr(gen->buf, (struct x64_instr) {
					.op = X64_MOVSX,
					.op1 = new_op,
					.op2 = op,
				});
				return new_op;
			} else if (size < 8) {
				enum x64_reg reg = reg_with_size(op.reg & X64REG_BASE, size);
				struct x64_operand new_op = {.type = OP_REG, .reg = reg};
				emit_x64instr(gen->buf, (struct x64_instr) {
					.op = X64_MOVZX,
					.op1 = new_op,
					.op2 = op,
				});
				return new_op;
			} else if (base && op.reg != *base) {
				struct x64_operand new_op = {.type = OP_REG, .reg = reg_with_size(*base, size)};
				emit_x64instr(gen->buf, (struct x64_instr) {
					.op = X64_MOV,
					.op1 = new_op,
					.op2 = op,
				});
				dealloc_if_reg(gen, op);
				return new_op;
			} 
		} else if (base && op.reg != *base) {
			struct x64_operand new_op = {.type = OP_REG, .reg = reg_with_size(*base, size)};
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = X64_MOV,
				.op1 = new_op,
				.op2 = op,
			});
			dealloc_if_reg(gen, op);
			return new_op;
		}
		op.reg = reg_with_size(op.reg & X64REG_BASE, size);
	} else if (all && op.type == OP_IMM) {
		enum x64_reg reg = reg_with_size(base ? *base : alloc_reg(gen), size);
		struct x64_operand new_op = {.type = OP_REG, .reg = reg};
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOV,
			.op1 = new_op,
			.op2 = op,
		});
		return new_op;
	}
	return op;
}

struct x64_operand
gen_to_reg(struct generator *gen, struct expr *expr, int size, bool all)
{
	return gen_to_reg_(gen, expr, NULL, size, all);
}

struct x64_operand
gen_to_a(struct generator *gen, struct expr *expr, int size)
{
	enum x64_reg base = X64REG_GA;
	return gen_to_reg_(gen, expr, &base, size, true);
}

struct x64_operand
gen_comm_binop(struct generator *gen, struct binop *binop, unsigned short op)
{
	struct expr *left = binop->left;
	struct expr *right = binop->right;
	if (right->ast.sethi_ullman > left->ast.sethi_ullman) {
		struct expr *tmp = left;
		right = left;
		left = tmp;
	}
	struct x64_operand left_op, right_op;
	left_op = gen_to_reg(gen, left, MAX(type_size(&binop->header.type), 4), false);
	right_op = gen_to_reg(gen, right, MAX(type_size(&binop->header.type), 4), false);
	emit_x64instr(gen->buf, (struct x64_instr) {
		.op = op, .op1 = left_op, .op2 = right_op,
	});
	dealloc_if_reg(gen, right_op);
	return left_op;
}

void
gen_cond(struct generator *gen, struct expr *cond)
{
}

struct x64_operand
gen_ast(struct generator *gen, struct ast *ast)
{
	if (ast->kind == AST_RETURN) {
		struct return_stmt *stmt = (struct return_stmt *)ast;
		int size = type_size(gen->func->type.child);
		gen_to_a(gen, stmt->value, MAX(size, 4));
		if (gen->frame_size) {
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = X64_ADD,
				.op1 = {.type = OP_REG, .reg = X64REG_RSP},
				.op2 = {.type = OP_IMM, .imm = gen->frame_size},
			});
		}
		emit_x64instr(gen->buf, (struct x64_instr) {.op = X64_RET});
	} else if (ast->kind == AST_IF) {
		// struct if_stmt *stmt = (struct if_stmt *)ast;
		// int if_label = create_label(gen);
		// int else_label = create_label(gen);
		// gen_cond(gen, stmt->cond, if_label, else_label);
		// // a || b
		// // a && b
		// set_label(gen, if_label);
		// gen_ast(gen, stmt->if_branch);
		// set_label(gen, else_label);
		// if (stmt->else_branch) {
		// 	int end_label = create_label(gen);
		// 	emit_jmp(end_label);
		// 	gen_ast(gen, stmt->else_branch);
		// 	set_label(gen, end_label);
		// }
	} else if (ast->kind == AST_INT) {
		struct int_val val = get_int_value((struct int_expr *)ast);
		return (struct x64_operand) {
			.type = OP_IMM,
			.imm = val.is_unsigned ? val.u : (unsigned long long)val.s
		};
	} else if (ast->kind == AST_IDENT) {
		struct ident *ident = (struct ident *)ast;
		struct decl *decl = ident->decl;
		return (struct x64_operand) {
			.type = OP_MEM,
			.reg = X64REG_RSP,
			.off = decl->frame_off,
			.size = type_size(&ident->decl->type),
		};
	} else if (ast->kind == AST_UNOP) {
		struct unop *unop = (struct unop *)ast;
		struct x64_operand result;
		int op_size = MAX(type_size(&unop->header.type), 4);
		if (unop->op == '~') {
			struct x64_operand reg = gen_to_reg(gen, unop->child, op_size, false);
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = X64_NOT,
				.op1 = reg,
			});
			result = reg;
		} else if (unop->op == '-') {
			struct x64_operand reg = gen_to_reg(gen, unop->child, op_size, false);
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = X64_NEG,
				.op1 = reg,
			});
			result = reg;
		} else if (unop->op == '!') {
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = X64_CMP,
				.op1 = gen_ast(gen, &unop->child->ast),
				.op2 = {.type = OP_IMM, .imm = 0},
			});
			struct x64_operand reg = {.type = OP_REG, .reg = alloc_reg(gen) | X64REG_8BIT};
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = X64_SETE,
				.op1 = reg,
			});
			reg.reg = reg_with_size(reg.reg & X64REG_BASE, op_size);
			result = reg;
		} else {
			assert(false);
		}
		return result;
	} else if (ast->kind == AST_CAST) {
		struct cast *cast = (struct cast *)ast;
		return gen_to_reg(gen, cast->child, type_size(&cast->header.type), false);
	} else if (ast->kind == AST_BINOP) {
		struct binop *binop = (struct binop *)ast;
		struct expr *left = binop->left;
		struct expr *right = binop->right;
		int op_size = MAX(type_size(&binop->header.type), 4);
		if (binop->op == '=') {
			struct x64_operand right_op = gen_to_reg(gen, right, type_size(&left->type), false);
			struct x64_operand left_op = gen_ast(gen, &left->ast);
			printf("size: %d <- %d\n", type_size(&left->type), right_op.reg);
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = X64_MOV, .op1 = left_op, .op2 = right_op,
			});
			dealloc_if_reg(gen, right_op);
			return left_op;
		} else if (binop->op == '-') {
			struct x64_operand left_op = gen_to_reg(gen, left, op_size, false);
			struct x64_operand right_op = gen_ast(gen, &right->ast);
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = X64_SUB, .op1 = left_op, .op2 = right_op,
			});
			dealloc_if_reg(gen, right_op);
			return left_op;
		} else if (binop->op == '*') {
			if (right->ast.sethi_ullman > left->ast.sethi_ullman) {
				struct expr *tmp = left;
				right = left;
				left = tmp;
			}
			struct x64_operand left_op, right_op;
			left_op = gen_to_reg(gen, left, op_size, false);
			right_op = gen_ast(gen, &right->ast);
			if (right_op.type == OP_IMM) {
				emit_x64instr(gen->buf, (struct x64_instr) {
					.op = X64_IMUL, .op1 = left_op, .op2 = left_op, .op3 = right_op,
				});
			} else {
				emit_x64instr(gen->buf, (struct x64_instr) {
					.op = X64_IMUL, .op1 = left_op, .op2 = right_op,
				});
				dealloc_if_reg(gen, right_op);
			}
			return left_op;
		} else if (binop->op == '/' || binop->op == '%') {
			struct x64_operand right_op = gen_to_reg(gen, right, op_size, true);
			gen_to_a(gen, left, op_size);
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = op_size == 4 ? X64_CDQ : X64_CQO,
			});
			bool is_unsigned = binop->header.type.flags & TF_UNSIGNED;
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = is_unsigned ? X64_DIV : X64_IDIV, .op1 = right_op,
			});
			dealloc_if_reg(gen, right_op);
			struct x64_operand result = {.type = OP_REG, .reg = reg_with_size(alloc_reg(gen), op_size)};
			int reg = binop->op == '/' ? X64REG_GA : X64REG_GD;
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = X64_MOV, .op1 = result, .op2 = {.type = OP_REG, .reg = reg_with_size(reg, op_size)},
			});
			return result;
		} else if (binop->op == '+') {
			return gen_comm_binop(gen, binop, X64_ADD);
		} else if (binop->op == '&') {
			return gen_comm_binop(gen, binop, X64_AND);
		} else if (binop->op == '|') {
			return gen_comm_binop(gen, binop, X64_OR);
		} else if (binop->op == '^') {
			return gen_comm_binop(gen, binop, X64_XOR);
		} else if (binop->op == TOK_EQOP('=')) {
			return gen_comm_binop(gen, binop, X64_ADD);
		} else {
			assert(false);
		}
	} else if (ast->kind != AST_DECL) {
		assert(!"unhandled ast type in gen_ast");
	}
	return (struct x64_operand) {0};
}

void
gen_func(struct code_buf *buf, struct decl *func)
{
	func->body->code_off = buf->len;

	for (size_t i = 0; i < func->body->asts.nasts; i++)
		printf("sethi-ullman: %u\n", number_ast(func->body->asts.asts[i], false));

	size_t frame_size = 0;
	for (size_t i = 0; i < func->body->vars.nasts; i++) {
		struct decl *decl = (struct decl *)func->body->vars.asts[i];
		size_t align = decl_align(decl);
		frame_size = (frame_size + align - 1) / align * align;
		decl->frame_off = frame_size;
		frame_size += type_size(&decl->type);
	}
	frame_size = (frame_size + 15) / 16 * 16;
	printf("stack frame size: %zu\n", frame_size);

	if (frame_size) {
		struct x64_instr instr = {
			.op = X64_SUB,
			.op1 = {.type = OP_REG, .reg = X64REG_RSP},
			.op2 = {.type = OP_IMM, .imm = frame_size},
		};
		emit_x64instr(buf, instr);
	}

	struct generator gen = {
		.buf = buf,
		.func = func,
		.frame_size = frame_size,
	};
	for (size_t i = 0; i < func->body->asts.nasts; i++)
		gen_ast(&gen, func->body->asts.asts[i]);
	for (size_t i = 0; i < LEN(gen.registers); i++)
		if (gen.registers[i])
			assert(!"register leak");
}

/////////////////////////
// ELF binary generation
/////////////////////////

enum {
	ET_NONE,
	ET_REL,
};

struct elfheader {
	unsigned char magic[4];
	unsigned char class;
	unsigned char endian;
	unsigned char version1;
	unsigned char abi;
	unsigned char abiver;
	unsigned char pad[7];
	unsigned short type;
	unsigned short machine;
	unsigned int version2;
	size_t entry;
	size_t phoff;
	size_t shoff;
	unsigned int flags;
	unsigned short ehsize;
	unsigned short phentsize;
	unsigned short phnum;
	unsigned short shentsize;
	unsigned short shnum;
	unsigned short sh_symbolindex;
};

enum {
	SHT_NULL,
	SHT_PROGBITS,
	SHT_SYMTAB,
	SHT_STRTAB,
	SHT_RELA,
};
#define SHN_ABS	0xfff1

struct sectheader {
	unsigned int name;
	unsigned int type;
	size_t flags;
	size_t addr;
	size_t offset;
	size_t size;
	unsigned int link;
	unsigned int info;
	size_t addralign;
	size_t entsize;
};

struct elfsym {
	unsigned int name;
	unsigned char info;
	unsigned char other;
	unsigned short shndx;
	size_t value;
	size_t size;
};

int
main(int argc, char **argv)
{
	argv0 = argv[0];
	if (argc != 2)
		eprintf("expected source file argument");

	char *filepath = argv[1];
	init_keywords();
	init_lexer(filepath);

	struct scope top_scope = {0};

#if 0
	struct token token;
	while ((token = next_token(&top_scope)).type != TOK_EOF) {
		for (int i = 0; i < token.newlines; i++)
			putchar('\n');
		printf("%s%.*s", token.space ? " " : "", (int)token.len, token.src);
        }
	putchar('\n');
#endif

	for (;;) {
		struct token token = peek(&top_scope, 1);
		if (token.type == TOK_EOF)
			break;
		parse_decl(&top_scope, NULL, NULL);
	}

	struct ast_array funcs = {0};
	struct code_buf code_buf = {0};
	for (size_t i = 0; i < top_scope.idents.cap; i++) {
		if (!top_scope.idents.entries[i].key)
			continue;
		struct decl *decl = top_scope.idents.entries[i].val;
		if (decl->type.kind != T_FUNC)
			continue;
		printf("found function %s with %zu local variables\n", decl->ident, decl->body->vars.nasts);
		add_ast(&funcs, &decl->header);
		gen_func(&code_buf, decl);
	}

	// TODO: error handling.
	int out_file = open("test.o", O_WRONLY | O_CREAT | O_TRUNC, 0666);

	struct elfheader header = {0};
	memcpy(&header.magic, "\x7f""ELF", 4);
	header.class = 2; // 64-bit
	header.endian = 1; // little-endian
	header.version1 = 1; // the one and only version of ELF
	header.abi = 0; // the System V ABI
	header.abiver = 0; // no meaning
	header.type = ET_REL; // object file
	header.machine = 0x3E; // X64
	header.version2 = 1; // the one and only version of ELF
	header.shoff = sizeof(header); // the section headers come right after the file header
	header.ehsize = sizeof(header); // the section headers come right after the file header
	header.shentsize = sizeof(struct sectheader);
	header.shnum = 4;
	header.sh_symbolindex = 1;
	write(out_file, &header, sizeof(header));

	struct sectheader nullsect = {0};
	write(out_file, &nullsect, sizeof(nullsect));

	char strtab[] = "\0.strtab\0.symtab\0.rela\0.text";
	struct sectheader sh_symboltab = {0};
	sh_symboltab.name = 1;
	sh_symboltab.type = SHT_STRTAB;
	sh_symboltab.offset = header.shoff + header.shnum * header.shentsize;
	sh_symboltab.size = sizeof(strtab) + strlen(filepath) + 1;
	for (size_t i = 0; i < funcs.nasts; i++) {
		struct decl *decl = (struct decl *)funcs.asts[i];
		sh_symboltab.size += strlen(decl->ident) + 1;
	}
	sh_symboltab.addralign = 1;
	write(out_file, &sh_symboltab, sizeof(sh_symboltab));

	struct sectheader symtab = {0};
	symtab.name = 9;
	symtab.type = SHT_SYMTAB;
	symtab.offset = (sh_symboltab.offset + sh_symboltab.size + 7) / 8 * 8;
	symtab.size = (funcs.nasts + 3) * sizeof(struct elfsym);
	symtab.link = 1;
	symtab.info = 3;
	symtab.addralign = 8;
	symtab.entsize = sizeof(struct elfsym);
	write(out_file, &symtab, sizeof(symtab));

	//unsigned char code[] = {0xB8, 0x45, 0x00, 0x00, 0x00, 0xC3};
	struct sectheader text = {0};
	text.name = 23;
	text.type = SHT_PROGBITS;
	text.offset = symtab.offset + symtab.size;
	text.size = code_buf.len;
	text.addralign = 1;
	write(out_file, &text, sizeof(text));

	write(out_file, strtab, sizeof(strtab));
	write(out_file, filepath, strlen(filepath) + 1);
	for (size_t i = 0; i < funcs.nasts; i++) {
		struct decl *decl = (struct decl *)funcs.asts[i];
		write(out_file, decl->ident, strlen(decl->ident) + 1);
	}

	unsigned char pad[8] = {0};
	int npad = ((sh_symboltab.size + 7) / 8 * 8) - sh_symboltab.size;
	write(out_file, pad, npad);

	struct elfsym nullsym = {0};
	write(out_file, &nullsym, sizeof(nullsym));

	// For some reason, ld won't work if the object file does not have a file and segment symbol defined.
	struct elfsym filesym = {0};
	filesym.name = 34;
	filesym.info = (0 << 4) + 4; // local symbol, file
	filesym.shndx = SHN_ABS;
	filesym.size = 0;
	write(out_file, &filesym, sizeof(filesym));

	struct elfsym textsym = {0};
	textsym.name = 23;
	textsym.info = (0 << 4) + 3; // local symbol, section
	textsym.shndx = 3;
	textsym.size = 0;
	write(out_file, &textsym, sizeof(textsym));

	size_t name_index = sizeof(strtab) + strlen(filepath) + 1;
	for (size_t i = 0; i < funcs.nasts; i++) {
		struct decl *decl = (struct decl *)funcs.asts[i];
		struct elfsym funcsym = {0};
		funcsym.name = name_index;
		funcsym.info = (1 << 4) + 2; // global symbol, func
		funcsym.shndx = 3;
		funcsym.value = decl->body->code_off;
		funcsym.size = 1;
		write(out_file, &funcsym, sizeof(funcsym));
		name_index += strlen(decl->ident) + 1;
	}

	write(out_file, code_buf.data, code_buf.len);
	close(out_file);

	return 0;
}
#endif
