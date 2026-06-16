#include <sys/stat.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "util.h"

void
usage(void)
{
	eprintf("usage: %s [-p] [-m mode] directory...", argv0);
}

int
main(int argc, char **argv)
{
	char *p;
	mode_t mode, mask;
	int pflag, status;
	char opt;

	argv0 = argv[0];
	atexit(flush);

	mask = umask(0);
	/*
	 * Retrieving the umask requires modifying it,
	 * so we need to take that into account.
	 */
	mode = 0777 & ~mask;

	pflag = 0;
	while ((opt = getopt(argc, argv, "mp")) != -1) {
		switch (opt) {
		case 'm':
			/* TODO */
			break;
		case 'p':
			pflag = 1;
			break;
		default:
			usage();
		}
        }
	argc -= optind;
	argv += optind;

	if (!*argv)
		usage();

	status = 0;
	for (; *argv; argv++) {
	nextarg:
		if (pflag) {
			for (p = *argv + (**argv != '/'); *p; p++) {
				if (*p != '/')
					continue;
				*p = '\0';
				/*
				 * The intermediate directory always has write and execute
				 * permissions for the user, since that is needed to create
				 * the directories under it.
				 */
				if (mkdir(*argv, 0777 & (~mask | 300)) < 0 && errno != EEXIST) {
					wprintf("cannot create '%s':", *argv);
					status = 1;
					goto nextarg;
				}
				*p = '/';
			}
		}
		if (mkdir(*argv, mode) < 0 && (errno != EEXIST || !pflag)) {
			wprintf("cannot create '%s':", *argv);
			status = 1;
		}
	}

	return status;
}
