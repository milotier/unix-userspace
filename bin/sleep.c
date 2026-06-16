#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "util.h"

int
main(int argc, char **argv)
{
	unsigned long secs, i;

	argv0 = argv[0];
	atexit(flush);

	if (argc != 2)
		eprintf("usage: %s time", argv0);

	for (secs = 0, i = 0; i < strlen(argv[1]); i++) {
		if (!isdigit(argv[1][i]))
			eprintf("expected integer argument");
		/*
		 * In the worst-case scenario, ULONG_MAX is only 2^32 - 1 and
		 * sleeping for that amount of seconds takes around 136 years.
		 * I don't think anyone will notice the difference.
		 */
		if (secs > (ULONG_MAX - (argv[1][i] - '0')) / 10) {
			secs = ULONG_MAX;
			break;
		}
		secs = 10 * secs + (argv[1][i] - '0');
	}

	while (secs > 0)
		secs = sleep(secs);

	return 0;
}
