#ifndef _STDLIB_H
#define _STDLIB_H

#include <stddef.h>

#define EXIT_FAILURE 1
#define EXIT_SUCCESS 0
#define RAND_MAX 2147483647

#ifdef __cplusplus
extern "C" {
#endif

void abort(void);
void exit(int status);
int atexit(void (*function)(void));
char *getenv(const char *name);
int setenv(const char *name, const char *value, int overwrite);
int unsetenv(const char *name);
int system(const char *command);

long long strtonum(const char *nptr, long long minval, long long maxval, const char **errstr);

int abs(int n);
long labs(long n);
long long llabs(long long n);

int rand(void);
void srand(unsigned int seed);

void *malloc(size_t size);
void *calloc(size_t nmemb, size_t size);
void *realloc(void *ptr, size_t size);
void *mallocarray(size_t nmemb, size_t size);
void *reallocarray(void *ptr, size_t nmemb, size_t size);
void free(void *ptr);

#ifdef __cplusplus
}
#endif

#endif
