// One logging function for the whole app. Lines go to a sink the program sets: on the console that is OSReport (which
// platform/dcu_log.h also copies to the SD-card log file), on a PC stderr when DCU_LOG is set. Every line carries the
// seconds since start, so the log shows where time went (a hang is usually one slow stage).
#pragma once
#include <cstdarg>

namespace dcu {

void setLogSink(void (*sink)(const char* line));
// printf-style. Cheap when no sink is set.
void logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// Logs how much heap is in use ("memory @ where: ..."): a console that dies after some stage often just ran out.
void logMemory(const char* where);

} // namespace dcu
