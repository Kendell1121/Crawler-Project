#ifndef CRAWLER_LOG_H
#define CRAWLER_LOG_H

#include <stdio.h>

void log_info(const char *fmt, ...);
void log_warn(const char *fmt, ...);
void log_error(const char *fmt, ...);

#endif
