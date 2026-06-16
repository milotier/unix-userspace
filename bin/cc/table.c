#include <assert.h>
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../util.h"
#include "balloc.h"
#include "table.h"

// The table of interned strings.
static struct {
	char **entries;
	size_t used, cap;
} symbols;

const char *if_symbol;
const char *else_symbol;
const char *while_symbol;
const char *for_symbol;
const char *switch_symbol;
const char *case_symbol;
const char *break_symbol;
const char *continue_symbol;
const char *return_symbol;
const char *enum_symbol;
const char *struct_symbol;
const char *union_symbol;
const char *void_symbol;
const char *char_symbol;
const char *short_symbol;
const char *int_symbol;
const char *long_symbol;
const char *float_symbol;
const char *double_symbol;
const char *bool_symbol;
const char *unsigned_symbol;
const char *signed_symbol;
const char *const_symbol;
const char *restrict_symbol;
const char *volatile_symbol;
const char *typedef_symbol;
const char *extern_symbol;
const char *static_symbol;
const char *inline_symbol;
const char *auto_symbol;
const char *register_symbol;
const char *alignas_symbol;
const char *alignof_symbol;
const char *sizeof_symbol;
const char *noreturn_symbol;
const char *generic_symbol;
const char *staticassert_symbol;
const char *__line___symbol;
const char *__file___symbol;
const char *defined_symbol;
const char *error_symbol;
const char *define_symbol;
const char *undef_symbol;
const char *include_symbol;
const char *ifdef_symbol;
const char *ifndef_symbol;
const char *elif_symbol;
const char *endif_symbol;

static const struct {
	const char *str;
	const char **strptr;
	bool keyword;
} keywords[] = {
	{"if", &if_symbol, true},
	{"else", &else_symbol, true},
	{"while", &while_symbol, true},
	{"for", &for_symbol, true},
	{"switch", &switch_symbol, true},
	{"case", &case_symbol, true},
	{"break", &break_symbol, true},
	{"continue", &continue_symbol, true},
	{"return", &return_symbol, true},
	{"enum", &enum_symbol, true},
	{"struct", &struct_symbol, true},
	{"union", &union_symbol, true},
	{"void", &void_symbol, true},
	{"char", &char_symbol, true},
	{"short", &short_symbol, true},
	{"int", &int_symbol, true},
	{"long", &long_symbol, true},
	{"float", &float_symbol, true},
	{"double", &double_symbol, true},
	{"_Bool", &bool_symbol, true},
	{"unsigned", &unsigned_symbol, true},
	{"signed", &signed_symbol, true},
	{"const", &const_symbol, true},
	{"restrict", &restrict_symbol, true},
	{"volatile", &volatile_symbol, true},
	{"typedef", &typedef_symbol, true},
	{"extern", &extern_symbol, true},
	{"static", &static_symbol, true},
	{"inline", &inline_symbol, true},
	{"auto", &auto_symbol, true},
	{"register", &register_symbol, true},
	{"_Alignof", &alignof_symbol, true},
	{"sizeof", &sizeof_symbol, true},
	{"_Alignas", &alignas_symbol, true},
	{"_Noreturn", &noreturn_symbol, true},
	{"_Generic", &generic_symbol, true},
	{"_Static_assert", &staticassert_symbol, true},
	{"__LINE__", &__line___symbol, false},
	{"__FILE__", &__file___symbol, false},
	{"defined", &defined_symbol, false},
	{"define", &define_symbol, false},
	{"undef", &undef_symbol, false},
	{"include", &include_symbol, false},
	{"ifdef", &ifdef_symbol, false},
	{"ifndef", &ifndef_symbol, false},
	{"elif", &elif_symbol, false},
	{"endif", &endif_symbol, false},
	{"error", &error_symbol, false}
};

void
init_keywords()
{
	for (size_t i = 0; i < LEN(keywords); i++)
		*keywords[i].strptr = keywords[i].str;
}

static unsigned long
memhash(unsigned char *str, size_t len)
{
	unsigned long hash = 5381;
	for (size_t i = 0; i < len; i++)
		// hash * 33 + str[i]
		hash = ((hash << 5) + hash) + str[i];
	return hash;
}

// Intern a string, decreasing memory usage by making the same strings
// use the same buffer.
const char *
intern(char *str, size_t len, bool allocated, bool *o_keyword)
{
	assert(len);
	if (isalpha(str[0]) || str[0] == '_') {
		// TODO: iterating over all the keywords is not optimal.
		for (size_t i = 0; i < LEN(keywords); i++) {
			if (len == strlen(keywords[i].str)
			    && memcmp(str, keywords[i].str, len) == 0) {
				if (o_keyword)
					*o_keyword = keywords[i].keyword;
				return keywords[i].str;
			}
		}
	}

	if (o_keyword)
		*o_keyword = false;

	if (symbols.used >= symbols.cap * 3 / 4) {
		char **old_entries = symbols.entries;
		size_t old_cap = symbols.cap;

		symbols.cap = symbols.cap == 0 ? 128 : symbols.cap * 2;
		symbols.entries = emallocarray(symbols.cap, sizeof(*symbols.entries));
		for (size_t i = 0; i < symbols.cap; i++)
			symbols.entries[i] = 0;
		for (size_t i = 0; i < old_cap; i++) {
			if (!old_entries[i])
				continue;
			intern(old_entries[i], strlen(old_entries[i]), true, NULL);
		}
		free(old_entries);
	}

	size_t i = memhash((unsigned char *)str, len) % symbols.cap;
	for (;;) {
		if (!symbols.entries[i]) {
			if (allocated) {
				symbols.entries[i] = str;
			} else {
				symbols.entries[i] = bmalloc(len + 1);
				memcpy(symbols.entries[i], str, len);
				symbols.entries[i][len] = '\0';
			}
			symbols.used++;
			return symbols.entries[i];
		} else if (strncmp(str, symbols.entries[i], len) == 0) {
			if (allocated)
				free(str);
			return symbols.entries[i];
		}
		i = (i + 1) % symbols.cap;
	}
}

void *
table_get(struct table *tbl, const char *key)
{
	if (!tbl->entries)
		return 0;

	// NOTE: Technically, hashing a pointer is implementation-defined
	// behavior. However, it seems to be compiled correctly.
	size_t i = (uintptr_t)key * 13 % tbl->cap;
	for (;;) {
		if (!tbl->entries[i].key)
			return 0;
		else if (key == tbl->entries[i].key)
			return tbl->entries[i].val;
		i = (i + 1) % tbl->cap;
	}
}

void
table_add(struct table *tbl, const char *key, void *val)
{
	if (tbl->used >= tbl->cap * 3 / 4) {
		struct entry *old_entries = tbl->entries;
		size_t old_cap = tbl->cap;

		tbl->cap = tbl->cap == 0 ? 128 : tbl->cap * 2;
		tbl->entries = emallocarray(tbl->cap, sizeof(*tbl->entries));
		for (size_t i = 0; i < tbl->cap; i++)
			tbl->entries[i].key = 0;
		for (size_t i = 0; i < old_cap; i++) {
			if (!old_entries[i].key)
				continue;
			table_add(tbl, old_entries[i].key,
			    old_entries[i].val);
		}
		free(old_entries);
	}

	size_t i = (uintptr_t)key * 13 % tbl->cap;
	for (;;) {
		if (!tbl->entries[i].key) {
			tbl->entries[i].key = key;
			tbl->entries[i].val = val;
			tbl->used++;
			return;
		} else if (key == tbl->entries[i].key) {
			tbl->entries[i].val = val;
			return;
		}
		i = (i + 1) % tbl->cap;
	}
}

void *
table_remove(struct table *tbl, const char *key)
{
	size_t i = (uintptr_t)key * 13 % tbl->cap;
	for (;;) {
		if (!tbl->entries[i].key) {
			return 0;
		} else if (key == tbl->entries[i].key) {
			void *val = tbl->entries[i].val;
			tbl->entries[i].key = 0;
			tbl->entries[i].val = 0;
			return val;
		}
		i = (i + 1) % tbl->cap;
	}
}
