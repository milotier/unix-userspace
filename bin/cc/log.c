#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "../util.h"
#include "log.h"

noreturn void
error(struct pos pos, const char *fmt, ...)
{
	va_list args;

	fprintf(stderr, "%s: %s(%u): error: ", argv0, pos.file->path, pos.line);
	va_start(args, fmt);
	vfprintf(stderr, fmt, args);
	fputc('\n', stderr);
	va_end(args);

	exit(1);
}

void
warning(struct pos pos, const char *fmt, ...)
{
	va_list args;

	fprintf(stderr, "%s: %s(%u): warning: ", argv0, pos.file->path, pos.line);
	va_start(args, fmt);
	vfprintf(stderr, fmt, args);
	fputc('\n', stderr);
	va_end(args);
}
