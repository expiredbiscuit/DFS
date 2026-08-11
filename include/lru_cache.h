#ifndef LRU_CACHE_H
#define LRU_CACHE_H

#include "common.h"
#include "generic_hashmap.h"
#include <pthread.h>

#define CACHE_SIZE 100  // Cache last 100 file lookups

typedef struct CacheNode {
    char filename[MAX_FILENAME];
    int storage_server_id;
    time_t access_time;
    struct CacheNode* prev;
    struct CacheNode* next;
} CacheNode;

typedef struct {
    CacheNode* head;  // Most recently used
    CacheNode* tail;  // Least recently used
    GenericHashMap map;  // O(1) lookup: filename -> CacheNode*
    int size;
    pthread_mutex_t lock;
} LRUCache;

void cache_init(LRUCache* cache);
int cache_get(LRUCache* cache, const char* filename);  // Returns SS ID or -1
void cache_put(LRUCache* cache, const char* filename, int storage_server_id);
void cache_invalidate(LRUCache* cache, const char* filename);  // Remove from cache
void cache_destroy(LRUCache* cache);
void cache_print_stats(LRUCache* cache);  // For debugging

#endif