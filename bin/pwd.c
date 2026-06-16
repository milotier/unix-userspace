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
	char *pwd;
	size_t size;
	int pflag;
	char opt;

	argv0 = argv[0];
	atexit(flush);

	pflag = 0;
	while ((opt = getopt(argc, argv, "LP")) != -1) {
		switch (opt) {
		case 'L':
			pflag = 0;
			break;
		case 'P':
			pflag = 1;
			break;
		default:
			eprintf("usage: %s [-LP]", argv0);
		}
	}
	argc -= optind;
	argv += optind;

	if (argc > 1)
		eprintf("too many arguments");

	pwd = getenv("PWD");
	if (pflag || !pwd || *pwd != '/') {
		size = 128;
		pwd = NULL;
		for (;;) {
			pwd = erealloc(pwd, size);
			if (!getcwd(pwd, size)) {
				if (errno != ERANGE)
					eprintf("getcwd:");
			} else {
				break;
			}
			size *= 2;
		}
	}

	puts(pwd);

	return 0;
}
