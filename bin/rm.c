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

enum {
	NO_FORCE,
	FORCE,
	INTERACTIVE,
};

static int mode, recurse;
static char *dirpath;
static size_t dirlen;

static int
rm(int curdirfd, char *path)
{
	struct stat st;
	struct dirent *ent;
	DIR *newdir;
	size_t pathlen;
	int newdirfd, status;

	if (strcmp(path, ".") == 0 || strcmp(path, "..") == 0) {
		wprintf("cannot remove '%s%s'", dirpath, path);
		return 1;
	}

	if (fstatat(curdirfd, path, &st, AT_SYMLINK_NOFOLLOW) < 0) {
		if (errno == ENOENT && mode == FORCE)
			return 0;
		wprintf("%s%s:", dirpath, path);
		return 1;
	}
	if (S_ISDIR(st.st_mode)) {
		if (!recurse) {
			errno = EISDIR;
			wprintf("cannot remove %s%s:", dirpath, path);
			return 1;
		}
		if ((mode != FORCE && faccessat(curdirfd, path, W_OK, 0) < 0 && isatty(0)) ||
		    mode == INTERACTIVE) {
			fprintf(stderr, "%s: descend into %sdirectory '%s%s'? ", argv0,
			    mode == INTERACTIVE ? "" : "non-writable ", dirpath, path);
			if (!promptyesno())
				return 0;
		}

		newdirfd = openat(curdirfd, path, 0);
		if (newdirfd < 0) {
			wprintf("cannot open '%s%s':", dirpath, path);
			return 1;
		}
		newdir = fdopendir(newdirfd);
		if (!newdir) {
			wprintf("fdopendir %s%s:", dirpath, path);
			return 1;
		}
		newdirfd = dirfd(newdir);
		if (newdirfd < 0) {
			wprintf("dirfd %s%s:", dirpath, path);
			return 1;
		}

		pathlen = strlen(path);
		dirpath = erealloc(dirpath, dirlen + pathlen + 2);
		memcpy(dirpath + dirlen, path, pathlen);
		memcpy(dirpath + dirlen + pathlen, "/", 2);
		dirlen += pathlen + 1;

		errno = 0;
		for (ent = readdir(newdir); ent; ent = readdir(newdir)) {
			if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
				continue;
			if (rm(newdirfd, ent->d_name))
				status = 1;
			/* Reset errno after every rm() call, so that its errors don't leak */
			errno = 0;
		}

		dirlen -= pathlen + 1;
		dirpath[dirlen] = '\0';

		if (errno) {
			wprintf("cannot read '%s%s':", dirpath, path);
			return 1;
		}

		closedir(newdir);

		if ((mode != FORCE && faccessat(curdirfd, path, W_OK, 0) < 0 && isatty(0)) ||
		    mode == INTERACTIVE) {
			fprintf(stderr, "%s: remove %sdirectory '%s%s'? ", argv0,
			    mode == INTERACTIVE ? "" : "non-writable ", dirpath, path);
			if (!promptyesno())
				return 0;
		}
		if (unlinkat(curdirfd, path, AT_REMOVEDIR) < 0) {
			wprintf("cannot remove '%s%s':", dirpath, path);
			return 1;
		}

		return status;
	}

	if ((mode != FORCE && faccessat(curdirfd, path, W_OK, 0) < 0 && isatty(0)) ||
	    mode == INTERACTIVE) {
		fprintf(stderr, "%s: remove %sfile '%s%s'? ", argv0,
		    mode == INTERACTIVE ? "" : "non-writable ", dirpath, path);
		if (!promptyesno())
			return 0;
	}

	if (unlinkat(curdirfd, path, 0) < 0)
		wprintf("cannot remove '%s%s':", dirpath, path);

	return 0;
}

void
usage(void)
{
	eprintf("usage: %s [-fiRr] file...", argv0);
}

int
main(int argc, char **argv)
{
	int dotfd, status;
	char opt;

	argv0 = argv[0];
	atexit(flush);

	mode = NO_FORCE;
	recurse = 0;
	while ((opt = getopt(argc, argv, "fiRr")) != -1) {
		switch (opt) {
		case 'f':
			mode = FORCE;
			break;
		case 'i':
			mode = INTERACTIVE;
			break;
		case 'R':
		case 'r':
			recurse = 1;
			break;
		default:
			usage();
		}
        }
	argc -= optind;
	argv += optind;

	dotfd = open(".", O_RDONLY);
	if (dotfd < 0)
		eprintf("open .:");

	if (!*argv && mode != FORCE)
		usage();

	dirpath = emalloc(1);
	*dirpath = '\0';
	status = 0;
	for (; *argv; argv++) {
		if (rm(dotfd, *argv))
			status = 1;
	}

	return status;
}
