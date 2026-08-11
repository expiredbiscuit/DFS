#include "../../include/generic_hashmap.h"
#include <string.h>
#include <stdlib.h>

// Hash function (djb2)
static unsigned int hash(const char* str) {
    unsigned int hash = 5381;
    int c;
    while ((c = *str++)) {
        hash = ((hash << 5) + hash) + c;
    }
    return hash % GENERIC_HASHMAP_SIZE;
}

void generic_hashmap_init(GenericHashMap* map) {
    for (int i = 0; i < GENERIC_HASHMAP_SIZE; i++) {
        map->buckets[i] = NULL;
    }
}

void generic_hashmap_put(GenericHashMap* map, const char* key, void* value) {
    unsigned int index = hash(key);
    
    // Check if key already exists
    GenericHashNode* current = map->buckets[index];
    while (current != NULL) {
        if (strcmp(current->key, key) == 0) {
            // Update existing
            current->value = value;
            return;
        }
        current = current->next;
    }
    
    // Insert new node at head
    GenericHashNode* new_node = (GenericHashNode*)malloc(sizeof(GenericHashNode));
    strcpy(new_node->key, key);
    new_node->value = value;
    new_node->next = map->buckets[index];
    map->buckets[index] = new_node;
}

void* generic_hashmap_get(GenericHashMap* map, const char* key) {
    unsigned int index = hash(key);
    GenericHashNode* current = map->buckets[index];
    
    while (current != NULL) {
        if (strcmp(current->key, key) == 0) {
            return current->value;
        }
        current = current->next;
    }
    
    return NULL;  // Not found
}

void generic_hashmap_remove(GenericHashMap* map, const char* key) {
    unsigned int index = hash(key);
    GenericHashNode* current = map->buckets[index];
    GenericHashNode* prev = NULL;
    
    while (current != NULL) {
        if (strcmp(current->key, key) == 0) {
            if (prev == NULL) {
                map->buckets[index] = current->next;
            } else {
                prev->next = current->next;
            }
            free(current);
            return;
        }
        prev = current;
        current = current->next;
    }
}

void generic_hashmap_destroy(GenericHashMap* map) {
    for (int i = 0; i < GENERIC_HASHMAP_SIZE; i++) {
        GenericHashNode* current = map->buckets[i];
        while (current != NULL) {
            GenericHashNode* temp = current;
            current = current->next;
            free(temp);
        }
        map->buckets[i] = NULL;
    }
}