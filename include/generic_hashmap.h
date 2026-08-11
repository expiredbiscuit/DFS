#ifndef GENERIC_HASHMAP_H
#define GENERIC_HASHMAP_H

#include "common.h"

#define GENERIC_HASHMAP_SIZE 1024

typedef struct GenericHashNode {
    char key[MAX_FILENAME];
    void* value;  // Generic pointer - can store anything!
    struct GenericHashNode* next;
} GenericHashNode;

typedef struct {
    GenericHashNode* buckets[GENERIC_HASHMAP_SIZE];
} GenericHashMap;

void generic_hashmap_init(GenericHashMap* map);
void generic_hashmap_put(GenericHashMap* map, const char* key, void* value);
void* generic_hashmap_get(GenericHashMap* map, const char* key);  // Returns NULL if not found
void generic_hashmap_remove(GenericHashMap* map, const char* key);
void generic_hashmap_destroy(GenericHashMap* map);

#endif