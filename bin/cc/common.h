#ifndef COMMON_H
#define COMMON_H

struct file {
	const char *path;
	char *src;
	size_t size;
};

struct pos {
	struct file *file;
	unsigned int line; // May be influenced by #line directives.
	size_t idx;
};

#endif
