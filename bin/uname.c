#include <sys/utsname.h>
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "util.h"

static void
usage(void)
{
	eprintf("usage: %s [-amnrsv]", argv0);
}

int
main(int argc, char **argv)
{
	struct utsname name;
	int o_m = 0, o_n = 0, o_r = 0, o_s = 0, o_v = 0;
	int first = 1;
	char opt;

	argv0 = argv[0];
	atexit(flush);

	while ((opt = getopt(argc, argv, "amnrsv")) != -1) {
		switch (opt) {
		case 'a':
			o_m = o_n = o_r = o_s = o_v = 1;
			break;
		case 'm':
			o_m = 1;
			break;
		case 'n':
			o_n = 1;
			break;
		case 'r':
			o_r = 1;
			break;
		case 's':
			o_s = 1;
			break;
		case 'v':
			o_v = 1;
			break;
		default:
			usage();
		}
	}
	argc -= optind;
	argv += optind;
	if (!o_n && !o_r && !o_v && !o_m)
		o_s = 1;
	if (argc)
		usage();

	if (uname(&name) == -1)
		eprintf("uname:");

	if (o_s) {
		if (!first)
			putchar(' ');
		fputs(name.sysname, stdout);
		first = 0;
	}
	if (o_n) {
		if (!first)
			putchar(' ');
		fputs(name.nodename, stdout);
		first = 0;
	}
	if (o_r) {
		if (!first)
			putchar(' ');
		fputs(name.release, stdout);
		first = 0;
	}
	if (o_m) {
		if (!first)
			putchar(' ');
		fputs(name.machine, stdout);
	}
	putchar('\n');

	return 0;
}
