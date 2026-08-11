#ifndef HASHMAP_H
#define HASHMAP_H

#include "common.h"

#define HASHMAP_SIZE 1024

typedef struct HashNode {
    char key[MAX_FILENAME];
    int value;  // Index in files array
    struct HashNode* next;
} HashNode;

typedef struct {
    HashNode* buckets[HASHMAP_SIZE];
} HashMap;

void hashmap_init(HashMap* map);
void hashmap_put(HashMap* map, const char* key, int value);
int hashmap_get(HashMap* map, const char* key);  // Returns -1 if not found
void hashmap_remove(HashMap* map, const char* key);
void hashmap_destroy(HashMap* map);

#endif

