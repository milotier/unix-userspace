#define _XOPEN_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809LL
#include <sys/stat.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "util.h"

static void
usage(void)
{
	eprintf("usage: %s [-am] [-d date_time | -t time | -r ref_file] [file...]", argv0);
}

int
main(int argc, char **argv)
{
	struct timespec times[2] = {0};
	struct tm *curtime, tm = {0};
	char *ref = NULL, *datetime = NULL, *timestr = NULL, *format;
	time_t cursec;
	int aflag = 0, create = 1, mflag = 0;
	char opt;

	argv0 = argv[0];
	atexit(flush);

	times[0].tv_nsec = UTIME_NOW;

	while ((opt = getopt(argc, argv, "acmd:r:t:")) != -1) {
		switch (opt) {
		case 'a':
			aflag = 1;
			break;
		case 'c':
			create = 0;
			break;
		case 'm':
			mflag = 1;
			break;
		case 'd':
			datetime = optarg;
			break;
		case 'r':
			ref = optarg;
			break;
		case 't':
			timestr = optarg;
			break;
		default:
			usage();
		}
        }
	argc -= optind;
	argv += optind;

	cursec = time(NULL);
 	if (cursec == -1)
 		eprintf("time:");
	curtime = localtime(&cursec);
 	if (!curtime)
 		eprintf("localtime:");
 	tm.tm_isdst = -1;

	if (!!ref + !!datetime + !!timestr > 1)
		usage();
	if (timestr) {
		size_t len = strlen(timestr);
		switch (len) {
		case 8:
			tm.tm_year = curtime->tm_year;
			format = "%m%d%H%M";
			break;
		case 10:
			format = "%y%m%d%H%M";
			break;
		case 11:
			tm.tm_year = curtime->tm_year;
			format = "%m%d%H%M.%S";
			break;
		case 12:
			format = "%Y%m%d%H%M";
			break;
		case 13:
			format = "%y%m%d%H%M.%S";
			break;
		case 15:
			format = "%Y%m%d%H%M.%S";
			break;
		default:
			eprintf("invalid time");
		}
		if (!strptime(timestr, format, &tm))
			eprintf("invalid time");
		times[0].tv_sec = mktime(&tm);
		times[0].tv_nsec = 0;
	} else if (datetime) {
		size_t len = strlen(datetime);
		char *format;
		int utc;
		switch (len) {
		case 19:
			format = "%Y-%m-%dT%H:%M:%S";
			break;
		case 20:
			/* Only UTC is supported */
			if (datetime[19] != 'Z')
				eprintf("invalid time zone");
			datetime[19] = 0;
			utc = 1;
			format = "%Y-%m-%dT%H:%M:%S";
			break;
		default:
			eprintf("invalid datetime");
		}
		if (!strptime(datetime, format, &tm))
			eprintf("invalid datetime");
		if (utc) {
			tm.tm_hour += tm.tm_gmtoff / 60;
			tm.tm_gmtoff = 0;
			tm.tm_zone = "Z";
		}
		times[0].tv_sec = mktime(&tm);
		times[0].tv_nsec = 0;
	} else {
	}

	if (!aflag && !mflag)
		aflag = mflag = 1;
	if (!ref)
		times[1] = times[0];
	if (!aflag)
		times[0].tv_nsec = UTIME_OMIT;
	if (!mflag)
		times[1].tv_nsec = UTIME_OMIT;

	for (; *argv; argv++) {
		int fd;
		if (utimensat(AT_FDCWD, *argv, times, 0) == 0)
			continue;
		if (errno != ENOENT)
			eprintf("utimensat %s:", *argv);
		if (!create)
			continue;
		fd = open(*argv, O_WRONLY | O_CREAT | O_EXCL, 0666);
		if (fd < 0)
			eprintf("open %s:", *argv);
		if (futimens(fd, times) < 0)
			eprintf("futimens %s:", *argv);
		close(fd);
	}

	return 0;
}
