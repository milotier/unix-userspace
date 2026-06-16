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

	// These flags are not useful after having parsed the type.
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

	T_BITINT,
};

struct type {
	union {
		struct type *child; // The child type in the case of a pointer, array or function type.
		struct decl *tdef; // The type that a typedef refers to.
	};

	struct decl *params; // The types of the parameters of a function.
	size_t nparams;

	unsigned char flags;
	unsigned char bits; // The amount of bits for IR integers.
	char kind;
};

struct scope {
	struct scope *parent;
	struct table idents;
	struct table tags;
};

enum {
	OPER_NONE,
	OPER_INT,
	OPER_REG,
};
struct instr_ref {
	int block;
	int instr;
};
struct oper {
	char kind;
	unsigned char bits; // Only used for int values.
	union {
		unsigned long long int_val;
		int block;
		int reg;
	};
};
// Used during parsing/typechecking to keep track of types.
struct typed_oper {
	struct oper value;
	struct type type;
	struct pos pos;
	bool lvalue;
};

enum {
	INSTR_ALLOC,
	INSTR_ADD,
	INSTR_SUB,
	INSTR_MUL,
	INSTR_UDIV,
	INSTR_IDIV,
	INSTR_UMOD,
	INSTR_IMOD,
	INSTR_AND,
	INSTR_OR,
	INSTR_XOR,
	INSTR_SHL,
	INSTR_LSHR,
	INSTR_ASHR,
	INSTR_CMP,
	INSTR_TRUNC,
	INSTR_SEXT,
	INSTR_ZEXT,
	INSTR_LOAD,
	INSTR_STORE,
	INSTR_RET,
	INSTR_JMP,
	INSTR_BR,
};
enum {
	COND_EQ,
	COND_NE,
	COND_SLT,
	COND_SLE,
	COND_SGT,
	COND_SGE,
	COND_ULT,
	COND_ULE,
	COND_UGT,
	COND_UGE,
};
struct instr {
	char kind;
	char cond;
	int reg;
	struct pos pos;
	struct type type;
	union {
		struct oper opers[2];
		struct {
			size_t size, align;
		};
	};
};

struct block {
	int ninstrs;
	struct instr instrs[];
};

struct func {
	struct scope scope;
	struct type ret_type;
	size_t code_off;
	struct block **blocks;
	struct instr_ref *regs;
	int nblocks;
	int nregs;
};

enum {
	STORE_DEFAULT,
	STORE_EXTERN,
	STORE_STATIC,
	STORE_TYPEDEF,
};

struct decl {
	struct pos pos;
	// NOTE: storing this here means that the identifier is stored twice when a decl is in a table.
	const char *ident;
	struct type type;
	union {
		struct oper value;
		struct func *body; // The function body, if this is a function definition.
		int reg;
	};
	char storage;
};

static struct token peeked_tokens[5];
static int n_peeked_tokens;

void
add_block(struct func *func)
{
	func->nblocks++;
	func->blocks = ereallocarray(func->blocks, func->nblocks, sizeof(*func->blocks));
	func->blocks[func->nblocks - 1] = emalloc(sizeof(func->blocks[0]));
	*func->blocks[func->nblocks - 1] = (struct block){0};
}

struct instr_ref
add_instr(struct func *func, struct instr instr)
{
	struct block **block = &func->blocks[func->nblocks - 1];
	*block = erealloc(*block, sizeof(**block) + ((*block)->ninstrs + 1) * sizeof(instr));
	(*block)->instrs[(*block)->ninstrs++] = instr;
	return (struct instr_ref){func->nblocks - 1, (*block)->ninstrs - 1};
}

int
add_reg_instr(struct func *func, struct instr instr)
{
	func->regs = ereallocarray(func->regs, func->nregs + 1, sizeof(*func->regs));
	instr.reg = func->nregs++;
	func->regs[instr.reg] = add_instr(func, instr);
	return instr.reg;
}

struct instr *
get_reg_instr(struct func *func, int reg)
{
	struct instr_ref ref = func->regs[reg];
	return &func->blocks[ref.block]->instrs[ref.instr];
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

// Returns the size of an n-bit integer (may be platform-dependent).
size_t
bits_to_bytes(int bits) {
	if (bits <= 8)
		return 1;
	if (bits <= 16)
		return 2;
	if (bits <= 32)
		return 4;
	return ((bits + 7) / 8 + 7) / 8 * 8;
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
	case T_BITINT: return bits_to_bytes(type->bits);
	default: assert(false);
	}
	return 0;
}

// Returns the type's size, in bits.
size_t
type_size_bits(struct type *type)
{
	if (type->kind == T_BITINT)
		return type->bits;
	return 8 * type_size(type);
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
	case T_BITINT: return type->bits >= 64 ? 8 : bits_to_bytes(type->bits);
	default: assert(false);
	}
	return 0;
}

size_t
oper_size(struct func *func, struct oper oper)
{
	if (oper.kind == OPER_INT)
		return bits_to_bytes(oper.bits);
	return type_size(&get_reg_instr(func, oper.reg)->type);
}

struct type
to_ir_type(struct type type) {
	switch (type.kind) {
	case T_CHAR:
	case T_SHORT:
	case T_INT:
	case T_LONG:
	case T_LLONG:
		type.bits = type_size_bits(&type);
		type.kind = T_BITINT;
	}
	return type;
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
	return (type->kind >= T_CHAR && type->kind <= T_LLONG) || type->kind == T_BITINT;
}

// NOTE: type must be an integer type.
void
promote(struct type *type)
{
	if (type->kind >= T_CHAR && type->kind < T_INT) {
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

// Adds a load if the operand is an lvalue.
struct oper
as_rvalue(struct func *func, struct typed_oper oper)
{
	if (!oper.lvalue)
		return oper.value;
	
	assert(oper.value.kind == OPER_REG);

	struct instr instr;
	instr.pos = oper.pos;
	instr.kind = INSTR_LOAD;
	instr.type = to_ir_type(oper.type);
	instr.opers[0].kind = OPER_REG;
	instr.opers[0].reg = oper.value.reg;

	return (struct oper){.kind = OPER_REG, .reg = add_reg_instr(func, instr)};
}

// Done this way to prevent overflow when shifting left.
#define N_BITS(n) ((1ull << (n - 1)) | ((1ull << (n - 1)) - 1))

// Adds extension or truncation instructions to convert the given operand
// to the given type. Assumes that the types are compatible.
struct typed_oper
do_cast(struct func *func, struct type type, struct typed_oper oper)
{
	if (!is_int_type(&type))
		assert(false);
	size_t out_size = type_size_bits(&type);
	size_t in_size = type_size_bits(&oper.type);
	if (in_size != out_size && oper.value.kind == OPER_INT) {
		if (out_size < in_size)
			oper.value.int_val &= N_BITS(out_size);
		else if (!(oper.type.flags & TF_UNSIGNED) && (oper.value.int_val & (1ull << (in_size - 1))))
			oper.value.int_val |= N_BITS(out_size) - N_BITS(in_size);
		oper.value.bits = type_size_bits(&type);
		oper.type = type;
		return oper;
	}
	if (in_size != out_size) {
		struct instr instr = {0};
		instr.pos = oper.pos;
		instr.type = to_ir_type(type);
		instr.kind = out_size < in_size ? INSTR_TRUNC : 
		             (oper.type.flags & TF_UNSIGNED) ? INSTR_ZEXT : 
			     INSTR_SEXT;
		instr.opers[0] = as_rvalue(func, oper);
		oper.value = (struct oper){.kind = OPER_REG, .reg = add_reg_instr(func, instr)};
		oper.type = type;
		oper.lvalue = false;
		return oper;
	}
	return oper;
}

struct typed_oper parse_expr(struct scope *, struct func *);

struct typed_oper
parse_lit_expr(struct scope *scope, struct func *func)
{
	struct token token = next(scope);
	if (token.type == TOK_NUM) {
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

		struct typed_oper oper = {0};
		oper.pos = token.pos;

		oper.type.kind = MAX(min_kind, value_kind);
		oper.type.flags |= value_unsigned ? TF_UNSIGNED : 0;

		oper.value.kind = OPER_INT;
		oper.value.int_val = value;
		oper.value.bits = type_size(&oper.type) * 8;

		return oper;
	}
	if (token.type == TOK_CHAR) {
		// TODO: handle escape sequences.
		if (token.len > 3)
			error(token.pos, "TODO: multibyte character literals are not yet supported");

		struct typed_oper oper = {0};
		oper.pos = token.pos;
		oper.type.kind = T_INT;
		oper.value.kind = OPER_INT;
		oper.value.int_val = token.src[1];
		oper.value.bits = type_size(&oper.type) * 8;

		return oper;
	}
	if (token.type == TOK_IDENT) {
		struct decl *decl = lookup(scope, token.src);
		if (!decl)
			error(token.pos, "use of undeclared identifier '%.*s'", (int)token.len, token.src);

		assert(func); // TODO: allow identifiers in constant expressions

		struct typed_oper oper = {0};
		oper.lvalue = true;
		oper.pos = token.pos;
		oper.type = decl->type;
		oper.value.kind = OPER_REG;
		oper.value.reg = decl->reg;
		return oper;
	}
	if (token.type == '(') {
		struct typed_oper oper = parse_expr(scope, func);
		token = next(scope);
		if (token.type != ')')
			error(token.pos, "expected a matching ')' to close the expression");
		return oper;
	}
	error(token.pos, "TODO: handle more types of literals");
}

struct typed_oper parse_cast_expr(struct scope *, struct func *);

struct typed_oper
parse_prefix_expr(struct scope *scope, struct func *func)
{
	struct token token = peek(scope, 1);
	if (token.type == '&' || token.type == '*' || token.type == '+' ||
	    token.type == '-' || token.type == '~' || token.type == '!' ||
	    token.type == TOK_TWICE('+') || token.type == TOK_TWICE('-')) {
		next(scope);

		struct typed_oper child = parse_cast_expr(scope, func);

		struct typed_oper result = {0};
		result.pos = token.pos;
		if (token.type == '!') {
			result.type.kind = T_INT;
		} else {
			result.type = child.type;
			if (!is_int_type(&result.type))
				error(result.pos, "only integer operands are supported for unary expressions");
			promote(&result.type);
			child = do_cast(func, result.type, child);
		}

		if (child.value.kind == OPER_INT &&
		    (token.type == '+' || token.type == '-' || token.type == '~' || token.type == '!')) {
			result.value.kind = OPER_INT;
			result.value.bits = type_size_bits(&result.type);
			switch (token.type) {
			case '+':
				result.value.int_val = child.value.int_val;
				break;
			case '-':
				if (!(result.type.flags & TF_UNSIGNED) && child.value.int_val == 1llu << (result.value.bits - 1))
					warning(token.pos, "compile-time operation overflows");
				result.value.int_val = -child.value.int_val;
				break;
			case '~':
				result.value.int_val = ~child.value.int_val;
				break;
			case '!':
				result.value.int_val = !child.value.int_val;
				break;
			default: assert(false); // unreachable
			}
			result.value.int_val &= N_BITS(result.value.bits);
		} else if (token.type == '+') {
			result.value = as_rvalue(func, child);
		} else if (token.type == '-') {
			struct instr instr = {0};
			instr.pos = token.pos;
			instr.type = to_ir_type(result.type);
			instr.kind = INSTR_SUB;
			instr.opers[0] = (struct oper){.kind = OPER_INT, .bits = type_size_bits(&result.type), .int_val = 0};
			instr.opers[1] = as_rvalue(func, child);

			result.value.kind = OPER_REG;
			result.value.reg = add_reg_instr(func, instr);
		} else if (token.type == '~') {
			struct instr instr = {0};
			instr.pos = token.pos;
			instr.type = to_ir_type(result.type);
			instr.kind = INSTR_XOR;
			int bits = type_size_bits(&result.type);
			instr.opers[0] = as_rvalue(func, child);
			instr.opers[1] = (struct oper){.kind = OPER_INT, .bits = bits, .int_val = N_BITS(bits)};

			result.value.kind = OPER_REG;
			result.value.reg = add_reg_instr(func, instr);
		} else if (token.type == '!') {
			struct instr instr = {0};
			instr.pos = token.pos;
			instr.type = (struct type) {.kind = T_BITINT, .bits = 1};
			instr.kind = INSTR_CMP;
			instr.cond = COND_EQ;
			int bits = type_size_bits(&child.type);
			instr.opers[0] = as_rvalue(func, child);
			instr.opers[1] = (struct oper){.kind = OPER_INT, .bits = bits, .int_val = 0};
			result.value.kind = OPER_REG;
			result.value.reg = add_reg_instr(func, instr);

			instr.type = to_ir_type(result.type);
			instr.kind = INSTR_ZEXT;
			instr.opers[0] = result.value;
			result.value.kind = OPER_REG;
			result.value.reg = add_reg_instr(func, instr);
		} else {
			assert(!"TODO");
		}

		return result;
	}

	return parse_lit_expr(scope, func);
}

struct typed_oper
parse_cast_expr(struct scope *scope, struct func *func)
{
	// NOTE: we use starts_decl here even though storage classes are not allowed to be specified,
	//       since we want to report a good error message when that happens.
	if (peek(scope, 1).type == '(' && starts_decl(peek(scope, 2))) {
		struct token token = next(scope);

		struct typed_oper result = {0};
		result.pos = token.pos;
		result.type = parse_typename(scope);
		if (result.type.kind == T_FUNC)
			error(result.pos, "casting to a function type is not allowed");
		if (!is_int_type(&result.type))
			error(result.pos, "TODO: non-integer casts are not supported right now");

		token = next(scope);
		if (token.type != ')')
			error(token.pos, "expected matching ')' in type cast");

		struct typed_oper child = parse_cast_expr(scope, func);
		if (!is_int_type(&child.type))
			error(result.pos, "TODO: non-integer casts are not supported right now");

		result = do_cast(func, result.type, child);
		result.value = as_rvalue(func, result);
		return result;
	}

	return parse_prefix_expr(scope, func);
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

int
binop_instr(int type, bool sign)
{
	switch (type) {
	case '+': return INSTR_ADD;
	case '-': return INSTR_SUB;
	case '*': return INSTR_MUL;
	case '/': return sign ? INSTR_IDIV : INSTR_UDIV;
	case '%': return sign ? INSTR_IMOD : INSTR_UMOD;
	case '&': return INSTR_AND;
	case '|': return INSTR_OR;
	case '^': return INSTR_XOR;
	case TOK_TWICE('<'): return INSTR_SHL;
	case TOK_TWICE('>'): return sign ? INSTR_ASHR : INSTR_LSHR;
	default:
		assert(false);
		return 0;
	}
}

int
binop_cond(int type, bool sign)
{
	switch (type) {
	case TOK_EQOP('='): return COND_EQ;
	case TOK_EQOP('!'): return COND_NE;
	case '<': return sign ? COND_SLT : COND_ULT;
	case '>': return sign ? COND_SGT : COND_UGT;
	case TOK_EQOP('<'): return sign ? COND_SLE : COND_ULE;
	case TOK_EQOP('>'): return sign ? COND_SGE : COND_UGE;
	default:
		assert(false);
		return 0;
	}
}

struct type
convert(struct type ltype, struct type rtype)
{
	promote(&ltype);
	promote(&rtype);

	struct type type = {0};
	assert(is_int_type(&ltype));
	assert(is_int_type(&rtype));
	bool same_signedness = (ltype.flags & TF_UNSIGNED) == (rtype.flags & TF_UNSIGNED);
	if (ltype.kind == rtype.kind && same_signedness) {
		// If both operands have the same type, then no further conversion is needed.
		type = ltype;
	} else if (same_signedness) {
		// Otherwise, if both operands have signed integer types or both have unsigned
		// integer types, the operand with the type of lesser integer conversion rank is
		// converted to the type of the operand with greater rank.
		type.kind = MAX(ltype.kind, rtype.kind);
		type.flags = ltype.flags & TF_UNSIGNED;
	} else {
		struct type *unsign = ltype.flags & TF_UNSIGNED ? &ltype : &rtype;
		struct type *sign = ltype.flags & TF_UNSIGNED ? &rtype : &ltype;
		if (unsign->kind >= sign->kind) {
			// Otherwise, if the operand that has unsigned integer type has rank greater or
			// equal to the rank of the type of the other operand, then the operand with
			// signed integer type is converted to the type of the operand with unsigned
			// integer type.
			type = *unsign;
		} else if (type_size_bits(sign) > type_size_bits(unsign)) {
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
	return type;
}

struct typed_oper
parse_infix_expr(struct scope *scope, struct func *func, int prec)
{
	struct typed_oper left = parse_cast_expr(scope, func);

	for (;;) {
		struct token op = peek(scope, 1);
		int lprec = precedence(op.type);
		if (lprec < prec)
			break;
		next(scope);

		struct typed_oper right = parse_infix_expr(scope, func, lprec + 1);
		if (!is_int_type(&left.type) || !is_int_type(&right.type))
			error(op.pos, "currently only integer types are supported in infix expressions");

		struct typed_oper result = {0};
		result.pos = op.pos;
		if (is_comparison(op.type)) {
			result.type.kind = T_INT;
			struct type cmp_type = convert(left.type, right.type);
			left = do_cast(func, cmp_type, left);
			right = do_cast(func, cmp_type, right);
		} else if (op.type == TOK_TWICE('>') || op.type == TOK_TWICE('<')) {
			promote(&left.type);
			promote(&right.type);
			left = do_cast(func, left.type, left);
			right = do_cast(func, right.type, right);
			result.type = left.type;
		} else {
			result.type = convert(left.type, right.type);
			left = do_cast(func, result.type, left);
			right = do_cast(func, result.type, right);
		}

		bool constant = left.value.kind == OPER_INT && right.value.kind == OPER_INT;
		if (constant && (result.type.flags & TF_UNSIGNED)) {
			result.value.bits = type_size_bits(&result.type);
			assert(result.value.bits <= 8 * sizeof(result.value.int_val));
			result.value.kind = OPER_INT;
			unsigned long long l = left.value.int_val;
			unsigned long long r = right.value.int_val;
			bool overflow = false;
			bool underflow = false;
			switch (op.type) {
			case '+':
				overflow = r > ULLONG_MAX - l;
				result.value.int_val = l + r;
				break;
			case '-':
				underflow = r > l;
				result.value.int_val = l - r;
				break;
			case '*':
				overflow = r > ULLONG_MAX / l;
				result.value.int_val = l * r;
				break;
			case '/':
				if (!r) {
					warning(op.pos, "division by zero");
					result.value.int_val = 0;
				} else {
					result.value.int_val = l / r;
				}
				break;
			case '%':
				if (!r) {
					warning(op.pos, "division by zero");
					result.value.int_val = 0;
				} else {
					result.value.int_val = l % r;
				}
				break;
			case '&':
				result.value.int_val = l & r;
				break;
			case '|':
				result.value.int_val = l | r;
				break;
			case '^':
				result.value.int_val = l ^ r;
				break;
			case TOK_TWICE('<'):
				if (r >= result.value.bits) {
					warning(op.pos, "left shift amount is larger than type width");
					result.value.int_val = 0;
				} else { 
					result.value.int_val = l << r;
				}
				overflow = l > N_BITS(result.value.bits) >> r;
				break;
			case TOK_TWICE('>'):
				if (r >= result.value.bits) {
					warning(op.pos, "right shift amount is larger than type width");
					result.value.int_val = 0;
				} else { 
					result.value.int_val = l >> r;
				}
				break;
			case TOK_EQOP('='):
				result.value.int_val = l == r;
				break;
			case TOK_EQOP('!'):
				result.value.int_val = l != r;
				break;
			case '<':
				result.value.int_val = l < r;
				break;
			case '>':
				result.value.int_val = l > r;
				break;
			case TOK_EQOP('<'):
				result.value.int_val = l <= r;
				break;
			case TOK_EQOP('>'):
				result.value.int_val = l >= r;
				break;
			}
			if (overflow || (op.type != '-' && result.value.int_val > N_BITS(result.value.bits)))
				warning(op.pos, "compile-time operation overflows");
			else if (underflow || result.value.int_val > N_BITS(result.value.bits))
				warning(op.pos, "compile-time operation underflows");
			result.value.int_val &= N_BITS(result.value.bits);
		} else if (constant) {
			result.value.bits = type_size_bits(&result.type);
			assert(result.value.bits <= 8 * sizeof(result.value.int_val));
			result.value.kind = OPER_INT;
			long long min = -(long long)N_BITS(result.value.bits - 1) - 1;
			long long l, r;
			if (left.value.int_val > N_BITS(result.value.bits - 1))
				l = min + (left.value.int_val & N_BITS(result.value.bits - 1));
			else
				l = left.value.int_val;
			if (right.value.int_val > N_BITS(result.value.bits - 1))
				r = min + (right.value.int_val & N_BITS(result.value.bits - 1));
			else
				r = right.value.int_val;
			long long value = 0;
			bool overflow = false;
			bool underflow = false;
			switch (op.type) {
			case '+':
				if (l > 0 && r > LLONG_MAX - l) {
					value = LLONG_MIN + r - (LLONG_MAX - l + 1);
					overflow = true;
				} else if (l < 0 && r < LLONG_MIN - l) {
					value = LLONG_MAX + r - (LLONG_MIN - l - 1);
					underflow = true;
				} else {
					value = l + r;
				}
				break;
			case '-':
				if (l > 0 && r < l - LLONG_MAX) {
					value = LLONG_MIN + r + (LLONG_MAX - l + 1);
					overflow = true;
				} else if (l < 0 && r > l - LLONG_MIN) {
					value = LLONG_MAX + r + (LLONG_MIN - l - 1);
					underflow = true;
				} else {
					value = l - r;
				}
				break;
			case '*':
				if (l > 0) {
					if (r > 0 && l > LLONG_MAX / r)
						overflow = true;
					else if (r < 0 && r < LLONG_MIN / l)
						underflow = true;
				} else if (l < 0) {
					if (r > 0 && l < LLONG_MIN / r)
						overflow = true;
					else if (r < 0 && r < LLONG_MAX / l)
						underflow = true;
				}
				if (overflow || underflow) {
					unsigned long long p = left.value.int_val * right.value.int_val;
					memcpy(&value, &p, sizeof(value));
				} else {
					value = l * r;
				}
				break;
			case '/':
				if (!r) {
					warning(op.pos, "division by zero");
					value = 0;
				} else if (l == LLONG_MIN && r == -1) {
					overflow = true;
					value = 0;
				} else {
					value = l / r;
				}
				break;
			case '%':
				if (!r) {
					warning(op.pos, "division by zero");
					value = 0;
				} else if (l == LLONG_MIN && r == -1) {
					overflow = true;
					value = 0;
				} else {
					value = l % r;
				}
				break;
			case '&':
				value = l & r;
				break;
			case '|':
				value = l | r;
				break;
			case '^':
				value = l ^ r;
				break;
			case TOK_TWICE('<'):
				if (r < 0) {
					warning(op.pos, "left shift amount is negative");
					value = 0;
				} else if (r >= result.value.bits) {
					warning(op.pos, "left shift amount is larger than type width");
					value = 0;
				} else if (l < 0 || l > (long long)N_BITS(result.value.bits - 1) >> r) {
					overflow = true;
					unsigned long long s = left.value.int_val << right.value.int_val;
					memcpy(&value, &s, sizeof(value));
				} else { 
					value = l << r;
				}
				break;
			case TOK_TWICE('>'):
				if (r < 0) {
					warning(op.pos, "right shift amount is negative");
					value = 0;
				} else if (r >= result.value.bits) {
					warning(op.pos, "right shift amount is larger than type width");
					value = 0;
				} else { 
					value = l >> r;
				}
				break;
			case TOK_EQOP('='):
				value = l == r;
				break;
			case TOK_EQOP('!'):
				value = l != r;
				break;
			case '<':
				value = l < r;
				break;
			case '>':
				value = l > r;
				break;
			case TOK_EQOP('<'):
				value = l <= r;
				break;
			case TOK_EQOP('>'):
				value = l >= r;
				break;
			}
			if (overflow || value > (long long)N_BITS(result.value.bits - 1))
				warning(op.pos, "compile-time operation overflows");
			else if (underflow || value < -(long long)N_BITS(result.value.bits - 1) - 1)
				warning(op.pos, "compile-time operation underflows");
			memcpy(&result.value.int_val, &value, sizeof(result.value.int_val));
			result.value.int_val &= N_BITS(result.value.bits);
		} else if (is_comparison(op.type)) {
			struct instr instr = {0};
			instr.pos = op.pos;
			instr.type = (struct type) {.kind = T_BITINT, .bits = 1};
			instr.kind = INSTR_CMP;
			instr.cond = binop_cond(op.type, !(result.type.flags & TF_UNSIGNED));
			instr.opers[0] = as_rvalue(func, left);
			instr.opers[1] = as_rvalue(func, right);
			result.value.kind = OPER_REG;
			result.value.reg = add_reg_instr(func, instr);

			instr.type = to_ir_type(result.type);
			instr.kind = INSTR_ZEXT;
			instr.opers[0] = result.value;
			result.value.kind = OPER_REG;
			result.value.reg = add_reg_instr(func, instr);
		} else {
			struct instr instr = {0};
			instr.pos = op.pos;
			instr.type = to_ir_type(result.type);
			instr.kind = binop_instr(op.type, !(result.type.flags & TF_UNSIGNED));
			instr.opers[0] = as_rvalue(func, left);
			instr.opers[1] = as_rvalue(func, right);

			result.value.kind = OPER_REG;
			result.value.reg = add_reg_instr(func, instr);
		}

		left = result;
	}

	return left;
}

struct typed_oper
parse_cond_expr(struct scope *scope, struct func *func)
{
	return parse_infix_expr(scope, func, 0);
#if 0
	struct typed_oper cond = parse_infix_expr(scope, 0);

	struct token token = peek(scope, 1);
	if (token.type != '?')
		return cond;
	next(scope);

	struct expr header = {0};
	header.ast.kind = AST_COND;
	header.ast.pos = token.pos;

	struct expr *left = parse_expr(scope, func);

	token = next(scope);
	if (token.type != ':')
		error(token.pos, "expected ':' in conditional expression");

	struct expr *right = parse_cond_expr(scope, func);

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
#endif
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

struct typed_oper
parse_assign_expr(struct scope *scope, struct func *func)
{
	struct typed_oper left = parse_cond_expr(scope, func);

	struct token token = peek(scope, 1);
	if (!is_assign_op(token.type))
		return left;
	next(scope);

	assert(left.value.kind == OPER_REG);
	struct typed_oper right = parse_assign_expr(scope, func);

	struct instr instr = {0};
	instr.kind = INSTR_STORE;
	instr.pos = token.pos;
	instr.opers[0] = left.value;
	instr.opers[1] = as_rvalue(func, do_cast(func, left.type, right));

	add_instr(func, instr);

	return left;
}

struct typed_oper
parse_expr(struct scope *scope, struct func *func)
{
	return parse_assign_expr(scope, func);
}

void parse_decl(struct scope *, struct func *func);

void
parse_stmt(struct scope *scope, struct func *func)
{
	struct token token = peek(scope, 1);
	struct token first_token = token;
	if (token.type == TOK_KEYWORD && token.src == return_symbol) {
		next(scope);

		struct instr instr = {0};
		instr.kind = INSTR_RET;
		instr.pos = first_token.pos;

		token = peek(scope, 1);
		if (token.type != ';') {
			instr.opers[0] = as_rvalue(func, do_cast(func, func->ret_type, parse_expr(scope, func)));
			token = peek(scope, 1);
			if (token.type != ';')
				error(token.pos, "expected ';' after return statement");
		}
		next(scope);

		add_instr(func, instr);

		return;
	} else if (token.type == TOK_KEYWORD && token.src == if_symbol) {
		next(scope);

		token = next(scope);
		if (token.type != '(')
			error(token.pos, "expected '(' after if");

		struct typed_oper cond = parse_expr(scope, func);

		token = next(scope);
		if (token.type != ')')
			error(token.pos, "expected ')' after if condition");

		struct instr instr = {0};
		instr.kind = INSTR_CMP;
		instr.cond = COND_NE;
		instr.pos = cond.pos;
		instr.opers[0] = as_rvalue(func, cond);
		instr.opers[1] = (struct oper){.kind = OPER_INT, .bits = type_size_bits(&cond.type), .int_val = 0};

		//struct ast *if_branch = parse_stmt(scope, func);

		//struct if_stmt *stmt = bmalloc(sizeof(*stmt));
		//stmt->ast.kind = AST_IF;
		//stmt->ast.pos = first_token.pos;
		//stmt->cond = cond;
		//stmt->if_branch = if_branch;
		//stmt->else_branch = NULL;

		//token = peek(scope, 1);
		//if (token.type == TOK_KEYWORD && token.src == else_symbol) {
		//	next(scope);
		//	stmt->else_branch = parse_stmt(scope, func);
		//}

		//return &stmt->ast;
		return;
	}

	parse_expr(scope, func);
	token = next(scope);
	if (token.type != ';')
		error(token.pos, "expected ';' after an expression");
}

void
parse_ast(struct scope *scope, struct func *func)
{
	if (starts_decl(peek(scope, 1))) {
		parse_decl(scope, func);
		return;
	}

	parse_stmt(scope, func);
}

// Parses declarations and adds them to the given scope.
void
parse_decl(struct scope *scope, struct func *func)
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
		new_decl->pos = peek(scope, 1).pos;

		new_decl->type = parse_declarator(scope, base_type, &new_decl->ident);
		if (new_decl->type.child && !new_decl->ident)
			error(new_decl->pos, "please name your variables", new_decl->type.kind);
		if (new_decl->type.kind == T_VOID)
			error(new_decl->pos, "declarations with type 'void' are not allowed");

#if 0
		printf("declaring %s with type %d\n", new_decl->ident, new_decl->type.kind);
		for (struct type *child = new_decl->type.child; child; child = child->child)
			printf("    child type %d\n", child->kind);
#endif

		func_def = new_decl->type.kind == T_FUNC && peek(scope, 1).type == '{';
		if (func_def && scope->parent)
			error(new_decl->pos, "functions may only be defined at the top-level scope");

		struct decl *prev_decl = table_get(&scope->idents, new_decl->ident);
		if (prev_decl) {
			if (func_def && prev_decl->body)
				error(new_decl->pos, "redefinition of function '%s'", new_decl->ident);
			// TODO: double declarations are also not allowed if there are initializers
			if (!types_equal(&new_decl->type, &prev_decl->type))
				error(new_decl->pos, "incompatible redeclaration of '%s'", new_decl->ident);
			if (!scope->parent)
				error(new_decl->pos, "redeclarations are only allowed at file scope");
		}

		table_add(&scope->idents, new_decl->ident, new_decl);

		if (func_def) {
			if (declnum > 0)
				error(new_decl->pos, "you can't declare variables before a function definition");

			new_decl->body = bmalloc(sizeof(*new_decl->body));
			*new_decl->body = (struct func){0};
			new_decl->body->scope.parent = scope;
			new_decl->body->ret_type = *new_decl->type.child;
			add_block(new_decl->body);

			next(scope);
			while (peek(scope, 1).type != '}')
				parse_ast(&new_decl->body->scope, new_decl->body);
			next(scope);
			break;
		} else if (func && new_decl->type.kind != T_FUNC && new_decl->storage == STORE_DEFAULT) {
			struct instr instr = {0};
			instr.pos = new_decl->pos;
			instr.kind = INSTR_ALLOC;
			instr.type.kind = T_PTR;
			instr.size = type_size(&new_decl->type);
			instr.align = type_align(&new_decl->type);
			new_decl->reg = add_reg_instr(func, instr);
		}

		token = next(scope);

		declnum++;
	} while (token.type == ',');

	if (!func_def && token.type != ';')
		error(token.pos, "expected ';'");
}

void
print_type(struct type *type)
{
	switch (type->kind) {
	case T_BITINT:
		printf("i%d", type->bits);
		break;
	case T_PTR:
		printf("ptr");
		break;
	default:
		assert(false);
	}
}

void
print_oper(struct func *func, struct oper oper)
{
	switch (oper.kind) {
	case OPER_INT:
		printf("i%d %llu", oper.bits, oper.int_val);
		break;
	case OPER_REG:
		print_type(&get_reg_instr(func, oper.reg)->type);
		printf(" $%d", oper.reg);
		break;
	}
}

void
print_binop(struct func *func, const char *name, struct instr instr)
{
	printf("  $%d = %s ", instr.reg, name);
	print_oper(func, instr.opers[0]);
	printf(", ");
	print_oper(func, instr.opers[1]);
	putchar('\n');
}

void
print_func(struct func *func)
{
	for (int i = 0; i < func->nblocks; i++) {
		struct block *block = func->blocks[i];
		printf("%d:\n", i);
		for (int j = 0; j < block->ninstrs; j++) {
			struct instr instr = block->instrs[j];
			switch (instr.kind) {
			case INSTR_ALLOC:
				printf("  $%d = alloc %zu, %zu\n", instr.reg, instr.size, instr.align);
				break;
			case INSTR_STORE:
				printf("  store ");
				print_oper(func, instr.opers[0]);
				printf(", ");
				print_oper(func, instr.opers[1]);
				putchar('\n');
				break;
			case INSTR_LOAD:
				printf("  $%d = load ", instr.reg);
				print_type(&instr.type);
				printf(", ");
				print_oper(func, instr.opers[0]);
				putchar('\n');
				break;
			case INSTR_TRUNC:
				printf("  $%d = trunc ", instr.reg);
				print_type(&instr.type);
				printf(", ");
				print_oper(func, instr.opers[0]);
				putchar('\n');
				break;
			case INSTR_SEXT:
				printf("  $%d = sext ", instr.reg);
				print_type(&instr.type);
				printf(", ");
				print_oper(func, instr.opers[0]);
				putchar('\n');
				break;
			case INSTR_ZEXT:
				printf("  $%d = zext ", instr.reg);
				print_type(&instr.type);
				printf(", ");
				print_oper(func, instr.opers[0]);
				putchar('\n');
				break;
			case INSTR_ADD:
				print_binop(func, "add", instr);
				break;
			case INSTR_SUB:
				print_binop(func, "sub", instr);
				break;
			case INSTR_MUL:
				print_binop(func, "mul", instr);
				break;
			case INSTR_UDIV:
				print_binop(func, "udiv", instr);
				break;
			case INSTR_IDIV:
				print_binop(func, "idiv", instr);
				break;
			case INSTR_UMOD:
				print_binop(func, "umod", instr);
				break;
			case INSTR_IMOD:
				print_binop(func, "imod", instr);
				break;
			case INSTR_AND:
				print_binop(func, "and", instr);
				break;
			case INSTR_OR:
				print_binop(func, "or", instr);
				break;
			case INSTR_XOR:
				print_binop(func, "xor", instr);
				break;
			case INSTR_SHL:
				print_binop(func, "shl", instr);
				break;
			case INSTR_LSHR:
				print_binop(func, "lshr", instr);
				break;
			case INSTR_ASHR:
				print_binop(func, "ashr", instr);
				break;
			case INSTR_CMP:
				printf("  $%d = cmp ", instr.reg);
				switch (instr.cond) {
				case COND_EQ: printf("eq "); break;
				case COND_NE: printf("ne "); break;
				case COND_SLT: printf("slt "); break;
				case COND_ULT: printf("ult "); break;
				case COND_SGT: printf("sgt "); break;
				case COND_UGT: printf("ugt "); break;
				case COND_SLE: printf("sle "); break;
				case COND_ULE: printf("ule "); break;
				case COND_SGE: printf("sge "); break;
				case COND_UGE: printf("uge "); break;
				}
				print_oper(func, instr.opers[0]);
				printf(", ");
				print_oper(func, instr.opers[1]);
				putchar('\n');
				break;
			case INSTR_RET:
				printf("  ret ");
				if (instr.opers[0].kind != OPER_NONE)
					print_oper(func, instr.opers[0]);
				putchar('\n');
				break;
			default:
				printf("  unknown\n");
			}
		}
	}
}

/////////////////////////
// X64 code generation
/////////////////////////

enum {
	OP_NONE,
	OP_REG,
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

	X64REG_AL = X64REG_GA | X64REG_8BIT,
	X64REG_CL = X64REG_GC | X64REG_8BIT,
	X64REG_DL = X64REG_GD | X64REG_8BIT,
	X64REG_BL = X64REG_GB | X64REG_8BIT,
	X64REG_AH = X64REG_GSP | X64REG_8BIT,
	X64REG_CH = X64REG_GBP | X64REG_8BIT,
	X64REG_DH = X64REG_GSI | X64REG_8BIT,
	X64REG_BH = X64REG_GDI | X64REG_8BIT,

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
		return 0;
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
	return 0;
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

	X64_CWD,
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
	X64_SHL,
	X64_SHR,
	X64_SAR,

	X64_CMP,
	X64_SETE,
	X64_SETNE,
	X64_SETL,
	X64_SETLE,
	X64_SETG,
	X64_SETGE,
	X64_SETB,
	X64_SETBE,
	X64_SETA,
	X64_SETAE,
};

enum {
	X64P_RM,
	X64P_REG,
};

struct x64_opform {
	char type;
	char place;
	bool add_to_opcode;
	bool sext;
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
	[X64_CWD] = {
		{.opcode = 0x6699},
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
		{.opcode = 0x03, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0x03, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}},
		{.opcode = 0x83, .opcode_ext = 0, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8, .sext = true}},
		{.opcode = 0x83, .opcode_ext = 0, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8, .sext = true}},
		{.opcode = 0x81, .opcode_ext = 0, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0x81, .opcode_ext = 0, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM32, .sext = true}},
	},
	[X64_SUB] = {
		{.opcode = 0x29, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_REG32, .place = X64P_REG}},
		{.opcode = 0x29, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_REG64, .place = X64P_REG}},
		{.opcode = 0x2B, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0x2B, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}},
		{.opcode = 0x83, .opcode_ext = 5, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8, .sext = true}},
		{.opcode = 0x83, .opcode_ext = 5, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8, .sext = true}},
		{.opcode = 0x81, .opcode_ext = 5, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0x81, .opcode_ext = 5, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM32, .sext = true}},
	},
	[X64_IMUL] = {
		{.opcode = 0x6B, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}, .op3 = {.type = OP_IMM8, .sext = true}},
		{.opcode = 0x6B, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}, .op3 = {.type = OP_IMM8, .sext = true}},
		{.opcode = 0x69, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}, .op3 = {.type = OP_IMM32}},
		{.opcode = 0x69, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}, .op3 = {.type = OP_IMM32, .sext = true}},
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
		{.opcode = 0x23, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0x23, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}},
		{.opcode = 0x83, .opcode_ext = 4, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8, .sext = true}},
		{.opcode = 0x83, .opcode_ext = 4, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8, .sext = true}},
		{.opcode = 0x81, .opcode_ext = 4, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0x81, .opcode_ext = 4, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM32, .sext = true}},
	},
	[X64_OR] = {
		{.opcode = 0x09, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_REG32, .place = X64P_REG}},
		{.opcode = 0x09, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_REG64, .place = X64P_REG}},
		{.opcode = 0x0B, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0x0B, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}},
		{.opcode = 0x83, .opcode_ext = 1, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8, .sext = true}},
		{.opcode = 0x83, .opcode_ext = 1, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8, .sext = true}},
		{.opcode = 0x81, .opcode_ext = 1, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0x81, .opcode_ext = 1, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM32, .sext = true}},
	},
	[X64_XOR] = {
		{.opcode = 0x31, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_REG32, .place = X64P_REG}},
		{.opcode = 0x31, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_REG64, .place = X64P_REG}},
		{.opcode = 0x33, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0x33, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}},
		{.opcode = 0x83, .opcode_ext = 6, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8, .sext = true}},
		{.opcode = 0x83, .opcode_ext = 6, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8, .sext = true}},
		{.opcode = 0x81, .opcode_ext = 6, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0x81, .opcode_ext = 6, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM32, .sext = true}},
	},
	// TODO: add ways to encode shifts by one bit more efficiently.
	[X64_SHL] = {
		{.opcode = 0xD2, .opcode_ext = 4, .op1 = {.type = OP_RM8, .place = X64P_RM}},
		{.opcode = 0xD3, .opcode_ext = 4, .op1 = {.type = OP_RM16, .place = X64P_RM}},
		{.opcode = 0xD3, .opcode_ext = 4, .op1 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0xD3, .opcode_ext = 4, .op1 = {.type = OP_RM64, .place = X64P_RM}},
		{.opcode = 0xC0, .opcode_ext = 4, .op1 = {.type = OP_RM8, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0xC1, .opcode_ext = 4, .op1 = {.type = OP_RM16, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0xC1, .opcode_ext = 4, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0xC1, .opcode_ext = 4, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
	},
	[X64_SHR] = {
		{.opcode = 0xD2, .opcode_ext = 5, .op1 = {.type = OP_RM8, .place = X64P_RM}},
		{.opcode = 0xD3, .opcode_ext = 5, .op1 = {.type = OP_RM16, .place = X64P_RM}},
		{.opcode = 0xD3, .opcode_ext = 5, .op1 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0xD3, .opcode_ext = 5, .op1 = {.type = OP_RM64, .place = X64P_RM}},
		{.opcode = 0xC0, .opcode_ext = 5, .op1 = {.type = OP_RM8, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0xC1, .opcode_ext = 5, .op1 = {.type = OP_RM16, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0xC1, .opcode_ext = 5, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0xC1, .opcode_ext = 5, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
	},
	[X64_SAR] = {
		{.opcode = 0xD2, .opcode_ext = 7, .op1 = {.type = OP_RM8, .place = X64P_RM}},
		{.opcode = 0xD3, .opcode_ext = 7, .op1 = {.type = OP_RM16, .place = X64P_RM}},
		{.opcode = 0xD3, .opcode_ext = 7, .op1 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0xD3, .opcode_ext = 7, .op1 = {.type = OP_RM64, .place = X64P_RM}},
		{.opcode = 0xC0, .opcode_ext = 7, .op1 = {.type = OP_RM8, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0xC1, .opcode_ext = 7, .op1 = {.type = OP_RM16, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0xC1, .opcode_ext = 7, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0xC1, .opcode_ext = 7, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
	},
	[X64_CMP] = {
		{.opcode = 0x3A, .op1 = {.type = OP_REG8, .place = X64P_REG}, .op2 = {.type = OP_RM8, .place = X64P_RM}},
		{.opcode = 0x3B, .op1 = {.type = OP_REG16, .place = X64P_REG}, .op2 = {.type = OP_RM16, .place = X64P_RM}},
		{.opcode = 0x3B, .op1 = {.type = OP_REG32, .place = X64P_REG}, .op2 = {.type = OP_RM32, .place = X64P_RM}},
		{.opcode = 0x3B, .op1 = {.type = OP_REG64, .place = X64P_REG}, .op2 = {.type = OP_RM64, .place = X64P_RM}},
		{.opcode = 0x38, .op1 = {.type = OP_RM8, .place = X64P_RM}, .op2 = {.type = OP_REG8, .place = X64P_REG}},
		{.opcode = 0x39, .op1 = {.type = OP_RM16, .place = X64P_RM}, .op2 = {.type = OP_REG16, .place = X64P_REG}},
		{.opcode = 0x39, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_REG32, .place = X64P_REG}},
		{.opcode = 0x39, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_REG64, .place = X64P_REG}},
		{.opcode = 0x80, .opcode_ext = 7, .op1 = {.type = OP_RM8, .place = X64P_RM}, .op2 = {.type = OP_IMM8}},
		{.opcode = 0x81, .opcode_ext = 7, .op1 = {.type = OP_RM16, .place = X64P_RM}, .op2 = {.type = OP_IMM16}},
		{.opcode = 0x81, .opcode_ext = 7, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM32}},
		{.opcode = 0x81, .opcode_ext = 7, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM32, .sext = true}},
		{.opcode = 0x83, .opcode_ext = 7, .op1 = {.type = OP_RM16, .place = X64P_RM}, .op2 = {.type = OP_IMM8, .sext = true}},
		{.opcode = 0x83, .opcode_ext = 7, .op1 = {.type = OP_RM32, .place = X64P_RM}, .op2 = {.type = OP_IMM8, .sext = true}},
		{.opcode = 0x83, .opcode_ext = 7, .op1 = {.type = OP_RM64, .place = X64P_RM}, .op2 = {.type = OP_IMM8, .sext = true}},
	},
	[X64_SETE] = {
		{.opcode = 0x0F94, .op1 = {.type = OP_RM8, .place = X64P_RM}},
	},
	[X64_SETNE] = {
		{.opcode = 0x0F95, .op1 = {.type = OP_RM8, .place = X64P_RM}},
	},
	[X64_SETL] = {
		{.opcode = 0x0F9C, .op1 = {.type = OP_RM8, .place = X64P_RM}},
	},
	[X64_SETLE] = {
		{.opcode = 0x0F9E, .op1 = {.type = OP_RM8, .place = X64P_RM}},
	},
	[X64_SETG] = {
		{.opcode = 0x0F9F, .op1 = {.type = OP_RM8, .place = X64P_RM}},
	},
	[X64_SETGE] = {
		{.opcode = 0x0F9D, .op1 = {.type = OP_RM8, .place = X64P_RM}},
	},
	[X64_SETB] = {
		{.opcode = 0x0F92, .op1 = {.type = OP_RM8, .place = X64P_RM}},
	},
	[X64_SETBE] = {
		{.opcode = 0x0F96, .op1 = {.type = OP_RM8, .place = X64P_RM}},
	},
	[X64_SETA] = {
		{.opcode = 0x0F97, .op1 = {.type = OP_RM8, .place = X64P_RM}},
	},
	[X64_SETAE] = {
		{.opcode = 0x0F93, .op1 = {.type = OP_RM8, .place = X64P_RM}},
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
	if (form->type == OP_IMM8 && op->type == OP_IMM && op->imm <= UINT8_MAX)
		return !form->sext || op->imm <= INT8_MAX;
	if (form->type == OP_IMM16 && op->type == OP_IMM && op->imm <= UINT16_MAX)
		return !form->sext || op->imm <= INT16_MAX;
	if (form->type == OP_IMM32 && op->type == OP_IMM && op->imm <= UINT32_MAX)
		return !form->sext || op->imm <= INT32_MAX;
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

size_t
x64oper_size(struct x64_operand oper)
{
	if (oper.type == OP_IMM) {
		if (oper.imm <= UINT8_MAX)
			return 1;
		if (oper.imm <= UINT16_MAX)
			return 2;
		if (oper.imm <= UINT32_MAX)
			return 4;
		return 8;
	}
	if (oper.type == OP_REG)
		return reg_size(oper.reg);
	if (oper.type == OP_MEM)
		return oper.size;
	assert(false);
	return 0;
}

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
	if (instr.op == X64_MOV)
		fprintf(stderr, "%zu %zu\n", x64oper_size(instr.op1), x64oper_size(instr.op2));
	assert(false);
}

struct generator {
	struct code_buf *buf;
	struct func *func;
	size_t frame_size;
	struct {
		size_t offset;
		bool var;
	} *reg_locs;
};

struct x64_operand
gen_oper(struct generator *gen, struct oper *oper)
{
	if (oper->kind == OPER_INT)
		return (struct x64_operand) {.type = OP_IMM, .imm = oper->int_val};
	return (struct x64_operand) {
		.type = OP_MEM,
		.size = type_size(&get_reg_instr(gen->func, oper->reg)->type),
		.reg = X64REG_RSP,
		.off = gen->reg_locs[oper->reg].offset
	};
}

struct x64_operand
gen_reg_loc(struct generator *gen, int reg, size_t size)
{
	struct x64_operand mem = {
		.type = OP_MEM,
		.size = size,
		.reg = X64REG_RSP,
		.off = gen->reg_locs[reg].offset
	};
	return mem;
}

struct x64_operand
gen_ptr(struct generator *gen, struct oper *oper, size_t size)
{
	assert(oper->kind == OPER_REG);
	struct instr *reg_instr = get_reg_instr(gen->func, oper->reg);
	struct x64_operand mem = {
		.type = OP_MEM,
		.size = type_size(&reg_instr->type),
		.reg = X64REG_RSP,
		.off = gen->reg_locs[oper->reg].offset
	};
	if (gen->reg_locs[oper->reg].var) {
		mem.size = size;
		assert(mem.size <= 8);
		return mem;
	}
	struct x64_instr instr = {
		.op = X64_MOV,
		.op1 = {.type = OP_REG, .reg = X64REG_RBX},
		.op2 = mem,
	};
	emit_x64instr(gen->buf, instr);
	return (struct x64_operand) {.type = OP_MEM, .size = size, .reg = X64REG_RBX, .off = 0};
}

struct x64_operand
gen_to_a(struct generator *gen, struct x64_operand oper, size_t size)
{
	struct x64_operand target = {.type = OP_REG, .reg = reg_with_size(X64REG_GA, size)};
	struct x64_instr instr = {
		.op = X64_MOV,
		.op1 = target,
		.op2 = oper,
	};
	emit_x64instr(gen->buf, instr);
	return target;
}

struct x64_operand
gen_loaded(struct generator *gen, struct x64_operand oper)
{
	if (oper.type != OP_MEM)
		return oper;
	return gen_to_a(gen, oper, oper.size);
}

struct x64_operand
gen_to_rm(struct generator *gen, struct x64_operand oper, size_t size)
{
	if (oper.type != OP_IMM)
		return oper;

	struct x64_operand target;
	if (size == 8 && oper.imm < UINT32_MAX)
		// The top half automatically gets zeroed.
		target = (struct x64_operand){.type = OP_REG, .reg = reg_with_size(X64REG_GB, 4)};
	else
		target = (struct x64_operand){.type = OP_REG, .reg = reg_with_size(X64REG_GB, size)};
	emit_x64instr(gen->buf, (struct x64_instr) {
		.op = X64_MOV,
		.op1 = target,
		.op2 = oper,
	});
	return target;
}

// This makes sure any immediate operand fits within a signed 32-bit number,
// and moves it to a temporary register otherwise.
struct x64_operand
gen_safe_imm(struct generator *gen, struct x64_operand oper)
{
	if (oper.type == OP_IMM && oper.imm > INT32_MAX) {
		struct x64_operand target = {.type = OP_REG, .reg = X64REG_RBX};
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOV,
			.op1 = target,
			.op2 = oper,
		});
		return target;
	}
	return oper;
}

void
gen_binop(struct generator *gen, int op, struct instr instr)
{
	size_t size = type_size(&instr.type);
	struct x64_operand target = gen_reg_loc(gen, instr.reg, size);
	struct x64_operand left = gen_to_a(gen, gen_oper(gen, &instr.opers[0]), size);
	struct x64_operand right = gen_oper(gen, &instr.opers[1]);
	if (size > 4)
		right = gen_safe_imm(gen, right);
	emit_x64instr(gen->buf, (struct x64_instr) {
		.op = op,
		.op1 = left,
		.op2 = right,
	});
	emit_x64instr(gen->buf, (struct x64_instr) {
		.op = X64_MOV,
		.op1 = target,
		.op2 = left,
	});
}

void
gen_shift(struct generator *gen, int op, struct instr instr)
{
	size_t size = type_size(&instr.type);
	struct x64_operand target = gen_reg_loc(gen, instr.reg, size);
	struct x64_operand left = gen_to_a(gen, gen_oper(gen, &instr.opers[0]), size);
	struct x64_operand right = gen_oper(gen, &instr.opers[1]);
	if (right.type == OP_IMM) {
		right.imm &= 0xFF;
	} else {
		if (right.type == OP_MEM)
			right.size = 1;
		else if (right.type == OP_REG)
			right.reg = reg_with_size(right.reg & X64REG_BASE, 1);
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOV,
			.op1 = {.type = OP_REG, .reg = X64REG_CL },
			.op2 = right,
		});
		right.type = OP_NONE;
	}
	emit_x64instr(gen->buf, (struct x64_instr) {
		.op = op,
		.op1 = left,
		.op2 = right,
	});
	emit_x64instr(gen->buf, (struct x64_instr) {
		.op = X64_MOV,
		.op1 = target,
		.op2 = left,
	});
}

struct x64_operand
gen_div(struct generator *gen, struct instr instr)
{
	size_t size = type_size(&instr.type);
	struct x64_operand left = gen_to_a(gen, gen_oper(gen, &instr.opers[0]), size);
	struct x64_operand right = gen_to_rm(gen, gen_oper(gen, &instr.opers[1]), size);
	if (size > 1) {
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_XOR,
			.op1 = {.type = OP_REG, .reg = X64REG_EDX},
			.op2 = {.type = OP_REG, .reg = X64REG_EDX},
		});
	}
	emit_x64instr(gen->buf, (struct x64_instr) {
		.op = X64_DIV,
		.op1 = right,
	});
	return left;
}

struct x64_operand
gen_idiv(struct generator *gen, struct instr instr)
{
	size_t size = type_size(&instr.type);
	struct x64_operand left = gen_to_a(gen, gen_oper(gen, &instr.opers[0]), size);
	struct x64_operand right = gen_to_rm(gen, gen_oper(gen, &instr.opers[1]), size);
	if (size == 2)
		emit_x64instr(gen->buf, (struct x64_instr) { .op = X64_CWD });
	else if (size == 4)
		emit_x64instr(gen->buf, (struct x64_instr) { .op = X64_CDQ });
	else if (size == 8)
		emit_x64instr(gen->buf, (struct x64_instr) { .op = X64_CQO });
	emit_x64instr(gen->buf, (struct x64_instr) {
		.op = X64_IDIV,
		.op1 = right,
	});
	return left;
}

void
gen_instr(struct generator *gen, struct instr instr)
{
	// TODO: account for integers with non-power of two bit sizes.
	switch (instr.kind) {
	case INSTR_ALLOC:
		break;
	case INSTR_ADD:
		gen_binop(gen, X64_ADD, instr);
		break;
	case INSTR_SUB:
		gen_binop(gen, X64_SUB, instr);
		break;
	case INSTR_AND:
		gen_binop(gen, X64_AND, instr);
		break;
	case INSTR_OR:
		gen_binop(gen, X64_OR, instr);
		break;
	case INSTR_XOR:
		gen_binop(gen, X64_XOR, instr);
		break;
	case INSTR_SHL:
		gen_shift(gen, X64_SHL, instr);
		break;
	case INSTR_LSHR:
		gen_shift(gen, X64_SHR, instr);
		break;
	case INSTR_ASHR:
		gen_shift(gen, X64_SAR, instr);
		break;
	case INSTR_MUL:;
		size_t size = type_size(&instr.type);
		struct x64_operand target = gen_reg_loc(gen, instr.reg, size);
		struct x64_operand left = gen_to_a(gen, gen_oper(gen, &instr.opers[0]), size);
		struct x64_operand right = gen_oper(gen, &instr.opers[1]);
		if (size > 4)
			right = gen_safe_imm(gen, right);
		if (right.type == OP_IMM) {
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = X64_IMUL,
				.op1 = left,
				.op2 = left,
				.op3 = right,
			});
		} else {
			emit_x64instr(gen->buf, (struct x64_instr) {
				.op = X64_IMUL,
				.op1 = left,
				.op2 = right,
			});
		}
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOV,
			.op1 = target,
			.op2 = left,
		});
		break;
	case INSTR_UDIV:
		size = type_size(&instr.type);
		target = gen_reg_loc(gen, instr.reg, size);
		left = gen_div(gen, instr);
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOV,
			.op1 = target,
			.op2 = left,
		});
		break;
	case INSTR_IDIV:
		size = type_size(&instr.type);
		target = gen_reg_loc(gen, instr.reg, size);
		left = gen_idiv(gen, instr);
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOV,
			.op1 = target,
			.op2 = left,
		});
		break;
	case INSTR_UMOD:
		size = type_size(&instr.type);
		target = gen_reg_loc(gen, instr.reg, size);
		gen_div(gen, instr);
		left = (struct x64_operand){.type = OP_REG, .reg = size == 1 ? X64REG_AH : reg_with_size(X64REG_GD, size)};
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOV,
			.op1 = target,
			.op2 = left,
		});
		break;
	case INSTR_IMOD:
		size = type_size(&instr.type);
		target = gen_reg_loc(gen, instr.reg, size);
		gen_idiv(gen, instr);
		left = (struct x64_operand){.type = OP_REG, .reg = size == 1 ? X64REG_AH : reg_with_size(X64REG_GD, size)};
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOV,
			.op1 = target,
			.op2 = left,
		});
		break;
	case INSTR_CMP:
		size = oper_size(gen->func, instr.opers[0]);
		target = gen_reg_loc(gen, instr.reg, 1);
		left = gen_to_a(gen, gen_oper(gen, &instr.opers[0]), size);
		right = gen_oper(gen, &instr.opers[1]);
		if (size > 4)
			right = gen_safe_imm(gen, right);
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_CMP,
			.op1 = left,
			.op2 = right,
		});
		int op;
		switch (instr.cond) {
		case COND_EQ: op = X64_SETE; break;
		case COND_NE: op = X64_SETNE; break;
		case COND_SLT: op = X64_SETL; break;
		case COND_ULT: op = X64_SETB; break;
		case COND_SGT: op = X64_SETG; break;
		case COND_UGT: op = X64_SETA; break;
		case COND_SLE: op = X64_SETLE; break;
		case COND_ULE: op = X64_SETBE; break;
		case COND_SGE: op = X64_SETGE; break;
		case COND_UGE: op = X64_SETAE; break;
		}
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = op,
			.op1 = (struct x64_operand) {.type = OP_REG, .reg = X64REG_AL},
		});
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOV,
			.op1 = target,
			.op2 = (struct x64_operand) {.type = OP_REG, .reg = X64REG_AL},
		});
		break;
	case INSTR_TRUNC:
		target = gen_reg_loc(gen, instr.reg, type_size(&instr.type));
		left = gen_loaded(gen, gen_oper(gen, &instr.opers[0]));
		if (left.type == OP_MEM)
			left.size = type_size(&instr.type);
		else if (left.type == OP_REG)
			left.reg = reg_with_size(left.reg & X64REG_BASE, type_size(&instr.type));
		else
			assert(false);
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOV,
			.op1 = target,
			.op2 = left,
		});
		break;
	case INSTR_SEXT:
		target = gen_reg_loc(gen, instr.reg, type_size(&instr.type));
		left = (struct x64_operand) {
			.type = OP_REG, 
			.reg = reg_with_size(X64REG_GA, type_size(&instr.type)),
		};
		right = gen_oper(gen, &instr.opers[0]);
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOVSX,
			.op1 = left,
			.op2 = right,
		});
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOV,
			.op1 = target,
			.op2 = left,
		});
		break;
	case INSTR_ZEXT:
		target = gen_reg_loc(gen, instr.reg, type_size(&instr.type));
		left = (struct x64_operand) {
			.type = OP_REG, 
			.reg = reg_with_size(X64REG_GA, type_size(&instr.type)),
		};
		right = gen_oper(gen, &instr.opers[0]);
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOVZX,
			.op1 = left,
			.op2 = right,
		});
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOV,
			.op1 = target,
			.op2 = left,
		});
		break;
	case INSTR_STORE:
		left = gen_ptr(gen, &instr.opers[0], oper_size(gen->func, instr.opers[1]));
		right = gen_loaded(gen, gen_oper(gen, &instr.opers[1]));
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOV,
			.op1 = left,
			.op2 = right,
		});
		break;
	case INSTR_LOAD:
		left = gen_reg_loc(gen, instr.reg, type_size(&instr.type));
		right = gen_loaded(gen, gen_ptr(gen, &instr.opers[0], type_size(&instr.type)));
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_MOV,
			.op1 = left,
			.op2 = right,
		});
		break;
	case INSTR_RET:
		gen_to_a(gen, gen_oper(gen, &instr.opers[0]), type_size(&gen->func->ret_type));
		emit_x64instr(gen->buf, (struct x64_instr) {
			.op = X64_ADD,
			.op1 = {.type = OP_REG, .reg = X64REG_RSP},
			.op2 = {.type = OP_IMM, .imm = gen->frame_size},
		});
		emit_x64instr(gen->buf, (struct x64_instr) {.op = X64_RET});
		break;
	default:
		assert(false);
	}
}

void
gen_func(struct code_buf *buf, struct func *func)
{
	func->code_off = buf->len;

	struct generator gen = {
		.buf = buf,
		.func = func,
	};

	gen.reg_locs = emalloc(func->nregs * sizeof(*gen.reg_locs));
	gen.frame_size = 0;
	for (int i = 0; i < func->nregs; i++) {
		struct instr *instr = get_reg_instr(func, i);
		if (instr->kind == INSTR_ALLOC) {
			gen.reg_locs[i].var = true;
			int a = instr->align;
			gen.frame_size = (gen.frame_size + a - 1) / a * a;
			gen.reg_locs[i].offset = gen.frame_size;
			gen.frame_size += instr->size;
		} else {
			gen.reg_locs[i].var = false;
			int a = type_align(&instr->type);
			gen.frame_size = (gen.frame_size + a - 1) / a * a;
			gen.reg_locs[i].offset = gen.frame_size;
			gen.frame_size += type_size(&instr->type);
		}
	}
	gen.frame_size = (gen.frame_size + 15) / 16 * 16;
	printf("stack frame size: %zu\n", gen.frame_size);

	if (gen.frame_size) {
		struct x64_instr instr = {
			.op = X64_SUB,
			.op1 = {.type = OP_REG, .reg = X64REG_RSP},
			.op2 = {.type = OP_IMM, .imm = gen.frame_size},
		};
		emit_x64instr(buf, instr);
	}

	for (int i = 0; i < func->nblocks; i++) {
		struct block *block = func->blocks[i];
		for (int j = 0; j < block->ninstrs; j++)
			gen_instr(&gen, block->instrs[j]);
	}

	free(gen.reg_locs);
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
		parse_decl(&top_scope, NULL);
	}

	size_t nfuncs = 0;
	struct code_buf code_buf = {0};
	for (size_t i = 0; i < top_scope.idents.cap; i++) {
		if (!top_scope.idents.entries[i].key)
			continue;
		struct decl *decl = top_scope.idents.entries[i].val;
		if (decl->type.kind != T_FUNC)
			continue;
		nfuncs++;
		printf("found function %s\n", decl->ident);
		print_func(decl->body);
		gen_func(&code_buf, decl->body);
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
	for (size_t i = 0; i < top_scope.idents.cap; i++) {
		if (!top_scope.idents.entries[i].key)
			continue;
		struct decl *decl = top_scope.idents.entries[i].val;
		if (decl->type.kind != T_FUNC)
			continue;
		sh_symboltab.size += strlen(decl->ident) + 1;
	}
	sh_symboltab.addralign = 1;
	write(out_file, &sh_symboltab, sizeof(sh_symboltab));

	struct sectheader symtab = {0};
	symtab.name = 9;
	symtab.type = SHT_SYMTAB;
	symtab.offset = (sh_symboltab.offset + sh_symboltab.size + 7) / 8 * 8;
	symtab.size = (nfuncs + 3) * sizeof(struct elfsym);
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
	for (size_t i = 0; i < top_scope.idents.cap; i++) {
		if (!top_scope.idents.entries[i].key)
			continue;
		struct decl *decl = top_scope.idents.entries[i].val;
		if (decl->type.kind != T_FUNC)
			continue;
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
	for (size_t i = 0; i < top_scope.idents.cap; i++) {
		if (!top_scope.idents.entries[i].key)
			continue;
		struct decl *decl = top_scope.idents.entries[i].val;
		if (decl->type.kind != T_FUNC)
			continue;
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
