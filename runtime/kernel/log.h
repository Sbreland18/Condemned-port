#pragma once
// Categorized logging (CLAUDE.md §9): LOG_<CATEGORY>(SEVERITY, fmt, ...).
// Severities: TRACE, INFO, WARN, ERROR. Output goes to stderr and to the log file
// opened by LogOpenFile (if any), one line per call, flushed immediately.

#include <cstdarg>
#include <cstdio>

enum class LogSeverity { TRACE, INFO, WARN, ERROR };

void LogOpenFile(const char* path);
void LogWrite(const char* category, LogSeverity severity, const char* fmt, ...)
#if defined(__clang__) || defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;

#define LOG_KERNEL(sev, ...) LogWrite("KERNEL", LogSeverity::sev, __VA_ARGS__)
#define LOG_GPU(sev, ...)    LogWrite("GPU",    LogSeverity::sev, __VA_ARGS__)
#define LOG_RT(sev, ...)     LogWrite("RT",     LogSeverity::sev, __VA_ARGS__)
#define LOG_AUDIO(sev, ...)  LogWrite("AUDIO",  LogSeverity::sev, __VA_ARGS__)
#define LOG_PATCH(sev, ...)  LogWrite("PATCH",  LogSeverity::sev, __VA_ARGS__)
