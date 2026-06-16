#include <sys/queue.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "util.h"

struct arg {
	STAILQ_ENTRY(arg) entry;
	char *str;
};

struct redir {
	STAILQ_ENTRY(redir) entry;
	int fd;
	char *path;
};

struct cmd {
	STAILQ_HEAD(, arg) args;
	STAILQ_HEAD(, redir) redirs;
};

struct pipe {
	struct node *left;
	struct node *right;
};

enum {
	NODE_CMD,
	MODE_PIPE,
};

struct node {
	int type;
	union {
		struct cmd cmd;
		struct pipe pipe;
	} n;
};

void *tmpdata;
size_t tmpsize, tmpused;

void *
tmpalloc(size_t size)
{
	void *ret;

	tmpused = (tmpused + 15) / 16 * 16;
	if (tmpused + size > tmpsize) {
		errno = ENOMEM;
		eprintf("tmpalloc:");
	}

	ret = (char *)tmpdata + tmpused;
	tmpused += size;
	return ret;
}

/* This assumes that ptr points the last object allocated with tmpalloc */
void *
tmpresize(void *ptr, size_t newsize)
{
	size_t size;

	if (!ptr)
		return tmpalloc(newsize);

	size = (char *)ptr - (char *)tmpdata;
	if (newsize < size)
		tmpused -= newsize - size;
	else
		tmpused += newsize - size;

	return ptr;
}

int
exitcmd(int argc, char **argv)
{
	long long code;

	if (argc > 2) {
		wprintf("exit: too many arguments");
		exit(1);
	}

	code = 0;
	if (argv[1]) {
		const char *errstr;
		code = strtonum(argv[1], LLONG_MIN, LLONG_MAX, &errstr);
		if (errstr) {
			wprintf("exit: invalid exit code");
			exit(1);
		}
	}

	exit(code);
}

void
cdusage(void)
{
	wprintf("cd: usage: cd [-LP] [directory]");
}

int
cdcmd(int argc, char **argv)
{
	struct stat st;
	char *dir, *newpwd, *canonpwd, *curseg, *saveptr, *pwd;
	size_t dirlen, seglen, pwdlen, canonpwdlen;
	int pflag;
	char opt;

	pflag = 0;
	optind = 1;
	while ((opt = getopt(argc, argv, "LP")) != -1) {
		switch (opt) {
		case 'L':
			pflag = 0;
			break;
		case 'P':
			pflag = 1;
			break;
		default:
			cdusage();
			return 1;
		}
	}
	argc -= optind;
	argv += optind;

	/* TODO: implement 'cd -' and CDPATH */
	if (argv[0]) {
		if (argv[1])
			cdusage();
		dir = argv[0];
	} else {
		dir = getenv("HOME");
		if (!dir) {
			wprintf("cd: HOME not set");
			return 1;
		}
	}

	if (*dir == '/') {
		pwdlen = strlen(dir);
		newpwd = tmpalloc(pwdlen + 1);
		memcpy(newpwd, dir, pwdlen + 1);
	} else {
		pwd = getenv("PWD");
		if (!pwd || *pwd != '/') {
			pwdlen = 1;
			newpwd = tmpalloc(2);
			memcpy(newpwd, "/", pwdlen + 1);
		} else {
			pwdlen = strlen(pwd);
			newpwd = tmpalloc(pwdlen + 1);
			memcpy(newpwd, pwd, pwdlen + 1);
		}
		dirlen = strlen(dir);
		newpwd = tmpresize(newpwd, pwdlen + 1 + dirlen + 1);
		newpwd[pwdlen] = '/';
		memcpy(newpwd + pwdlen + 1, dir, dirlen + 1);
		pwdlen += 1 + dirlen;
	}

	if (pflag) {
		canonpwdlen = pwdlen;
		canonpwd = newpwd;
	} else {
		canonpwdlen = 0;
		canonpwd = tmpalloc(pwdlen + 1);

		/* Saveptr is required to be NULL in some implementations */
		saveptr = NULL;
		curseg = strtok_r(newpwd, "/", &saveptr);
		while (curseg) {
			seglen = strlen(curseg);
			if (seglen == 2 && strncmp(curseg, "..", seglen) == 0) {
				while (canonpwdlen > 1 && canonpwd[canonpwdlen - 1] != '/')
					canonpwdlen--;
				while (canonpwdlen > 1 && canonpwd[canonpwdlen - 1] != '/')
					canonpwdlen--;
				if (canonpwdlen > 1)
					canonpwdlen--;
			} else if (seglen && (seglen != 1 || strncmp(curseg, ".", seglen) != 0)) {
				canonpwd[canonpwdlen++] = '/';
				memcpy(canonpwd + canonpwdlen, curseg, seglen);
				canonpwdlen += seglen;
			}

			canonpwd[canonpwdlen] = '\0';
			if (stat(canonpwd, &st) < 0) {
				wprintf("cd %s:", dir);
				return 1;
			}
			if (!S_ISDIR(st.st_mode)) {
				errno = ENOTDIR;
				wprintf("cd %s:", dir);
				return 1;
			}

			curseg = strtok_r(NULL, "/", &saveptr);
		}
		if (canonpwdlen == 0)
			canonpwd[canonpwdlen++] = '/';
		canonpwd[canonpwdlen] = '\0';
	}

	if (chdir(dir) < 0) {
		wprintf("cd %s:", dir);
		return 1;
	}

	if (pflag) {
		/*
		 * The easiest way to get the physical working directory
		 * is to just call getcwd.
		 */
		for (;;) {
			canonpwdlen *= 2;
			canonpwd = tmpresize(canonpwd, canonpwdlen);
			if (!getcwd(canonpwd, canonpwdlen)) {
				if (errno != ERANGE) {
					wprintf("cd: getcwd:");
					return 1;
				}
			} else {
				break;
			}
		}
	}
	if (setenv("PWD", canonpwd, 1) < 0) {
		wprintf("cd: setenv PWD:");
		return 1;
	}

	return 0;

}

struct {
	char *name;
	int (*func)(int, char **);
} builtins[] = {
	{"exit", exitcmd},
	{"cd", cdcmd},
};

int
main(int argc, char **argv)
{
	struct stat pwdstat, cwdstat;
	/*
	 * 'line' is never freed, because it's used for the
	 * lifetime of the whole program.
	 */
	char *line, *pwd;
	ssize_t linelen;
	size_t linesize;
	int exitstatus;

	(void)argc;

	exitstatus = 0;
	argv0 = argv[0];
	line = NULL;
	linesize = 0;

	tmpused = 0;
	tmpsize = 1024 * 1024;
	tmpdata = emalloc(tmpsize);

	signal(SIGINT, SIG_IGN);

	pwd = getenv("PWD");
	if (!pwd || *pwd != '/' || stat(pwd, &pwdstat) < 0 ||
	    stat(".", &cwdstat) < 0 || pwdstat.st_dev != cwdstat.st_dev ||
	    pwdstat.st_ino != cwdstat.st_ino) {
		size_t size = 128;
		pwd = NULL;
		for (;;) {
			pwd = tmpresize(pwd, size);
			if (!getcwd(pwd, size)) {
				if (errno != ERANGE)
					eprintf("getcwd:");
			} else {
				break;
			}
			size *= 2;
		}
		if (setenv("PWD", pwd, 1) < 0)
			wprintf("cd: setenv PWD:");
	}

	for (;;) {
		struct cmd *cmd;
		struct arg *arg;
		struct redir *redir;
		char *p, **argstrs;
		size_t i, nargs;
		int wasbuiltin;

		tmpused = 0;

		fputs("$ ", stdout);

		/*
		 * Errno not being set means end-of-file, so we need to
		 * make sure errno is 0 before calling getline.
		 */
		errno = 0;
		linelen = getline(&line, &linesize, stdin);
		if (linelen < 0) {
			if (!errno) {
				putchar('\n');
				return 0;
			}
			wprintf("failed to read input line:");
			continue;
		}
		/* Remove the trailing newline */
		line[--linelen] = '\0';

		cmd = tmpalloc(sizeof(*cmd));
		STAILQ_INIT(&cmd->args);
		STAILQ_INIT(&cmd->redirs);
		nargs = 0;
		p = line;
		for (;;) {
			while (isspace(*p))
				p++;
			if (!*p)
				break;

			if (*p == '>' || (isdigit(*p) && p[1] == '>')) {
				char *path;
				size_t pathlen;
				int fd = 1;

				if (isdigit(*p)) {
					fd = *p - '0';
					p++;
				}
				p++;
				while (isspace(*p))
					p++;
				if (!*p) {
					wprintf("redirection without filename");
					break;
				}

				path = p;

				while (*p && !isspace(*p))
					p++;

				redir = tmpalloc(sizeof(*redir));
				redir->fd = fd;
				pathlen = p - path;
				redir->path = tmpalloc(pathlen + 1);
				memcpy(redir->path, path, pathlen);
				redir->path[pathlen] = '\0';
				STAILQ_INSERT_TAIL(&cmd->redirs, redir, entry);
			} else {
				size_t arglen = 0;

				arg = tmpalloc(sizeof(*arg));
				arg->str = NULL;

				while (*p && !isspace(*p)) {
					if (*p == '\'') {
						p++;
						while (*p && *p != '\'') {
							arg->str = tmpresize(arg->str, arglen + 2);
							arg->str[arglen++] = *p++;
						}
						p++;
					} else {
						arg->str = tmpresize(arg->str, arglen + 2);
						arg->str[arglen++] = *p++;
					}
				}
				arg->str[arglen] = '\0';

				STAILQ_INSERT_TAIL(&cmd->args, arg, entry);
				nargs++;
			}
		}
		if (STAILQ_EMPTY(&cmd->args))
			continue;

		argstrs = tmpalloc((nargs + 1) * sizeof(*argstrs));
		i = 0;
		STAILQ_FOREACH(arg, &cmd->args, entry)
			argstrs[i++] = arg->str;
		argstrs[nargs] = NULL;

		wasbuiltin = 0;
		for (i = 0; i < LEN(builtins); i++) {
			int *savedfds = NULL;
			size_t nsavedfds = 0, j;

			if (strcmp(argstrs[0], builtins[i].name) != 0)
				continue;

			STAILQ_FOREACH(redir, &cmd->redirs, entry) {
				int fd = open(redir->path, O_RDWR | O_TRUNC | O_CREAT, 0644);
				if (fd < 0)
					eprintf("failed to open '%s':", redir->path);
				savedfds = tmpresize(savedfds, (nsavedfds + 2) * sizeof(*savedfds));
				savedfds[nsavedfds++] = redir->fd;
				savedfds[nsavedfds++] = dup(redir->fd);
				if (savedfds[nsavedfds - 1] < 0)
					eprintf("dup:");
				if (dup2(fd, redir->fd) < 0)
					eprintf("dup2:");
				close(fd);
			}

			exitstatus = builtins[i].func(nargs, argstrs);

			for (j = 0; j < nsavedfds;) {
				int saved = savedfds[j++];
				int cur = savedfds[j++];
				if (dup2(cur, saved) < 0)
					eprintf("dup2:");
				close(cur);
			}

			wasbuiltin = 1;
			break;
		}

		if (!wasbuiltin) {
			pid_t pid = fork();
			if (pid < 0) {
				wprintf("fork:");
			} else if (pid == 0) {
				STAILQ_FOREACH(redir, &cmd->redirs, entry) {
					int fd = open(redir->path, O_RDWR | O_TRUNC | O_CREAT, 0644);
					if (fd < 0)
						eprintf("failed to open '%s':", redir->path);
					if (dup2(fd, redir->fd) < 0)
						eprintf("dup2:");
					close(fd);
				}
                                signal(SIGINT, SIG_DFL); /* Do not ignore SIGINT */
				execvp(argstrs[0], argstrs);
				/* If execvp returns, something has gone wrong */
				wprintf("%s:", argstrs[0]);
				exit(1);
			} else {
				int status;
				do {
					if (waitpid(pid, &status, 0) < 0) {
						wprintf("waitpid:");
						break;
					}
				} while (!WIFEXITED(status) && !WIFSIGNALED(status));
				exitstatus = WEXITSTATUS(status);
			}
		}
	}

	return 0;
}
