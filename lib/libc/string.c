#include <stddef.h>
#include <string.h>

void *
memcpy(void *restrict dest, const void *restrict src, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++)
		((unsigned char *)dest)[i] = ((unsigned char *)src)[i];
	return dest;
}

void *
memmove(void *dest, const void *src, size_t n)
{
	size_t i;
	/*
	 * This might not be defined behavior, but gcc still seems to generate
	 * correct code, even with -O3 enabled. Maybe it is better to convert to
	 * uintptr_t first?
	 */
	if (src > dest) {
		for (i = 0; i < n; i++)
			((unsigned char *)dest)[i] = ((unsigned char *)src)[i];
	} else if (src < dest) {
		for (i = n - 1;; i--) {
			((unsigned char *)dest)[i] = ((unsigned char *)src)[i];
			if (!i)
				break;
		}
	}
	return dest;
}

void *
memset(void *s, int c, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++)
		((unsigned char *)s)[i] = (unsigned char)c;
	return s;
}

char *
strcpy(char *restrict dest, const char *restrict src)
{
	char *p = dest;
	while (*src)
		*p++ = *src++;
	*p++ = *src++;
	return dest;
}

char *
strncpy(char *restrict dest, const char *restrict src, size_t n)
{
	size_t i;
	for (i = 0; i < n && src[i]; i++)
		dest[i] = src[i];
	for (; i < n; i++)
		dest[i] = '\0';
	return dest;
}

size_t
strlcpy(char *restrict dest, const char *restrict src, size_t n)
{
	size_t i;
	for (i = 0; i < n && src[i]; i++)
		dest[i] = src[i];
	dest[i - (i == n)] = '\0';
	while (src[i])
		i++;
	return i;
}

char *
strcat(char *restrict dest, const char *restrict src)
{
	size_t len = strlen(dest);
	size_t i;
	for (i = len; src[i]; i++)
		dest[i] = src[i];
	dest[i] = '\0';
	return dest;
}

char *
strncat(char *restrict dest, const char *restrict src, size_t n)
{
	size_t len = strlen(dest);
	size_t i;
	for (i = 0; i < n && src[i]; i++)
		dest[len + i] = src[i];
	dest[len + i] = '\0';
	return dest;
}

size_t
strlcat(char *restrict dest, const char *restrict src, size_t n)
{
	size_t len, i;

	for (len = 0; dest[len]; len++) {
		if (len == n)
			return n;
	}
	for (i = len; i < n && src[i - len]; i++)
		dest[i] = src[i - len];
	dest[i - (i == n)] = '\0';
	while (src[i - len])
		i++;

	return i;
}

void *
memchr(const void *s, int c, size_t n)
{
	size_t i;
	for (i = 0; i < n && *(unsigned char *)s != (unsigned char)c; i++)
		s++;
	if (*(unsigned char *)s == (unsigned char)c)
		return (void *)s;
	return NULL;
}

char *
strchr(const char *s, int c)
{
	while (*s && *s != c)
		s++;
	if (*s == c)
		return (char *)s;
	return NULL;
}

int
memcmp(const void *s1, const void *s2, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++) {
		if (((unsigned char *)s1)[i] > ((unsigned char *)s2)[i])
			return 1;
		if (((unsigned char *)s1)[i] < ((unsigned char *)s2)[i])
			return -1;
	}
	return 0;
}

size_t
strlen(const char *s)
{
	size_t len = 0;
	while (*s++)
		len++;
	return len;
}

int
strcmp(const char *s1, const char *s2)
{
	for (; *s1 && *s2; s1++, s2++) {
		if ((unsigned char)*s1 > (unsigned char)*s2)
			return 1;
		if ((unsigned char)*s1 < (unsigned char)*s2)
			return -1;
	}
	if (*s1 && !*s2)
		return 1;
	if (!*s1 && *s2)
		return -1;
	return 0;
}

int
strncmp(const char *s1, const char *s2, size_t n)
{
	size_t i;
	for (i = 0; i < n && *s1 && *s2; s1++, s2++, i++) {
		if ((unsigned char)*s1 > (unsigned char)*s2)
			return 1;
		if ((unsigned char)*s1 < (unsigned char)*s2)
			return -1;
	}
	if (i < n && *s1 && !*s2)
		return 1;
	if (i < n && !*s1 && *s2)
		return -1;
	return 0;
}
