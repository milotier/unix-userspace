#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char *argv0;

void
wprintf(char *fmt, ...)
{
	va_list args;

	fprintf(stderr, "%s: ", argv0);
	va_start(args, fmt);
	vfprintf(stderr, fmt, args);
	va_end(args);

	if (strlen(fmt) > 0 && fmt[strlen(fmt) - 1] == ':') {
		fputc(' ', stderr);
		perror(NULL);
	} else {
		fputc('\n', stderr);
	}
}

void
eprintf(char *fmt, ...)
{
	va_list args;

	fprintf(stderr, "%s: ", argv0);
	va_start(args, fmt);
	vfprintf(stderr, fmt, args);
	va_end(args);

	if (strlen(fmt) > 0 && fmt[strlen(fmt) - 1] == ':') {
		fputc(' ', stderr);
		perror(NULL);
	} else {
		fputc('\n', stderr);
	}

	exit(1);
}

void *
emalloc(size_t size)
{
	void *ptr = malloc(size);
	if (size && !ptr)
		eprintf("malloc:");
	return ptr;
}

void *
erealloc(void *old, size_t size)
{
	void *ptr = realloc(old, size);
	if (size && !ptr)
		eprintf("realloc:");
	return ptr;
}

void *
emallocarray(size_t nmemb, size_t size)
{
	void *ptr = mallocarray(nmemb, size);
	if (nmemb && size && !ptr)
		eprintf("mallocarray(%zu, %zu):", nmemb, size);
	return ptr;
}

void *
ereallocarray(void *old, size_t nmemb, size_t size)
{
	void *ptr = reallocarray(old, nmemb, size);
	if (nmemb && size && !ptr)
		eprintf("reallocarray:");
	return ptr;
}

int
promptyesno(void)
{
	char *line = NULL, *s;
	size_t len;
	ssize_t read = getline(&line, &len, stdin);
	if (read <= 0 || !len)
		return 0;

	for (s = line; *s; s++)
		*s = tolower(*s);
	return strcmp(line, "y\n") == 0 || strcmp(line, "yes\n") == 0;
}

#if 0
char *optarg;
int opterr = 1;
int optind = 1;
int optopt = 0;
static int argind = 1;

int
getopt(int argc, char *const argv[], const char *optstring)
{
	char *arg;
	char *ptr;
	char opt;

	/*
	 * Argc is technically not required, but it is
	 * part of the POSIX function prototype.
	 */
	(void)argc;

	arg = argv[optind];
	if (arg == NULL || arg[0] != '-' || strcmp(arg, "-") == 0)
		return -1;
	if (strcmp(arg, "--") == 0) {
		optind++;
		return -1;
	}
	opt = arg[argind];
	ptr = strchr(optstring, opt);
	if (isalnum(opt) && ptr != NULL) {
		argind++;
		if (ptr[1] == ':') {
			if (arg[argind] == '\0') {
				if (argv[optind + 1] == NULL) {
					if (opterr || optstring[0] != ':')
						fprintf(stderr, "%s: option '%c' requires an argument\n", argv[0], opt);
					optopt = opt;
					return optstring[0] == ':' ? ':' : '?';
				}
				optarg = argv[optind + 1];
				optind += 2;
				argind = 1;
			} else {
				optarg = arg + argind;
				optind++;
				argind = 1;
			}
		}
		if (arg[argind] == '\0') {
			optind++;
			argind = 1;
		}
		return opt;
	} else {
		if (opterr || optstring[0] != ':')
			fprintf(stderr, "%s: invalid option '%c'\n", argv[0], opt);
		optopt = opt;
		return '?';
	}
}
#endif

void
flush(void)
{
	fflush(stdout);
	if (ferror(stdout)) {
		wprintf("fflush(stdout):");
		_Exit(1);
	}
	if (fclose(stdout) == EOF) {
		wprintf("fclose(stdout):");
		_Exit(1);
	}
	fflush(stderr);
	if (ferror(stderr)) {
		wprintf("fflush(stderr):");
		_Exit(1);
	}
	if (fclose(stderr) == EOF) {
		wprintf("fclose(stderr):");
		_Exit(1);
	}
}
