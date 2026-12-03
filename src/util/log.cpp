#include "log.h"

#include <cstdio>
#include <malloc.h>

#include "../net/net_time.h"

namespace dcu {

static void (*g_sink)(const char*) = nullptr;
static int64_t g_start = -1;

void setLogSink(void (*sink)(const char*)) { g_sink = sink; }

void logf(const char* fmt, ...) {
    if (!g_sink) return;
    if (g_start < 0) g_start = nettime::nowMs();
    char body[480];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);
    char line[544];
    const int64_t t = nettime::nowMs() - g_start;
    snprintf(line, sizeof(line), "[%4lld.%03lld] %s", (long long)(t / 1000), (long long)(t % 1000), body);
    g_sink(line);
}

void logMemory(const char* where) {
    if (!g_sink) return;
    const struct mallinfo mi = mallinfo();
    logf("memory @ %s: heap in use %d KB, %d KB obtained from the system", where, (int)(mi.uordblks / 1024), (int)(mi.arena / 1024));
}

} // namespace dcu
