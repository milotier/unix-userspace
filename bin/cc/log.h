#ifndef LOG_H
#define LOG_H

#include <stdnoreturn.h>

#include "common.h"

noreturn void error(struct pos pos, const char *fmt, ...);
void warning(struct pos pos, const char *fmt, ...);

#endif
