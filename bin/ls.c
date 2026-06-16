#include <ctype.h>
#include <errno.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "util.h"

enum {
	NO_HIDDEN,
	ALL,
	ALMOST_ALL
};

int
main(int argc, char **argv)
{
	char *dirname;
	DIR *dir;
	struct dirent *ent;
	int o_which = NO_HIDDEN;
	int o_dir = 0;
	char opt;

	argv0 = argv[0];
	atexit(flush);

	while ((opt = getopt(argc, argv, "aAdl")) != -1) {
		switch (opt) {
		case 'a':
			o_which = ALL;
			break;
		case 'A':
			o_which = ALMOST_ALL;
			break;
		case 'd':
			o_dir = 1;
			break;
		default:
			eprintf("usage: %s [-aAdl] [file...]", argv0);
		}
        }
	argc -= optind;
	argv += optind;

	if (argc == 0)
		dirname = ".";
	else
		dirname = argv[0];

	dir = opendir(dirname);
	if (dir == NULL)
		eprintf("%s:", dirname);
	if (o_dir) {
		puts(dirname);
		return 0;
	}

	errno = 0;
	while ((ent = readdir(dir)) != NULL)
		if (o_which == ALL || (o_which == ALMOST_ALL && strcmp(ent->d_name, ".") != 0 && strcmp(ent->d_name, "..") != 0) || ent->d_name[0] != '.')
			puts(ent->d_name);
	if (errno != 0)
		eprintf("%s:", dirname);

	return 0;
}
