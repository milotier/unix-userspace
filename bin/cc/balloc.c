#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "../util.h"
#include "balloc.h"

#define BUMP_BLOCK_SIZE (4 * 1024 * 1024)
static struct {
	unsigned char *block;
	void *prevalloc;
	size_t used;
} balloc;

void *
bmalloc(size_t size)
{
	// TODO: maybe allocate a bigger block and reuse that?
	if (size > BUMP_BLOCK_SIZE)
		return emalloc(size);

	if (!balloc.block || balloc.used + size >= BUMP_BLOCK_SIZE) {
		balloc.used = 0;
		// Blatantly leak the previous block,
		// it will be in use forever anyway.
		balloc.block = emalloc(BUMP_BLOCK_SIZE);
	}

	void *ret = balloc.block + balloc.used;
	balloc.used = (balloc.used + size + 15) / 16 * 16;
	balloc.prevalloc = ret;

	return ret;
}

void *
bmallocarray(size_t nmemb, size_t size)
{
	assert(nmemb <= SIZE_MAX / size);
	return bmalloc(nmemb * size);
}

void *
bresize(void *ptr, size_t size)
{
	if (ptr) {
		assert(ptr == balloc.prevalloc);
		balloc.used = (char *)ptr - (char *)balloc.block;
	}
	return bmalloc(size);
}

void *
bresizearray(void *ptr, size_t nmemb, size_t size)
{
	assert(nmemb <= SIZE_MAX / size);
	return bresize(ptr, nmemb * size);
}
