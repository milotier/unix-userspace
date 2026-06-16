#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "util.h"

int
main(int argc, char **argv)
{
	int nl, i;

	atexit(flush);

	nl = 1;
	i = 1;
	if (argv[1] && strcmp(argv[1], "-n") == 0) {
		nl = 0;
		i++;
	}

	for (; i < argc; i++) {
		printf("%s", argv[i]);
		if (i < argc - 1)
			putchar(' ');
	}
	if (nl)
		putchar('\n');

	return 0;
}
