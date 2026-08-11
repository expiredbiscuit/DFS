#include "../../include/logger.h"
#include <stdarg.h>
#include <sys/stat.h>

// Ensure logs directory exists
static void ensure_log_directory()
{
    struct stat st = {0};
    if (stat("./logs", &st) == -1)
    {
        mkdir("./logs", 0700);
    }
}

// Enhanced log_message - now writes to both file and stdout
void log_message(LogLevel level, const char *component, const char *format, ...)
{
    ensure_log_directory();
    
    time_t now = time(NULL);
    char timestamp[64];
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", localtime(&now));

    const char *color;
    const char *level_str;
    switch (level)
    {
    case LOG_DEBUG:
        color = COLOR_CYAN;
        level_str = "DEBUG";
        break;
    case LOG_INFO:
        color = COLOR_GREEN;
        level_str = "INFO ";
        break;
    case LOG_WARN:
        color = COLOR_YELLOW;
        level_str = "WARN ";
        break;
    case LOG_ERROR:
        color = COLOR_RED;
        level_str = "ERROR";
        break;
    default:
        color = COLOR_RESET;
        level_str = "?????";
        break;
    }

    // Write to log file (persistent storage)
    char log_file[256];
    snprintf(log_file, sizeof(log_file), "./logs/%s.log", component);
    
    FILE *file = fopen(log_file, "a");
    if (file)
    {
        fprintf(file, "[%s] [%s] [%s] ", timestamp, level_str, component);
        
        va_list file_args;
        va_start(file_args, format);
        vfprintf(file, format, file_args);
        va_end(file_args);
        
        fprintf(file, "\n");
        fclose(file);
    }

    // Write to terminal (colorized output)
    printf("%s[%s] [%s] [%s]%s ", color, timestamp, level_str, component, COLOR_RESET);

    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);

    printf("\n");
    fflush(stdout);
}

// NEW: Enhanced operation logging
void log_operation(LogLevel level, const char *component,
                   const char *ip, int port, const char *username,
                   const char *operation, const char *status)
{
    ensure_log_directory();

    // Get timestamp
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    char timestamp[64];
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", t);

    // Determine color based on level
    const char *color;
    const char *level_str;
    switch (level)
    {
    case LOG_DEBUG:
        color = COLOR_CYAN;
        level_str = "DEBUG";
        break;
    case LOG_INFO:
        color = COLOR_GREEN;
        level_str = "INFO ";
        break;
    case LOG_WARN:
        color = COLOR_YELLOW;
        level_str = "WARN ";
        break;
    case LOG_ERROR:
        color = COLOR_RED;
        level_str = "ERROR";
        break;
    default:
        color = COLOR_RESET;
        level_str = "?????";
        break;
    }

    // Log to file (persistent)
    char log_file[256];
    snprintf(log_file, sizeof(log_file), "./logs/%s.log", component);

    FILE *file = fopen(log_file, "a");
    if (file)
    {
        fprintf(file, "[%s] [%s] User=%s IP=%s Port=%d Op=%s Status=%s\n",
                timestamp, level_str,
                username ? username : "N/A",
                ip ? ip : "N/A",
                port,
                operation,
                status ? status : "N/A");
        fclose(file);
    }

    // Print to terminal (colorized)
    printf("%s[%s] [%s] [%s]%s User=%s IP=%s:%d Op=%s Status=%s\n",
           color, timestamp, level_str, component, COLOR_RESET,
           username ? username : "N/A",
           ip ? ip : "N/A",
           port,
           operation,
           status ? status : "N/A");
    fflush(stdout);
}