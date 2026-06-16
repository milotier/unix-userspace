#include <stdio.h>
#include <stdlib.h>

void
__assert_fail(const char *__expr, const char *__file, unsigned long long __line)
{
	fprintf(stderr, "%s:%llu: assertion '%s' failed\n",
	    __file, __line, __expr);
	abort();
}
