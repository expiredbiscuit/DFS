#ifndef LOGGER_H
#define LOGGER_H

#include "common.h"

typedef enum {
    LOG_DEBUG = 0,
    LOG_INFO = 1,
    LOG_WARN = 2,
    LOG_ERROR = 3
} LogLevel;

// Original function (keep for backward compatibility)
void log_message(LogLevel level, const char* component, const char* format, ...);

// NEW: Enhanced operation logging with IP, port, username
void log_operation(LogLevel level, const char* component,
                   const char* ip, int port, const char* username,
                   const char* operation, const char* status);

#endif