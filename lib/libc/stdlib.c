#include <sys/mman.h>
#include <sys/queue.h>
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SLAB_BUFFER_SIZE (64 * 1024)

struct slab {
	SLIST_ENTRY(slab) freelist;
};

struct slablist {
	SLIST_HEAD(, slab) slabs;
	void *data;
	size_t size, used;
};

static unsigned int randval = 1;

static struct slablist slab16;
static struct slablist slab32;
static struct slablist slab64;
static struct slablist slab256;
static struct slablist slab1024;
static struct slablist slab2048;

int
abs(int n)
{
	return n < 0 ? -n : n;
}

long
labs(long n)
{
	return n < 0 ? -n : n;
}

long long
llabs(long long n)
{
	return n < 0 ? -n : n;
}

long long
strtonum(const char *nptr, long long minval, long long maxval,
    const char **errstr)
{
	long long value = 0;
	long long sign = 1;

	if (!nptr || minval > maxval)
		goto invalid;

	while (isspace(*nptr))
		nptr++;
	if (*nptr == '+' || *nptr == '-') {
		if (*nptr == '-')
			sign = -1;
	 	nptr++;
	}

	if (!isdigit(*nptr))
		goto invalid;
	value = (*nptr++ - '0') * sign;
	if (value < minval)
		goto toosmall;
	if (value > maxval)
		goto toolarge;

	while (isdigit(*nptr)) {
		int digit = *nptr++ - '0';
		if (sign == 1) {
			if (value < (minval + digit) / 10)
				goto toosmall;
			if (value > (maxval - digit) / 10)
				goto toolarge;
		} else {
			if (value < (minval - digit) / 10)
				goto toosmall;
			if (value > (maxval + digit) / 10)
				goto toolarge;
		}
		value = value * 10 + sign * digit;
	}

	/*
	 * There were still non-digit characters
	 * left in the string.
	 */
	if (*nptr)
		goto invalid;

	if (errstr)
		*errstr = NULL;
	return value;

toosmall:
	if (errstr)
		*errstr = "too small";
	errno = ERANGE;
	return 0;
toolarge:
	if (errstr)
		*errstr = "too large";
	errno = ERANGE;
	return 0;
invalid:
	if (errstr)
		*errstr = "invalid";
	errno = EINVAL;
	return 0;
}

int
rand(void)
{
	/* Use the 32-bit xorshift algorithm */
	randval ^= randval << 13;
	randval ^= randval >> 17;
	randval ^= randval << 5;
	return (int)(randval & RAND_MAX);
}

void
srand(unsigned int seed)
{
	randval = seed;
}

/*
 * This (dumb) malloc implementation does not support multithreading.
 * Luckily, we don't use multithreading anywhere right now.
 */
void *
slaballoc(struct slablist *list, size_t slabsize)
{
	void *ptr;

	if (!list->data) {
		list->data = mmap(NULL, SLAB_BUFFER_SIZE, PROT_READ |
		    PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
		if (list->data == MAP_FAILED) {
			list->data = NULL;
			return NULL;
		}
		list->size = SLAB_BUFFER_SIZE / slabsize;
	}

	if (list->used < list->size)
		return (char *)list->data + list->used++ * slabsize;

	if (SLIST_EMPTY(&list->slabs))
		return NULL;
	ptr = SLIST_FIRST(&list->slabs);
	SLIST_REMOVE_HEAD(&list->slabs, freelist);
	return ptr;
}

/*
 * Checks whether ptr is in the slab and if the new size still fits.
 * If ptr is in the slab it also sets *oldsize to slabsize.
 */
int
slabrealloc(struct slablist *list, size_t slabsize, void *ptr, size_t size, size_t *oldsize)
{
	/*
	 * Technically undefined behavior.
	 * TODO: figure out what to do about this.
	 */
	if (ptr < list->data || (char *)ptr >
	    (char *)list->data + list->size * slabsize)
		return 0;
	*oldsize = slabsize;
	return size <= slabsize;
}

int
slabfree(struct slablist *list, size_t slabsize, void *ptr)
{
	/* Again, technically undefined */
	if (ptr < list->data || (char *)ptr >
	    (char *)list->data + list->size * slabsize)
		return 0;
	/* TODO: check whether the pointer is correctly aligned */
	SLIST_INSERT_HEAD(&list->slabs, (struct slab *)ptr, freelist);
	return 1;
}

void *
malloc(size_t size)
{
	void *ptr;

        if (!size)
            return NULL;

	if (size <= 16 && (ptr = slaballoc(&slab16, 16)))
		return ptr;
	if (size <= 32 && (ptr = slaballoc(&slab32, 32)))
		return ptr;
	if (size <= 64 && (ptr = slaballoc(&slab64, 64)))
		return ptr;
	if (size <= 256 && (ptr = slaballoc(&slab256, 256)))
		return ptr;
	if (size <= 1024 && (ptr = slaballoc(&slab1024, 1024)))
		return ptr;
	if (size <= 2048 && (ptr = slaballoc(&slab2048, 2048)))
		return ptr;

	/* TODO: handle overflow here */
	size = ((16 + size) + 4095) / 4096 * 4096;
	ptr = mmap(NULL, size, PROT_READ | PROT_WRITE,
	    MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
	if (ptr == MAP_FAILED) {
		errno = ENOMEM;
		return NULL;
	}
	*(size_t *)ptr = size;
	return ptr + 16;
}

void *
calloc(size_t nmemb, size_t size) {
	void *ptr;

	if (nmemb && size > SIZE_MAX / nmemb) {
		errno = ENOMEM;
		return NULL;
	}

	ptr = malloc(nmemb * size);
	/* TODO: if ptr was allocated with mmap, we don't need to clear it */
	memset(ptr, 0, nmemb * size);
	return ptr;
}

void *
realloc(void *ptr, size_t size)
{
	void *new;
	size_t oldsize;

	if (!ptr)
		return malloc(size);

	oldsize = 0;
	if (slabrealloc(&slab16, 16, ptr, size, &oldsize))
		return ptr;
	if (slabrealloc(&slab32, 32, ptr, size, &oldsize))
		return ptr;
	if (slabrealloc(&slab64, 64, ptr, size, &oldsize))
		return ptr;
	if (slabrealloc(&slab256, 256, ptr, size, &oldsize))
		return ptr;
	if (slabrealloc(&slab1024, 1024, ptr, size, &oldsize))
		return ptr;
	if (slabrealloc(&slab2048, 2048, ptr, size, &oldsize))
		return ptr;

	if (!oldsize)
		oldsize = *(size_t *)(ptr - 16) - 16;
	if (size < oldsize)
		return ptr;

	new = malloc(size);
	if (!new) {
		errno = ENOMEM;
		return NULL;
	}
	/* TODO: only copy the actual (non-rounded) allocation size */
	memcpy(new, ptr, oldsize);
	free(ptr);
	return new;
}

void *
mallocarray(size_t nmemb, size_t size)
{
	if (nmemb && size > SIZE_MAX / nmemb) {
		errno = ENOMEM;
		return NULL;
	}

	return malloc(nmemb * size);
}

void *
reallocarray(void *ptr, size_t nmemb, size_t size)
{
	if (nmemb && size > SIZE_MAX / nmemb) {
		errno = ENOMEM;
		return NULL;
	}

	return realloc(ptr, nmemb * size);
}

void
free(void *ptr)
{
	size_t size;

	if (!ptr)
		return;

	if (slabfree(&slab16, 16, ptr))
		return;
	if (slabfree(&slab32, 32, ptr))
		return;
	if (slabfree(&slab64, 64, ptr))
		return;
	if (slabfree(&slab256, 256, ptr))
		return;
	if (slabfree(&slab1024, 1024, ptr))
		return;
	if (slabfree(&slab2048, 2048, ptr))
		return;

	/* TODO: store freed pages on a freelist */
	size = *(size_t *)(ptr - 16);
	munmap(ptr, size);
}
