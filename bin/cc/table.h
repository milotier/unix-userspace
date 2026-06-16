#ifndef TABLE_H
#define TABLE_H

#include <stdbool.h>

struct entry {
	const char *key;
	void *val;
};

struct table {
	struct entry *entries;
	size_t used, cap;
};

// Strings that represent (preprocessor) keywords.
extern const char *if_symbol;
extern const char *else_symbol;
extern const char *while_symbol;
extern const char *for_symbol;
extern const char *switch_symbol;
extern const char *case_symbol;
extern const char *break_symbol;
extern const char *continue_symbol;
extern const char *return_symbol;
extern const char *enum_symbol;
extern const char *struct_symbol;
extern const char *union_symbol;
extern const char *void_symbol;
extern const char *char_symbol;
extern const char *short_symbol;
extern const char *int_symbol;
extern const char *long_symbol;
extern const char *float_symbol;
extern const char *double_symbol;
extern const char *bool_symbol;
extern const char *unsigned_symbol;
extern const char *signed_symbol;
extern const char *const_symbol;
extern const char *restrict_symbol;
extern const char *volatile_symbol;
extern const char *typedef_symbol;
extern const char *extern_symbol;
extern const char *static_symbol;
extern const char *inline_symbol;
extern const char *auto_symbol;
extern const char *register_symbol;
extern const char *alignas_symbol;
extern const char *alignof_symbol;
extern const char *sizeof_symbol;
extern const char *noreturn_symbol;
extern const char *generic_symbol;
extern const char *staticassert_symbol;
extern const char *__line___symbol;
extern const char *__file___symbol;
extern const char *defined_symbol;
extern const char *error_symbol;
extern const char *define_symbol;
extern const char *undef_symbol;
extern const char *include_symbol;
extern const char *ifdef_symbol;
extern const char *ifndef_symbol;
extern const char *elif_symbol;
extern const char *endif_symbol;

void init_keywords();

// Intern a string, decreasing memory usage by making the same strings
// use the same buffer.
const char *intern(char *str, size_t len, bool allocated, bool *okeyword);

void *table_get(struct table *tbl, const char *key);
void table_add(struct table *tbl, const char *key, void *val);
void *table_remove(struct table *tbl, const char *key);

#endif
