/**
 * @file common.h
 * @brief Common definitions for DOCS++ system
 */

#ifndef COMMON_H
#define COMMON_H

// Standard libraries
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdarg.h>

// File operations
#include <sys/stat.h>
#include <sys/types.h>
#include <fcntl.h>
#include <dirent.h>

// Networking
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

// Threading
#include <pthread.h>
#include <semaphore.h>

//=============================================================================
// CONSTANTS
//=============================================================================

// Buffer sizes
#define MAX_FILENAME        256
#define MAX_PATH            512
#define MAX_USERNAME        64
#define MAX_BUFFER          8192
#define MAX_COMMAND         32
#define MAX_IP_LENGTH       20

// System limits
#define MAX_CLIENTS         100
#define MAX_STORAGE_SERVERS 10
#define MAX_FILES           1000
#define MAX_SENTENCES       1000
#define MAX_USERS           100
#define MAX_ACCESS_USERS    100
#define REPLICATION_FACTOR  2   // Number of replicas per file 


// Network configuration
#define NAME_SERVER_PORT    9000
#define SS_BASE_PORT        8000
// Network configuration - support for remote clients
#define LOCALHOST           "10.2.135.187"

// Function to get Name Server IP (configurable via environment variable)
static inline const char* get_name_server_ip() {
    char* ns_ip = getenv("NAME_SERVER_IP");
    return ns_ip ? ns_ip : "10.2.135.187";  // Default to Laptop 1 IP if not set
}

// Function to get Storage Server IP (configurable via environment variable)
static inline const char* get_storage_server_ip() {
    char* ss_ip = getenv("STORAGE_SERVER_IP");
    return ss_ip ? ss_ip : "10.2.135.187";  // Default to Laptop 1 IP if not set
}

// File paths
#define STORAGE_DIR         "./storage"
#define LOG_DIR             "./logs"

// Colors for terminal output (makes debugging easier)
#define COLOR_RESET   "\033[0m"
#define COLOR_RED     "\033[31m"
#define COLOR_GREEN   "\033[32m"
#define COLOR_YELLOW  "\033[33m"
#define COLOR_BLUE    "\033[34m"
#define COLOR_MAGENTA "\033[35m"
#define COLOR_CYAN    "\033[36m"

// View command flags
#define FLAG_NONE  0x00
#define FLAG_ALL   0x01  // -a flag
#define FLAG_LONG  0x02  // -l flag

// Write operation parameters (moved from duplicate section)
#define MAX_SENTENCE_LENGTH 2048
#define WRITE_LOCK_TIMEOUT 300  // Timeout in seconds for write locks
#define MAX_WORD_LENGTH 256


#endif // COMMON_H