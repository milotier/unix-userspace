#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "util.h"

void
writefile(int fd, char *filename)
{
	static char buf[4096];
	ssize_t nread, nwritten, result;

	for (;;) {
		nread = read(fd, buf, 4096);
		if (nread == -1) {
			wprintf("%s:", filename);
			break;
		}
		if (nread == 0)
			break;
		nwritten = 0;
		while (nwritten < nread) {
			result = write(1, buf + nwritten, nread - nwritten);
			if (result == -1)
				eprintf("%s:", filename);
			nwritten += result;
		}
	}
}

int
main(int argc, char **argv)
{
	int i, fd;
	char opt;

	argv0 = argv[0];
	atexit(flush);

	if (argc == 1) {
		writefile(0, "-");
		return 0;
	}

	while ((opt = getopt(argc, argv, "u")) != -1) {
		switch (opt) {
		default:
			eprintf("usage: %s [file...]", argv0);
			break;
		}
	}
	argc -= optind;
	argv += optind;

	for (i = 0; i < argc; i++) {
		if (strcmp(argv[i], "-") == 0) {
			fd = 0;
		} else {
			fd = open(argv[i], O_RDONLY);
			if (fd == -1) {
				wprintf("%s:", argv[i]);
				continue;
			}
		}
		writefile(fd, argv[i]);
	}

	return 0;
}
