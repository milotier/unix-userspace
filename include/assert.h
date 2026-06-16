#ifndef _ASSERT_H
#define _ASSERT_H

#ifdef __cplusplus
extern "C" {
#endif

void __assert_fail(const char *__expr, const char *__file, unsigned long long __line);

#ifdef __cplusplus
}
#endif

#define static_assert _Static_assert

#ifdef NDEBUG
#define assert(x) ((void)0)
#else
#define assert(x) ((x) ? ((void)0) : __assert_fail(#x, __FILE__, __LINE__))
#endif

#endif
