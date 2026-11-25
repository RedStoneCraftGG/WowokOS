#ifndef WOS_LOG_H
#define WOS_LOG_H

#include <stdint.h>

#define WOS_LOG_DEBUG 0
#define WOS_LOG_INFO 1
#define WOS_LOG_WARN 2
#define WOS_LOG_ERROR 3

void klog_set_level(int level);
int klog_level(void);

void klog(int level, const char *msg);
void klog_hex(int level, const char *key, uint64_t value);
void klog_dec(int level, const char *key, uint64_t value);

#endif /* WOS_LOG_H */
