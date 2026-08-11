#include "../../include/lru_cache.h"
#include "../../include/logger.h"
#include <stdlib.h>
#include <string.h>

// Statistics
static int cache_hits = 0;
static int cache_misses = 0;

void cache_init(LRUCache* cache) {
    cache->head = NULL;
    cache->tail = NULL;
    cache->size = 0;
    generic_hashmap_init(&cache->map);
    pthread_mutex_init(&cache->lock, NULL);
    
    log_message(LOG_INFO, "NS", "LRU Cache initialized (size=%d)", CACHE_SIZE);
}

// Move node to front (most recently used)
static void move_to_front(LRUCache* cache, CacheNode* node) {
    if (node == cache->head) {
        return;  // Already at front
    }
    
    // Remove from current position
    if (node->prev) {
        node->prev->next = node->next;
    }
    if (node->next) {
        node->next->prev = node->prev;
    }
    if (node == cache->tail) {
        cache->tail = node->prev;
    }
    
    // Move to front
    node->next = cache->head;
    node->prev = NULL;
    if (cache->head) {
        cache->head->prev = node;
    }
    cache->head = node;
    
    if (cache->tail == NULL) {
        cache->tail = node;
    }
}

// Get value from cache - O(1) with HashMap!
int cache_get(LRUCache* cache, const char* filename) {
    pthread_mutex_lock(&cache->lock);
    
    // O(1) lookup using HashMap
    CacheNode* node = (CacheNode*)generic_hashmap_get(&cache->map, filename);
    
    if (node == NULL) {
        // Cache miss
        cache_misses++;
        pthread_mutex_unlock(&cache->lock);
        return -1;
    }
    
    // Cache hit!
    cache_hits++;
    
    // Move to front (most recently used)
    move_to_front(cache, node);
    node->access_time = time(NULL);
    
    int result = node->storage_server_id;
    pthread_mutex_unlock(&cache->lock);
    
    return result;
}

// Add to cache - O(1) with HashMap!
void cache_put(LRUCache* cache, const char* filename, int storage_server_id) {
    pthread_mutex_lock(&cache->lock);
    
    // Check if already exists - O(1)
    CacheNode* existing = (CacheNode*)generic_hashmap_get(&cache->map, filename);
    
    if (existing != NULL) {
        // Update and move to front
        existing->storage_server_id = storage_server_id;
        existing->access_time = time(NULL);
        move_to_front(cache, existing);
        pthread_mutex_unlock(&cache->lock);
        return;
    }
    
    // Create new node
    CacheNode* node = (CacheNode*)malloc(sizeof(CacheNode));
    strcpy(node->filename, filename);
    node->storage_server_id = storage_server_id;
    node->access_time = time(NULL);
    node->prev = NULL;
    node->next = cache->head;
    
    if (cache->head) {
        cache->head->prev = node;
    }
    cache->head = node;
    
    if (cache->tail == NULL) {
        cache->tail = node;
    }
    
    // Add to HashMap - O(1)
    generic_hashmap_put(&cache->map, filename, node);
    
    cache->size++;
    
    // Evict LRU if cache is full
    if (cache->size > CACHE_SIZE) {
        CacheNode* lru = cache->tail;
        
        // Remove from tail
        if (lru->prev) {
            lru->prev->next = NULL;
        }
        cache->tail = lru->prev;
        
        // Remove from HashMap
        generic_hashmap_remove(&cache->map, lru->filename);
        
        log_message(LOG_DEBUG, "NS", "Cache evicted: %s", lru->filename);
        
        free(lru);
        cache->size--;
    }
    
    pthread_mutex_unlock(&cache->lock);
}

// Invalidate cache entry - O(1) with HashMap!
void cache_invalidate(LRUCache* cache, const char* filename) {
    pthread_mutex_lock(&cache->lock);
    
    // O(1) lookup
    CacheNode* node = (CacheNode*)generic_hashmap_get(&cache->map, filename);
    
    if (node != NULL) {
        // Remove from list
        if (node->prev) {
            node->prev->next = node->next;
        }
        if (node->next) {
            node->next->prev = node->prev;
        }
        if (node == cache->head) {
            cache->head = node->next;
        }
        if (node == cache->tail) {
            cache->tail = node->prev;
        }
        
        // Remove from HashMap
        generic_hashmap_remove(&cache->map, filename);
        
        free(node);
        cache->size--;
        
        log_message(LOG_DEBUG, "NS", "Cache invalidated: %s", filename);
    }
    
    pthread_mutex_unlock(&cache->lock);
}

// Print cache statistics
void cache_print_stats(LRUCache* cache) {
    int total_requests = cache_hits + cache_misses;
    float hit_rate = total_requests > 0 ? (float)cache_hits / total_requests * 100 : 0;
    
    log_message(LOG_INFO, "NS", "Cache Stats: Hits=%d, Misses=%d, Hit Rate=%.2f%%, Size=%d/%d",
                cache_hits, cache_misses, hit_rate, cache->size, CACHE_SIZE);
}

void cache_destroy(LRUCache* cache) {
    cache_print_stats(cache);
    
    pthread_mutex_lock(&cache->lock);
    
    CacheNode* current = cache->head;
    while (current != NULL) {
        CacheNode* next = current->next;
        free(current);
        current = next;
    }
    
    generic_hashmap_destroy(&cache->map);
    
    pthread_mutex_unlock(&cache->lock);
    pthread_mutex_destroy(&cache->lock);
}