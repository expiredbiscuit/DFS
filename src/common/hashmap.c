#include "../../include/hashmap.h"
#include <string.h>
#include <stdlib.h>

// Simple hash function (djb2)
static unsigned int hash(const char* str) {
    unsigned int hash = 5381;
    int c;
    while ((c = *str++)) {
        hash = ((hash << 5) + hash) + c;
    }
    return hash % HASHMAP_SIZE;
}

void hashmap_init(HashMap* map) {
    for (int i = 0; i < HASHMAP_SIZE; i++) {
        map->buckets[i] = NULL;
    }
}

void hashmap_put(HashMap* map, const char* key, int value) {
    unsigned int index = hash(key);
    
    // Check if key already exists
    HashNode* current = map->buckets[index];
    while (current != NULL) {
        if (strcmp(current->key, key) == 0) {
            // Update existing
            current->value = value;
            return;
        }
        current = current->next;
    }
    
    // Insert new node at head
    HashNode* new_node = (HashNode*)malloc(sizeof(HashNode));
    strcpy(new_node->key, key);
    new_node->value = value;
    new_node->next = map->buckets[index];
    map->buckets[index] = new_node;
}

int hashmap_get(HashMap* map, const char* key) {
    unsigned int index = hash(key);
    HashNode* current = map->buckets[index];
    
    while (current != NULL) {
        if (strcmp(current->key, key) == 0) {
            return current->value;
        }
        current = current->next;
    }
    
    return -1;  // Not found
}

void hashmap_remove(HashMap* map, const char* key) {
    unsigned int index = hash(key);
    HashNode* current = map->buckets[index];
    HashNode* prev = NULL;
    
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

void hashmap_destroy(HashMap* map) {
    for (int i = 0; i < HASHMAP_SIZE; i++) {
        HashNode* current = map->buckets[i];
        while (current != NULL) {
            HashNode* temp = current;
            current = current->next;
            free(temp);
        }
        map->buckets[i] = NULL;
    }
}