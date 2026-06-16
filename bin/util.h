#ifndef UTIL_H
#define UTIL_H

#include <stddef.h>
#include <stdnoreturn.h>

#define LEN(a) (sizeof(a) / sizeof(*(a)))
#define MIN(x, y) ((x) < (y) ? (x) : (y))
#define MAX(x, y) ((x) > (y) ? (x) : (y))

extern char *argv0;
extern char *optarg;
extern int opterr;
extern int optind;
extern int optopt;

void wprintf(char *fmt, ...);
noreturn void eprintf(char *fmt, ...);
void *emalloc(size_t size);
void *erealloc(void *old, size_t size);
void *emallocarray(size_t nmemb, size_t size);
void *ereallocarray(void *old, size_t nmemb, size_t size);
int promptyesno(void);
int getopt(int argc, char *const argv[], const char *optstring);
void flush(void);

#endif
