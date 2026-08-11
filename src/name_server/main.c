
#include "../../include/common.h"
#include "../../include/protocol.h"
#include "../../include/logger.h"
#include "../../include/hashmap.h"
#include "../../include/lru_cache.h"

//=============================================================================
// GLOBAL DATA STRUCTURES
//=============================================================================
// Forward declarations
void _save_file_metadata_internal(FileMetadata *file);
void delete_file_metadata_from_disk(const char *filename, int storage_server_id);
void sync_missing_files(int reconnected_ss_id);
int find_server_by_id(int server_id);
// Storage servers connected to this Name Server
StorageServerInfo storage_servers[MAX_STORAGE_SERVERS];
int storage_server_count = 0;
pthread_mutex_t ss_lock = PTHREAD_MUTEX_INITIALIZER;

// Connected clients
#define MAX_CLIENTS 100
ClientInfo connected_clients[MAX_CLIENTS];
int client_count = 0;
pthread_mutex_t client_lock = PTHREAD_MUTEX_INITIALIZER;

// File metadata (which file is on which SS)
FileMetadata files[MAX_FILES];
int file_count = 0;
HashMap file_map; // O(1) file lookup
LRUCache file_cache;
pthread_mutex_t file_lock = PTHREAD_MUTEX_INITIALIZER;

// Checkpoint management
typedef struct {
    char filename[MAX_FILENAME];
    char tag[MAX_FILENAME];
    char content[MAX_BUFFER];
    time_t created_time;
    char created_by[MAX_USERNAME];
} Checkpoint;

#define MAX_CHECKPOINTS_PER_FILE 10
typedef struct {
    char filename[MAX_FILENAME];
    Checkpoint checkpoints[MAX_CHECKPOINTS_PER_FILE];
    int checkpoint_count;
} FileCheckpoints;

FileCheckpoints file_checkpoints[MAX_FILES];
int checkpoint_file_count = 0;
pthread_mutex_t checkpoint_lock = PTHREAD_MUTEX_INITIALIZER;

//=============================================================================
// ACCESS REQUEST MANAGEMENT
//=============================================================================

typedef struct {
    char filename[MAX_FILENAME];
    char requester[MAX_USERNAME];
    char owner[MAX_USERNAME];
    bool request_read;
    bool request_write;
    time_t request_time;
    bool pending; // false if approved/denied
} AccessRequest;

#define MAX_ACCESS_REQUESTS 200
AccessRequest access_requests[MAX_ACCESS_REQUESTS];
int request_count = 0;
pthread_mutex_t request_lock = PTHREAD_MUTEX_INITIALIZER;

// Initialize access request system
void init_access_requests() {
    memset(access_requests, 0, sizeof(access_requests));
    request_count = 0;
    log_message(LOG_INFO, "NS", "Access request system initialized");
}

// Active users
typedef struct
{
    char username[MAX_USERNAME];
    int socket;
    bool active;
} ActiveUser;

ActiveUser active_users[MAX_CLIENTS];
int user_count = 0;
pthread_mutex_t user_lock = PTHREAD_MUTEX_INITIALIZER;

// Replication queue for asynchronous write replication
typedef struct
{
    char filename[MAX_FILENAME];
    int primary_ss_id;
    time_t timestamp;
    bool pending;
} ReplicationTask;

#define MAX_REPLICATION_QUEUE 100
ReplicationTask replication_queue[MAX_REPLICATION_QUEUE];
int replication_head = 0;
int replication_tail = 0;
pthread_mutex_t replication_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t replication_cond = PTHREAD_COND_INITIALIZER;

// Add file to replication queue
void enqueue_replication(const char *filename, int primary_ss_id)
{
    pthread_mutex_lock(&replication_lock);

    int next_tail = (replication_tail + 1) % MAX_REPLICATION_QUEUE;
    if (next_tail == replication_head)
    {
        log_message(LOG_WARN, "NS", "Replication queue full, skipping %s", filename);
        pthread_mutex_unlock(&replication_lock);
        return;
    }

    strcpy(replication_queue[replication_tail].filename, filename);
    replication_queue[replication_tail].primary_ss_id = primary_ss_id;
    replication_queue[replication_tail].timestamp = time(NULL);
    replication_queue[replication_tail].pending = true;

    replication_tail = next_tail;

    pthread_cond_signal(&replication_cond);
    pthread_mutex_unlock(&replication_lock);

    log_message(LOG_DEBUG, "NS", "Enqueued replication for %s", filename);
}

// Add or update user in active users list
void register_user(const char *username)
{
    pthread_mutex_lock(&user_lock);

    // Check if user already exists
    bool exists = false;
    for (int i = 0; i < user_count; i++)
    {
        if (strcmp(active_users[i].username, username) == 0)
        {
            exists = true;
            break;
        }
    }

    // Add new user
    if (!exists && user_count < MAX_CLIENTS)
    {
        strcpy(active_users[user_count].username, username);
        active_users[user_count].active = true;
        user_count++;
        log_message(LOG_INFO, "NS", "Registered user: %s", username);
    }

    pthread_mutex_unlock(&user_lock);
}

// Function to list all active users
// NOT USED
void list_users()
{
    pthread_mutex_lock(&user_lock);

    printf("Active Users:\n");
    for (int i = 0; i < user_count; i++)
    {
        if (active_users[i].active)
        {
            printf("- %s\n", active_users[i].username);
        }
    }

    pthread_mutex_unlock(&user_lock);
}

//=============================================================================
// STORAGE SERVER MANAGEMENT
//=============================================================================

int register_storage_server(StorageServerInfo *ss_info)
{
    pthread_mutex_lock(&ss_lock);

    if (storage_server_count >= MAX_STORAGE_SERVERS)
    {
        pthread_mutex_unlock(&ss_lock);
        return -1;
    }

    // Check if this SS is already registered (reconnection)
    // Use the server ID to detect reconnections
    int existing_index = -1;
    for (int i = 0; i < storage_server_count; i++)
    {
        log_message(LOG_DEBUG, "NS", "Comparing SS: existing[%d] id=%d port=%d ip=%s vs new id=%d port=%d ip=%s",
                   i, storage_servers[i].id, storage_servers[i].client_port, storage_servers[i].ip,
                   ss_info->id, ss_info->client_port, ss_info->ip);
        
        // Match by server ID (more reliable than port, since port can change)
        if (storage_servers[i].id == ss_info->id &&
            strcmp(storage_servers[i].ip, ss_info->ip) == 0)
        {
            existing_index = i;
            log_message(LOG_INFO, "NS", "Found existing SS at index %d with ID %d - this is a RECONNECTION", i, ss_info->id);
            break;
        }
    }

    if (existing_index >= 0)
    {
        // Reconnection - reuse existing ID and update connection info
        int saved_id = storage_servers[existing_index].id;  // Preserve original ID
        storage_servers[existing_index] = *ss_info;
        storage_servers[existing_index].id = saved_id;  // Restore ID (in case it was overwritten)
        storage_servers[existing_index].is_alive = true;
        storage_servers[existing_index].last_heartbeat = time(NULL);

        log_message(LOG_INFO, "NS", "Storage Server %d RECONNECTED at %s:%d",
                    storage_servers[existing_index].id,
                    storage_servers[existing_index].ip,
                    storage_servers[existing_index].client_port);
        
        printf("✅ RECONNECTION DETECTED: SS %d at %s:%d\n", 
               storage_servers[existing_index].id,
               storage_servers[existing_index].ip,
               storage_servers[existing_index].client_port);

        int ss_id = storage_servers[existing_index].id;
        
        // Send response FIRST before starting sync
        pthread_mutex_unlock(&ss_lock);
        
        // Return ss_id so caller can send ACK immediately
        // We'll trigger sync asynchronously
        return ss_id;  // Changed: return immediately, don't block on sync
    }
    else
    {
        // New registration - use the ID requested by the storage server
        storage_servers[storage_server_count] = *ss_info;
        // CRITICAL: Preserve the requested ID (don't let it get overwritten)
        int requested_id = ss_info->id;
        storage_servers[storage_server_count].id = requested_id;
        storage_servers[storage_server_count].is_alive = true;
        storage_servers[storage_server_count].last_heartbeat = time(NULL);

        log_message(LOG_INFO, "NS", "Storage Server %d registered at %s:%d (array index: %d)",
                    storage_servers[storage_server_count].id,
                    storage_servers[storage_server_count].ip,
                    storage_servers[storage_server_count].client_port,
                    storage_server_count);
        
        printf("🆕 NEW Storage Server registered: ID=%d at %s:%d (array index: %d)\n",
               storage_servers[storage_server_count].id,
               storage_servers[storage_server_count].ip,
               storage_servers[storage_server_count].client_port,
               storage_server_count);

        int ss_id = storage_servers[storage_server_count].id;
        storage_server_count++;

        log_message(LOG_DEBUG, "NS", "Returning SS ID: %d", ss_id);
        pthread_mutex_unlock(&ss_lock);
        return ss_id;
    }
}

// Register a client with the Name Server
int register_client(ClientInfo *client_info)
{
    pthread_mutex_lock(&client_lock);

    // Check if client is already registered (by username)
    int existing_index = -1;
    for (int i = 0; i < client_count; i++)
    {
        if (strcmp(connected_clients[i].username, client_info->username) == 0)
        {
            existing_index = i;
            break;
        }
    }

    if (existing_index >= 0)
    {
        // Update existing client info (reconnection)
        connected_clients[existing_index] = *client_info;
        connected_clients[existing_index].connected_time = time(NULL);
        connected_clients[existing_index].is_active = true;

        log_message(LOG_INFO, "NS", "Client '%s' RECONNECTED from %s",
                    client_info->username, client_info->ip);
        
        pthread_mutex_unlock(&client_lock);
        return existing_index;
    }
    else
    {
        // New client registration
        if (client_count >= MAX_CLIENTS)
        {
            pthread_mutex_unlock(&client_lock);
            return -1;  // Too many clients
        }

        connected_clients[client_count] = *client_info;
        connected_clients[client_count].connected_time = time(NULL);
        connected_clients[client_count].is_active = true;

        log_message(LOG_INFO, "NS", "Client '%s' registered from %s:%d",
                    client_info->username, client_info->ip, client_info->nm_port);
        
        printf("👤 NEW Client registered: %s from %s\n",
               client_info->username, client_info->ip);

        int client_id = client_count;
        client_count++;

        pthread_mutex_unlock(&client_lock);
        return client_id;
    }
}

// Synchronize missing files to a reconnected storage server
void sync_missing_files(int reconnected_ss_id)
{
    log_message(LOG_INFO, "NS", "Starting file sync for reconnected SS %d", reconnected_ss_id);
    
    int synced_count = 0;
    
    pthread_mutex_lock(&file_lock);
    
    // Find all files that should be on this SS
for (int i = 0; i < file_count; i++)
{
    // Check if this file should be replicated on the reconnected SS
    bool already_has_replica = false;
    bool is_under_replicated = false;
    int primary_ss_id = -1;
    
    // Check current replica status
    for (int r = 0; r < files[i].replica_count; r++)
    {
        if (files[i].replica_servers[r] == reconnected_ss_id) {
            already_has_replica = true;
        }
        if (r == 0) {
            primary_ss_id = files[i].replica_servers[r];
        }
    }
    
    // Check if file needs more replicas
    if (files[i].replica_count < REPLICATION_FACTOR) {
        is_under_replicated = true;
    }
    
    // Determine if we should sync this file
    bool should_sync = false;
    
    if (already_has_replica && !is_under_replicated) {
        // File already on this server and properly replicated - sync it
        should_sync = true;
    } else if (is_under_replicated && primary_ss_id != reconnected_ss_id) {
        // File is under-replicated and this isn't the primary - add as new replica
        should_sync = true;
        
        // Add reconnected server to replica list
        // Add reconnected server to replica list
if (files[i].replica_count < REPLICATION_FACTOR) {
    files[i].replica_servers[files[i].replica_count] = reconnected_ss_id;
    files[i].replica_count++;
    
    log_message(LOG_INFO, "NS", "Adding SS %d as new replica for under-replicated file %s (replicas: %d/%d)",
               reconnected_ss_id, files[i].filename, files[i].replica_count, REPLICATION_FACTOR);
    
    // Save updated metadata to ALL replica servers' directories
    for (int r = 0; r < files[i].replica_count; r++) {
        int replica_ss_id = files[i].replica_servers[r];
        
        // Create metadata directory path for this replica
        char meta_dir[MAX_PATH];
        snprintf(meta_dir, sizeof(meta_dir), "./storage/server%d/metadata", replica_ss_id);
        
        struct stat st = {0};
        if (stat(meta_dir, &st) == -1) {
            mkdir(meta_dir, 0755);
        }
        
        // Create metadata file path
        char meta_path[MAX_PATH];
        snprintf(meta_path, sizeof(meta_path), "%s/%s.meta", meta_dir, files[i].filename);
        
        // Write metadata to this replica's directory
        FILE *fp = fopen(meta_path, "w");
        if (fp != NULL) {
            fprintf(fp, "filename=%s\n", files[i].filename);
            fprintf(fp, "owner=%s\n", files[i].owner);
            fprintf(fp, "storage_server_id=%d\n", files[i].storage_server_id);
            fprintf(fp, "created_time=%ld\n", files[i].created_time);
            fprintf(fp, "modified_time=%ld\n", files[i].modified_time);
            fprintf(fp, "accessed_time=%ld\n", files[i].accessed_time);
            fprintf(fp, "file_size=%zu\n", files[i].file_size);
            fprintf(fp, "word_count=%d\n", files[i].word_count);
            fprintf(fp, "char_count=%d\n", files[i].char_count);
            fprintf(fp, "replica_count=%d\n", files[i].replica_count);
            fprintf(fp, "replica_servers=");
            for (int j = 0; j < files[i].replica_count; j++) {
                fprintf(fp, "%d%s", files[i].replica_servers[j], 
                       (j < files[i].replica_count - 1) ? "," : "");
            }
            fprintf(fp, "\n");
            fprintf(fp, "read_users=");
            for (int j = 0; j < files[i].read_count; j++) {
                fprintf(fp, "%s%s", files[i].read_users[j],
                       (j < files[i].read_count - 1) ? "," : "");
            }
            fprintf(fp, "\n");
            fprintf(fp, "write_users=");
            for (int j = 0; j < files[i].write_count; j++) {
                fprintf(fp, "%s%s", files[i].write_users[j],
                       (j < files[i].write_count - 1) ? "," : "");
            }
            fprintf(fp, "\n");
            fclose(fp);
            
            log_message(LOG_INFO, "NS", "Saved metadata for %s to server%d", 
                       files[i].filename, replica_ss_id);
        }
    }
}
    }
    
    // Skip if shouldn't sync or no primary or this IS the primary
    if (!should_sync || primary_ss_id == -1 || primary_ss_id == reconnected_ss_id)
    {
        continue;
    }
        
        // This file should be on reconnected SS - sync it
        char filename[MAX_FILENAME];
        strcpy(filename, files[i].filename);
        
        pthread_mutex_unlock(&file_lock);
        
        // Replicate file from primary to reconnected SS
        log_message(LOG_INFO, "NS", "Syncing file %s to SS %d from SS %d", 
                   filename, reconnected_ss_id, primary_ss_id);
        
        pthread_mutex_lock(&ss_lock);
        
        // Find array indices for both servers
        int primary_idx = find_server_by_id(primary_ss_id);
        int reconnected_idx = find_server_by_id(reconnected_ss_id);
        
        if (primary_idx == -1 || reconnected_idx == -1)
        {
            pthread_mutex_unlock(&ss_lock);
            log_message(LOG_WARN, "NS", "Server not found (primary=%d, reconnected=%d)", primary_idx, reconnected_idx);
            pthread_mutex_lock(&file_lock);
            continue;
        }
        
        char primary_ip[MAX_IP_LENGTH];
        strcpy(primary_ip, storage_servers[primary_idx].ip);
        int primary_port = storage_servers[primary_idx].client_port;
        
        char reconnected_ip[MAX_IP_LENGTH];
        strcpy(reconnected_ip, storage_servers[reconnected_idx].ip);
        int reconnected_port = storage_servers[reconnected_idx].nm_port;
        pthread_mutex_unlock(&ss_lock);
        
        // Connect to reconnected SS
        int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in ss_addr;
        ss_addr.sin_family = AF_INET;
        ss_addr.sin_port = htons(reconnected_port);
        ss_addr.sin_addr.s_addr = inet_addr(reconnected_ip);
        
        if (connect(ss_sock, (struct sockaddr *)&ss_addr, sizeof(ss_addr)) < 0)
        {
            log_message(LOG_WARN, "NS", "Failed to connect to SS %d for sync", reconnected_ss_id);
            close(ss_sock);
            pthread_mutex_lock(&file_lock);
            continue;
        }
        
        // Send replicate command
        Message replicate_msg = {0};
        replicate_msg.type = CMD_REPLICATE_FILE;
        strcpy(replicate_msg.filename, filename);
        strcpy(replicate_msg.data, primary_ip);
        replicate_msg.word_index = primary_port;
        
        send(ss_sock, &replicate_msg, sizeof(Message), 0);
        
        Message response;
        recv(ss_sock, &response, sizeof(Message), 0);
        close(ss_sock);
        
        if (response.error_code == SUCCESS)
        {
            synced_count++;
            log_message(LOG_INFO, "NS", "Successfully synced %s to SS %d", filename, reconnected_ss_id);
        }
        else
        {
            log_message(LOG_WARN, "NS", "Failed to sync %s to SS %d", filename, reconnected_ss_id);
        }
        
        pthread_mutex_lock(&file_lock);
    }
    
    pthread_mutex_unlock(&file_lock);
    
    log_message(LOG_INFO, "NS", "Sync complete for SS %d: %d files synced", reconnected_ss_id, synced_count);
}


int find_storage_server_for_file(const char *filename)
{
    // Try cache first - O(1)
    int cached_ss_id = cache_get(&file_cache, filename);
    if (cached_ss_id != -1)
    {
        // Find server array index from cached server ID
        int cached_ss_idx = find_server_by_id(cached_ss_id);
        
        if (cached_ss_idx != -1)
        {
            // Check if cached SS is still alive
            pthread_mutex_lock(&ss_lock);
            bool is_alive = storage_servers[cached_ss_idx].is_alive;
            pthread_mutex_unlock(&ss_lock);

            if (is_alive)
            {
                log_message(LOG_DEBUG, "NS", "Cache HIT: %s", filename);
                return cached_ss_id;  // Return server ID
            }
        }
        
        log_message(LOG_WARN, "NS", "Cached SS %d is DOWN or not found, invalidating cache", cached_ss_id);
        cache_invalidate(&file_cache, filename);
    }

    log_message(LOG_DEBUG, "NS", "Cache MISS: %s", filename);

    // Cache miss - lookup in HashMap - O(1)
    int file_index = hashmap_get(&file_map, filename);

    if (file_index == -1)
    {
        return -1; // File not found
    }

    pthread_mutex_lock(&file_lock);
    int ss_id = files[file_index].storage_server_id;
    pthread_mutex_unlock(&file_lock);

    // Find server array index from server ID
    int ss_idx = find_server_by_id(ss_id);
    if (ss_idx == -1)
    {
        log_message(LOG_ERROR, "NS", "Storage Server with ID %d not found for file %s", ss_id, filename);
        return -1;
    }

    // Check if SS is alive
    pthread_mutex_lock(&ss_lock);
    bool is_alive = storage_servers[ss_idx].is_alive;
    pthread_mutex_unlock(&ss_lock);

    if (!is_alive)
    {
        log_message(LOG_WARN, "NS", "Primary Storage Server %d is DOWN for file %s, trying replicas", ss_id, filename);
        
        // Primary is down - try to find an alive replica
        pthread_mutex_lock(&file_lock);
        FileMetadata *file_meta = &files[file_index];
        int replica_count = file_meta->replica_count;
        
        for (int i = 0; i < replica_count; i++)
        {
            int replica_ss_id = file_meta->replica_servers[i];
            
            if (replica_ss_id == ss_id)
            {
                continue;  // Skip the primary (already know it's down)
            }
            
            pthread_mutex_unlock(&file_lock);
            
            int replica_ss_idx = find_server_by_id(replica_ss_id);
            if (replica_ss_idx != -1)
            {
                pthread_mutex_lock(&ss_lock);
                bool replica_alive = storage_servers[replica_ss_idx].is_alive;
                pthread_mutex_unlock(&ss_lock);
                
                if (replica_alive)
                {
                    log_message(LOG_INFO, "NS", "Found alive replica SS %d for file %s (primary SS %d is down)", 
                               replica_ss_id, filename, ss_id);
                    
                    // Update cache with working replica
                    cache_put(&file_cache, filename, replica_ss_id);
                    
                    return replica_ss_id;  // Return alive replica
                }
            }
            
            pthread_mutex_lock(&file_lock);
        }
        pthread_mutex_unlock(&file_lock);
        
        log_message(LOG_ERROR, "NS", "All replicas are DOWN for file %s", filename);
        return -1; // No alive replicas
    }

    // Add to cache for next time
    cache_put(&file_cache, filename, ss_id);

    return ss_id;  // Return server ID, not array index
}

// Pick a storage server for new file (simple: round-robin)
int pick_storage_server()
{
    static int last_used = 0;

    pthread_mutex_lock(&ss_lock);
    if (storage_server_count == 0)
    {
        pthread_mutex_unlock(&ss_lock);
        return -1;
    }

    int ss_id = last_used % storage_server_count;
    last_used++;

    pthread_mutex_unlock(&ss_lock);
    return ss_id;
}

// Find storage server array index by server ID
// Returns -1 if not found
int find_server_by_id(int server_id)
{
    for (int i = 0; i < storage_server_count; i++)
    {
        if (storage_servers[i].id == server_id)
        {
            return i;
        }
    }
    return -1;
}

// Pick multiple storage servers for replication
// Returns the number of servers picked (up to REPLICATION_FACTOR)
int pick_storage_servers(int server_ids[], int max_count)
{
    pthread_mutex_lock(&ss_lock);

    if (storage_server_count == 0)
    {
        pthread_mutex_unlock(&ss_lock);
        return 0;
    }

    // Pick up to max_count different alive storage servers
    int count = 0;
    int attempts = 0;
    static int round_robin = 0;

    // Try to pick 'max_count' different servers
    while (count < max_count && attempts < storage_server_count)
    {
        int candidate = (round_robin + attempts) % storage_server_count;

        // Check if this server is alive
        if (storage_servers[candidate].is_alive)
        {
            // Check if not already selected
            bool already_selected = false;
            for (int i = 0; i < count; i++)
            {
                if (server_ids[i] == storage_servers[candidate].id)
                {
                    already_selected = true;
                    break;
                }
            }

            if (!already_selected)
            {
                server_ids[count] = storage_servers[candidate].id;  // Use actual server ID, not array index!
                count++;
            }
        }

        attempts++;
    }

    round_robin = (round_robin + 1) % storage_server_count;

    pthread_mutex_unlock(&ss_lock);

    log_message(LOG_INFO, "NS", "Picked %d storage servers for replication", count);
    return count;
}

//=============================================================================
// FILE METADATA MANAGEMENT
//=============================================================================

void add_file_metadata(const char *filename, const char *owner, int ss_ids[], int replica_count)
{
    pthread_mutex_lock(&file_lock);

    if (file_count >= MAX_FILES)
    {
        pthread_mutex_unlock(&file_lock);
        return;
    }

    strcpy(files[file_count].filename, filename);
    strcpy(files[file_count].owner, owner);
    files[file_count].storage_server_id = ss_ids[0]; // Primary is first replica
    files[file_count].replica_count = replica_count;

    // Store all replica server IDs
    for (int i = 0; i < replica_count && i < REPLICATION_FACTOR; i++)
    {
        files[file_count].replica_servers[i] = ss_ids[i];
    }

    files[file_count].created_time = time(NULL);
    files[file_count].modified_time = time(NULL);
    files[file_count].accessed_time = time(NULL);

    // Owner has full access
    strcpy(files[file_count].read_users[0], owner);
    strcpy(files[file_count].write_users[0], owner);
    files[file_count].read_count = 1;
    files[file_count].write_count = 1;

    log_message(LOG_INFO, "NS", "File metadata added: %s (owner: %s, replicas: %d)",
                filename, owner, replica_count);

    // Log all replica locations
    for (int i = 0; i < replica_count; i++)
    {
        log_message(LOG_DEBUG, "NS", "  Replica %d on SS %d", i, ss_ids[i]);
    }

    file_count++;

    // Save to disk using internal function (we already hold the lock)
    _save_file_metadata_internal(&files[file_count - 1]);

    // Add to HashMap for O(1) lookup
    hashmap_put(&file_map, filename, file_count - 1); // ← ADD THIS LINE

    // Pre-populate cache with primary replica
    cache_put(&file_cache, filename, ss_ids[0]); // ← ADD THIS LINE

    pthread_mutex_unlock(&file_lock);
}
void remove_file_metadata(const char *filename)
{
    pthread_mutex_lock(&file_lock);

    int file_index = hashmap_get(&file_map, filename);

    if (file_index == -1)
    {
        pthread_mutex_unlock(&file_lock);
        return;
    }

    int storage_server_id = files[file_index].storage_server_id;

    // Remove from HashMap first
    hashmap_remove(&file_map, filename);

    // Invalidate cache entry
    cache_invalidate(&file_cache, filename);

    // Shift all files down
    for (int j = file_index; j < file_count - 1; j++)
    {
        files[j] = files[j + 1];
        // Update HashMap indices for shifted files
        hashmap_put(&file_map, files[j].filename, j);
    }

    file_count--;
    log_message(LOG_INFO, "NS", "File metadata removed: %s", filename);

    pthread_mutex_unlock(&file_lock);

    // Delete metadata file from disk
    if (storage_server_id >= 0)
    {
        delete_file_metadata_from_disk(filename, storage_server_id);
    }
}
// Internal function - saves metadata WITHOUT locking
// CALLER MUST HOLD file_lock!
void _save_file_metadata_internal(FileMetadata *file)
{
    // Create metadata directory if it doesn't exist
    char meta_dir[MAX_PATH];
    snprintf(meta_dir, sizeof(meta_dir), "./storage/server%d/metadata",
             file->storage_server_id);  // Use server ID directly, not +1

    struct stat st = {0};
    if (stat(meta_dir, &st) == -1)
    {
        if (mkdir(meta_dir, 0700) != 0)
        {
            log_message(LOG_ERROR, "NS", "Failed to create metadata dir: %s", meta_dir);
            return;
        }
    }

    // Create metadata file path
    char meta_path[MAX_PATH];
    snprintf(meta_path, sizeof(meta_path), "%s/%s.meta", meta_dir, file->filename);

    // Write metadata
    FILE *fp = fopen(meta_path, "w");
    if (fp == NULL)
    {
        log_message(LOG_ERROR, "NS", "Failed to save metadata for %s", file->filename);
        return;
    }

    fprintf(fp, "filename=%s\n", file->filename);
    fprintf(fp, "owner=%s\n", file->owner);
    fprintf(fp, "storage_server_id=%d\n", file->storage_server_id);
    fprintf(fp, "created_time=%ld\n", file->created_time);
    fprintf(fp, "modified_time=%ld\n", file->modified_time);
    fprintf(fp, "accessed_time=%ld\n", file->accessed_time);
    fprintf(fp, "file_size=%zu\n", file->file_size);

    // Write word and character counts
    fprintf(fp, "word_count=%d\n", file->word_count);
    fprintf(fp, "char_count=%d\n", file->char_count);

    // ===== NEW: Save replica information =====
    fprintf(fp, "replica_count=%d\n", file->replica_count);
    fprintf(fp, "replica_servers=");
    for (int i = 0; i < file->replica_count; i++)
    {
        fprintf(fp, "%d", file->replica_servers[i]);
        if (i < file->replica_count - 1)
            fprintf(fp, ",");
    }
    fprintf(fp, "\n");
    // ===== END NEW =====

    // Write read users (comma-separated)
    fprintf(fp, "read_users=");
    for (int j = 0; j < file->read_count; j++)
    {
        fprintf(fp, "%s", file->read_users[j]);
        if (j < file->read_count - 1)
            fprintf(fp, ",");
    }
    fprintf(fp, "\n");

    // Write write users (comma-separated)
    fprintf(fp, "write_users=");
    for (int j = 0; j < file->write_count; j++)
    {
        fprintf(fp, "%s", file->write_users[j]);
        if (j < file->write_count - 1)
            fprintf(fp, ",");
    }
    fprintf(fp, "\n");

    fclose(fp);

    log_message(LOG_INFO, "NS", "Saved metadata for %s", file->filename);
}
// Public function - saves metadata WITH locking
void save_file_metadata_to_disk(const char *filename)
{
    pthread_mutex_lock(&file_lock);

    // Find the file
    FileMetadata *file = NULL;
    for (int i = 0; i < file_count; i++)
    {
        if (strcmp(files[i].filename, filename) == 0)
        {
            file = &files[i];
            break;
        }
    }

    if (file == NULL)
    {
        pthread_mutex_unlock(&file_lock);
        return;
    }

    // Call internal save (we already hold the lock)
    _save_file_metadata_internal(file);

    pthread_mutex_unlock(&file_lock);
}

// Load metadata for a single file
void load_file_metadata_from_disk(const char *meta_path)
{
    FILE *fp = fopen(meta_path, "r");
    if (fp == NULL)
    {
        return;
    }

    pthread_mutex_lock(&file_lock);

    if (file_count >= MAX_FILES)
    {
        pthread_mutex_unlock(&file_lock);
        fclose(fp);
        return;
    }

    FileMetadata *file = &files[file_count];
    char line[MAX_BUFFER];
    char read_users_str[MAX_BUFFER] = {0};
    char write_users_str[MAX_BUFFER] = {0};
    char replica_servers_str[256] = {0}; // ← NEW: For parsing replicas

    // Initialize replica_count to 0
    file->replica_count = 0; // ← NEW

    // ← ADD THESE TWO LINES:
    file->word_count = 0;
    file->char_count = 0;

    // Read metadata line by line
    while (fgets(line, sizeof(line), fp))
    {
        char key[256], value[MAX_BUFFER];
        if (sscanf(line, "%[^=]=%[^\n]", key, value) == 2)
        {
            if (strcmp(key, "filename") == 0)
            {
                strcpy(file->filename, value);
            }
            else if (strcmp(key, "owner") == 0)
            {
                strcpy(file->owner, value);
            }
            else if (strcmp(key, "storage_server_id") == 0)
            {
                file->storage_server_id = atoi(value);
            }
            else if (strcmp(key, "created_time") == 0)
            {
                file->created_time = atol(value);
            }
            else if (strcmp(key, "modified_time") == 0)
            {
                file->modified_time = atol(value);
            }
            else if (strcmp(key, "accessed_time") == 0)
            {
                file->accessed_time = atol(value);
            }
            else if (strcmp(key, "file_size") == 0)
            {
                file->file_size = atol(value);
            }
            else if (strcmp(key, "word_count") == 0)
            {
                file->word_count = atoi(value);
            }
            else if (strcmp(key, "char_count") == 0)
            {
                file->char_count = atoi(value);
            }
            // ===== NEW: Load replica information =====
            else if (strcmp(key, "replica_count") == 0)
            {
                file->replica_count = atoi(value);
            }
            else if (strcmp(key, "replica_servers") == 0)
            {
                strcpy(replica_servers_str, value);
            }
            // ===== END NEW =====
            else if (strcmp(key, "read_users") == 0)
            {
                strcpy(read_users_str, value);
            }
            else if (strcmp(key, "write_users") == 0)
            {
                strcpy(write_users_str, value);
            }
        }
    }

    // ===== NEW: Parse replica servers =====
    if (strlen(replica_servers_str) > 0)
    {
        char *token = strtok(replica_servers_str, ",");
        int replica_idx = 0;
        while (token != NULL && replica_idx < REPLICATION_FACTOR)
        {
            file->replica_servers[replica_idx] = atoi(token);
            replica_idx++;
            token = strtok(NULL, ",");
        }
    }
    else if (file->replica_count == 0)
    {
        // Old metadata without replica info - create default
        file->replica_count = 1;
        file->replica_servers[0] = file->storage_server_id;
        log_message(LOG_WARN, "NS", "No replica info for %s, using default (single replica on SS %d)",
                    file->filename, file->storage_server_id);
    }
    // ===== END NEW =====

    // Parse read users
    file->read_count = 0;
    if (strlen(read_users_str) > 0)
    {
        char *token = strtok(read_users_str, ",");
        while (token != NULL && file->read_count < MAX_ACCESS_USERS)
        {
            strcpy(file->read_users[file->read_count], token);
            file->read_count++;
            token = strtok(NULL, ",");
        }
    }

    // Parse write users
    file->write_count = 0;
    if (strlen(write_users_str) > 0)
    {
        char *token = strtok(write_users_str, ",");
        while (token != NULL && file->write_count < MAX_ACCESS_USERS)
        {
            strcpy(file->write_users[file->write_count], token);
            file->write_count++;
            token = strtok(NULL, ",");
        }
    }

    file_count++;

    // ===== NEW: Log loaded replica info =====
    log_message(LOG_INFO, "NS", "Loaded metadata for %s (replicas: %d)",
                file->filename, file->replica_count);
    for (int i = 0; i < file->replica_count; i++)
    {
        log_message(LOG_DEBUG, "NS", "  Replica %d on SS %d", i, file->replica_servers[i]);
    }
    // ===== END NEW =====

    // Add to HashMap for O(1) lookup
    hashmap_put(&file_map, file->filename, file_count - 1);

    pthread_mutex_unlock(&file_lock);
    fclose(fp);
}

// Load all metadata on startup
void load_all_metadata()
{
    log_message(LOG_INFO, "NS", "Loading metadata from disk...");

    // Load from each storage server's metadata directory
    for (int ss = 0; ss < MAX_STORAGE_SERVERS; ss++)
    {
        char meta_dir[MAX_PATH];
        snprintf(meta_dir, sizeof(meta_dir), "./storage/server%d/metadata", ss + 1);

        DIR *dir = opendir(meta_dir);
        if (dir == NULL)
        {
            continue; // Directory doesn't exist, skip
        }

        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL)
        {
            // Skip . and ..
            if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            {
                continue;
            }

            // Only process .meta files
            if (strstr(entry->d_name, ".meta") != NULL)
            {
                char meta_path[MAX_PATH];
                snprintf(meta_path, sizeof(meta_path), "%s/%s", meta_dir, entry->d_name);
                load_file_metadata_from_disk(meta_path);
            }
        }

        closedir(dir);
    }

    log_message(LOG_INFO, "NS", "Loaded %d files from metadata", file_count);
}

// Delete metadata file
void delete_file_metadata_from_disk(const char *filename, int storage_server_id)
{
    char meta_path[MAX_PATH];
    snprintf(meta_path, sizeof(meta_path), "./storage/server%d/metadata/%s.meta",
             storage_server_id, filename);  // Use server ID directly, not +1

    if (remove(meta_path) == 0)
    {
        log_message(LOG_INFO, "NS", "Deleted metadata file: %s", meta_path);
    }
}

bool check_file_exists(const char *filename)
{
    return hashmap_get(&file_map, filename) != -1;
}

//=============================================================================
// COMMAND HANDLERS
//=============================================================================

// Check if user is owner of file
bool is_owner(const char *filename, const char *username)
{
    pthread_mutex_lock(&file_lock);

    for (int i = 0; i < file_count; i++)
    {
        if (strcmp(files[i].filename, filename) == 0)
        {
            bool result = (strcmp(files[i].owner, username) == 0);
            pthread_mutex_unlock(&file_lock);
            return result;
        }
    }

    pthread_mutex_unlock(&file_lock);
    return false;
}

// Check if user has read access
bool has_read_access(const char *filename, const char *username)
{
    pthread_mutex_lock(&file_lock);

    for (int i = 0; i < file_count; i++)
    {
        if (strcmp(files[i].filename, filename) == 0)
        {
            // Owner always has access
            if (strcmp(files[i].owner, username) == 0)
            {
                pthread_mutex_unlock(&file_lock);
                return true;
            }

            // Check read list
            for (int j = 0; j < files[i].read_count; j++)
            {
                if (strcmp(files[i].read_users[j], username) == 0)
                {
                    pthread_mutex_unlock(&file_lock);
                    return true;
                }
            }

            pthread_mutex_unlock(&file_lock);
            return false;
        }
    }

    pthread_mutex_unlock(&file_lock);
    return false;
}

// Check if user has write access
bool has_write_access(const char *filename, const char *username)
{
    pthread_mutex_lock(&file_lock);

    for (int i = 0; i < file_count; i++)
    {
        if (strcmp(files[i].filename, filename) == 0)
        {
            // Owner always has access
            if (strcmp(files[i].owner, username) == 0)
            {
                pthread_mutex_unlock(&file_lock);
                return true;
            }

            // Check write list
            for (int j = 0; j < files[i].write_count; j++)
            {
                if (strcmp(files[i].write_users[j], username) == 0)
                {
                    pthread_mutex_unlock(&file_lock);
                    return true;
                }
            }

            pthread_mutex_unlock(&file_lock);
            return false;
        }
    }

    pthread_mutex_unlock(&file_lock);
    return false;
}

ErrorCode handle_create_command(const char *filename, const char *username)
{
    log_message(LOG_INFO, "NS", "CREATE request: %s by %s", filename, username);

    // Check if file already exists
    if (check_file_exists(filename))
    {
        return ERR_FILE_ALREADY_EXISTS;
    }

    // Pick multiple storage servers for replication
    int replica_servers[REPLICATION_FACTOR];
    int replica_count = pick_storage_servers(replica_servers, REPLICATION_FACTOR);

    if (replica_count == 0)
    {
        log_message(LOG_ERROR, "NS", "No storage servers available for CREATE");
        return ERR_SERVER_DOWN;
    }

    log_message(LOG_INFO, "NS", "Creating file %s on %d replicas", filename, replica_count);

    // Create file on primary replica (first server)
    int primary_ss_id = replica_servers[0];
    int primary_ss_idx = find_server_by_id(primary_ss_id);
    
    if (primary_ss_idx == -1)
    {
        log_message(LOG_ERROR, "NS", "Primary SS with ID %d not found", primary_ss_id);
        return ERR_SERVER_DOWN;
    }
    
    int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ss_addr;
    ss_addr.sin_family = AF_INET;
    ss_addr.sin_port = htons(storage_servers[primary_ss_idx].nm_port);
    ss_addr.sin_addr.s_addr = inet_addr(storage_servers[primary_ss_idx].ip);

    if (connect(ss_sock, (struct sockaddr *)&ss_addr, sizeof(ss_addr)) < 0)
    {
        log_message(LOG_ERROR, "NS", "Failed to connect to primary SS %d at %s:%d", 
                    primary_ss_id, storage_servers[primary_ss_idx].ip, storage_servers[primary_ss_idx].nm_port);
        close(ss_sock);
        return ERR_CONNECTION_FAILED;
    }

    // Send CREATE command to primary SS
    Message msg = {0};
    msg.type = CMD_CREATE;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);

    send(ss_sock, &msg, sizeof(Message), 0);

    // Wait for response from primary
    Message response;
    recv(ss_sock, &response, sizeof(Message), 0);
    close(ss_sock);

    // If primary creation failed, abort
    if (response.error_code != SUCCESS)
    {
        log_message(LOG_ERROR, "NS", "Primary replica creation failed");
        return response.error_code;
    }

    // Asynchronously replicate to other storage servers (fire-and-forget)
    for (int i = 1; i < replica_count; i++)
    {
        int replica_ss_id = replica_servers[i];
        int replica_ss_idx = find_server_by_id(replica_ss_id);
        
        if (replica_ss_idx == -1)
        {
            log_message(LOG_WARN, "NS", "Replica SS with ID %d not found, skipping", replica_ss_id);
            continue;
        }

        log_message(LOG_DEBUG, "NS", "Asynchronously replicating to SS %d", replica_ss_id);

        // Create socket for replica
        int replica_sock = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in replica_addr;
        replica_addr.sin_family = AF_INET;
        replica_addr.sin_port = htons(storage_servers[replica_ss_idx].nm_port);
        replica_addr.sin_addr.s_addr = inet_addr(storage_servers[replica_ss_idx].ip);

        if (connect(replica_sock, (struct sockaddr *)&replica_addr, sizeof(replica_addr)) < 0)
        {
            log_message(LOG_WARN, "NS", "Failed to connect to replica SS %d (async)", replica_ss_id);
            close(replica_sock);
            continue; // Don't fail the whole operation
        }

        // Send CREATE command (don't wait for response - asynchronous)
        Message replica_msg = {0};
        replica_msg.type = CMD_CREATE;
        strcpy(replica_msg.filename, filename);
        strcpy(replica_msg.username, username);

        send(replica_sock, &replica_msg, sizeof(Message), 0);

        // Don't wait for response - fire and forget
        close(replica_sock);

        log_message(LOG_INFO, "NS", "Replicated file %s to SS %d (async)", filename, replica_ss_id);
    }

    // Add metadata with all replica locations
    add_file_metadata(filename, username, replica_servers, replica_count);

    return SUCCESS;
}

ErrorCode handle_delete_command(const char *filename, const char *username)
{
    log_message(LOG_INFO, "NS", "DELETE request: %s by %s", filename, username);

    // Check if user is owner (only owner can delete)
    if (!is_owner(filename, username))
    {
        return ERR_PERMISSION_DENIED;
    }

    // Find file metadata to get all replicas
    int file_index = hashmap_get(&file_map, filename);
    if (file_index == -1)
    {
        return ERR_FILE_NOT_FOUND;
    }

    pthread_mutex_lock(&file_lock);
    FileMetadata *file_meta = &files[file_index];
    int replica_count = file_meta->replica_count;
    int replica_servers[REPLICATION_FACTOR];

    // Copy replica info while holding lock
    for (int i = 0; i < replica_count; i++)
    {
        replica_servers[i] = file_meta->replica_servers[i];
    }
    pthread_mutex_unlock(&file_lock);

    log_message(LOG_INFO, "NS", "Deleting file %s from %d replicas", filename, replica_count);

    // Delete from all replicas (asynchronously)
    bool any_success = false;

    for (int i = 0; i < replica_count; i++)
    {
        int ss_id = replica_servers[i];
        int ss_idx = find_server_by_id(ss_id);
        
        if (ss_idx == -1)
        {
            log_message(LOG_WARN, "NS", "Replica SS %d not found, skipping delete", ss_id);
            continue;
        }

        // Check if SS is alive
        pthread_mutex_lock(&ss_lock);
        bool is_alive = storage_servers[ss_idx].is_alive;
        pthread_mutex_unlock(&ss_lock);

        if (!is_alive)
        {
            log_message(LOG_WARN, "NS", "Replica SS %d is DOWN, skipping delete", ss_id);
            continue;
        }

        // Connect to storage server
        int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in ss_addr;
        ss_addr.sin_family = AF_INET;
        ss_addr.sin_port = htons(storage_servers[ss_idx].nm_port);
        ss_addr.sin_addr.s_addr = inet_addr(storage_servers[ss_idx].ip);

        if (connect(ss_sock, (struct sockaddr *)&ss_addr, sizeof(ss_addr)) < 0)
        {
            log_message(LOG_WARN, "NS", "Failed to connect to SS %d for delete", ss_id);
            close(ss_sock);
            continue;
        }

        // Send DELETE command
        Message msg = {0};
        msg.type = CMD_DELETE;
        strcpy(msg.filename, filename);

        send(ss_sock, &msg, sizeof(Message), 0);

        Message response;
        recv(ss_sock, &response, sizeof(Message), 0);
        close(ss_sock);

        if (response.error_code == SUCCESS)
        {
            any_success = true;
            log_message(LOG_INFO, "NS", "Deleted file from SS %d", ss_id);
        }
        else
        {
            log_message(LOG_WARN, "NS", "Failed to delete from SS %d: error %d",
                        ss_id, response.error_code);
        }
    }

    // Remove metadata if at least one delete succeeded
    if (any_success)
    {
        remove_file_metadata(filename);
        return SUCCESS;
    }

    return ERR_SERVER_DOWN;
}
ErrorCode handle_read_command(const char *filename, const char *username, Message *response)
{
    log_message(LOG_INFO, "NS", "READ request: %s by %s", filename, username);

    // ========== CHECK FILE EXISTENCE FIRST ==========
    // This function checks cache first (O(1)), then HashMap if miss
    int primary_ss_id = find_storage_server_for_file(filename);
    
    if (primary_ss_id == -1)
    {
        return ERR_FILE_NOT_FOUND;  // File not found or SS down
    }
    // ================================================

    // Check read permission AFTER confirming file exists
    if (!has_read_access(filename, username))
    {
        return ERR_PERMISSION_DENIED;
    }

    // Now get all replicas for this file
    int file_index = hashmap_get(&file_map, filename);
    if (file_index == -1)
    {
        return ERR_FILE_NOT_FOUND;  // Should not happen, but safety check
    }

    pthread_mutex_lock(&file_lock);
    FileMetadata *file_meta = &files[file_index];
    int replica_count = file_meta->replica_count;
    int replica_servers[REPLICATION_FACTOR];

    // Copy replica info while holding lock
    for (int i = 0; i < replica_count; i++)
    {
        replica_servers[i] = file_meta->replica_servers[i];
    }
    pthread_mutex_unlock(&file_lock);

    // ========== OPTIMIZED: Try cached primary first ==========
    // find_storage_server_for_file() already verified primary_ss_id is alive
    int primary_ss_idx = find_server_by_id(primary_ss_id);
    
    if (primary_ss_idx != -1)
    {
        pthread_mutex_lock(&ss_lock);
        bool is_alive = storage_servers[primary_ss_idx].is_alive;
        pthread_mutex_unlock(&ss_lock);

        if (is_alive)
        {
            // Use primary replica (from cache)
            response->type = RESP_SS_INFO;
            strcpy(response->data, storage_servers[primary_ss_idx].ip);
            response->word_index = storage_servers[primary_ss_idx].client_port;

            log_message(LOG_INFO, "NS", "READ using cached primary replica on SS %d", primary_ss_id);
            return SUCCESS;
        }
        else
        {
            log_message(LOG_WARN, "NS", "Cached primary SS %d is DOWN, trying backups", primary_ss_id);
            // Invalidate cache since primary is now down
            cache_invalidate(&file_cache, filename);
        }
    }
    // ============================================================

    // Fallback: Try other replicas if primary failed
    for (int i = 0; i < replica_count; i++)
    {
        int ss_id = replica_servers[i];
        
        if (ss_id == primary_ss_id)
        {
            continue;  // Already tried primary above
        }
        
        int ss_idx = find_server_by_id(ss_id);
        
        if (ss_idx == -1)
        {
            log_message(LOG_WARN, "NS", "Replica SS %d not found, skipping", ss_id);
            continue;
        }

        pthread_mutex_lock(&ss_lock);
        bool is_alive = storage_servers[ss_idx].is_alive;
        pthread_mutex_unlock(&ss_lock);

        if (is_alive)
        {
            // Found an alive backup replica
            response->type = RESP_SS_INFO;
            strcpy(response->data, storage_servers[ss_idx].ip);
            response->word_index = storage_servers[ss_idx].client_port;

            log_message(LOG_INFO, "NS", "READ using backup replica on SS %d (failover)", ss_id);
            
            // Update cache with working backup
            cache_put(&file_cache, filename, ss_id);
            
            return SUCCESS;
        }
    }

    // No alive replicas found
    log_message(LOG_ERROR, "NS", "All replicas for file %s are DOWN", filename);
    return ERR_SERVER_DOWN;
}

void handle_view_command(const char *username, int flags, Message *response)
{
    log_message(LOG_INFO, "NS", "VIEW request by %s (flags: %d)", username, flags);

    pthread_mutex_lock(&file_lock);

    // Build list of files
    char *data_ptr = response->data;
    int remaining = MAX_BUFFER - 1;
    int written = 0;

    for (int i = 0; i < file_count; i++)
    {
        // Check if user has access (or -a flag for all files)
        bool has_access = (flags & FLAG_ALL); // -a flag shows all

        if (!has_access)
        {
            // Check if user is owner
            if (strcmp(files[i].owner, username) == 0)
            {
                has_access = true;
            }
            else
            {
                // Check read access
                for (int j = 0; j < files[i].read_count; j++)
                {
                    if (strcmp(files[i].read_users[j], username) == 0)
                    {
                        has_access = true;
                        break;
                    }
                }
            }
        }

        if (has_access)
        {
            int len;
            if (flags & FLAG_LONG)
            {
                // -l flag: detailed view
                // Format: filename|owner|access_time|size|words|chars
                len = snprintf(data_ptr, remaining, "%s|%s|%ld|%zu|%d|%d\n",
                               files[i].filename,
                               files[i].owner,
                               files[i].accessed_time,
                               files[i].file_size,
                               files[i].word_count,
                               files[i].char_count);
            }
            else
            {
                // Simple view
                len = snprintf(data_ptr, remaining, "%s\n", files[i].filename);
            }

            if (len > 0 && len < remaining)
            {
                data_ptr += len;
                remaining -= len;
                written += len;
            }
        }
    }

    pthread_mutex_unlock(&file_lock);

    response->data_length = written;
    response->type = RESP_DATA;
}
void handle_list_command(Message *response)
{
    log_message(LOG_INFO, "NS", "LIST users request");

    // Collect unique usernames from file ownership and access lists
    char unique_users[MAX_CLIENTS][MAX_USERNAME];
    int unique_count = 0;

    pthread_mutex_lock(&file_lock);

    // Get all users from file metadata (owners and users with access)
    for (int i = 0; i < file_count; i++)
    {
        // Add owner
        bool owner_exists = false;
        for (int j = 0; j < unique_count; j++)
        {
            if (strcmp(unique_users[j], files[i].owner) == 0)
            {
                owner_exists = true;
                break;
            }
        }
        if (!owner_exists && unique_count < MAX_CLIENTS)
        {
            strcpy(unique_users[unique_count], files[i].owner);
            unique_count++;
        }

        // Add read users
        for (int k = 0; k < files[i].read_count; k++)
        {
            bool exists = false;
            for (int j = 0; j < unique_count; j++)
            {
                if (strcmp(unique_users[j], files[i].read_users[k]) == 0)
                {
                    exists = true;
                    break;
                }
            }
            if (!exists && unique_count < MAX_CLIENTS)
            {
                strcpy(unique_users[unique_count], files[i].read_users[k]);
                unique_count++;
            }
        }

        // Add write users
        for (int k = 0; k < files[i].write_count; k++)
        {
            bool exists = false;
            for (int j = 0; j < unique_count; j++)
            {
                if (strcmp(unique_users[j], files[i].write_users[k]) == 0)
                {
                    exists = true;
                    break;
                }
            }
            if (!exists && unique_count < MAX_CLIENTS)
            {
                strcpy(unique_users[unique_count], files[i].write_users[k]);
                unique_count++;
            }
        }
    }

    pthread_mutex_unlock(&file_lock);

    // Build response with all unique users
    char *data_ptr = response->data;
    int remaining = MAX_BUFFER - 1;
    int written = 0;

    for (int i = 0; i < unique_count; i++)
    {
        int len = snprintf(data_ptr, remaining, "%s\n", unique_users[i]);
        if (len > 0 && len < remaining)
        {
            data_ptr += len;
            remaining -= len;
            written += len;
        }
    }

    response->data_length = written;
    response->type = RESP_DATA;
}
void handle_info_command(const char *filename, Message *response)
{
    log_message(LOG_INFO, "NS", "INFO request for file: %s", filename);

    pthread_mutex_lock(&file_lock);

    // Find file metadata
    FileMetadata *file = NULL;
    for (int i = 0; i < file_count; i++)
    {
        if (strcmp(files[i].filename, filename) == 0)
        {
            file = &files[i];
            break;
        }
    }

    if (file == NULL)
    {
        pthread_mutex_unlock(&file_lock);
        response->error_code = ERR_FILE_NOT_FOUND;
        return;
    }

    // Build detailed info response
    char *data_ptr = response->data;
    int remaining = MAX_BUFFER - 1;
    int written = 0;

    // Convert timestamps to readable format
    struct tm *tm_created = localtime(&file->created_time);
    struct tm *tm_modified = localtime(&file->modified_time);
    struct tm *tm_accessed = localtime(&file->accessed_time);

    char created_str[64], modified_str[64], accessed_str[64];
    strftime(created_str, sizeof(created_str), "%Y-%m-%d %H:%M:%S", tm_created);
    strftime(modified_str, sizeof(modified_str), "%Y-%m-%d %H:%M:%S", tm_modified);
    strftime(accessed_str, sizeof(accessed_str), "%Y-%m-%d %H:%M:%S", tm_accessed);

    // File name
    int len = snprintf(data_ptr, remaining, "--> File: %s\n", file->filename);
    data_ptr += len;
    remaining -= len;
    written += len;

    // Owner
    len = snprintf(data_ptr, remaining, "--> Owner: %s\n", file->owner);
    data_ptr += len;
    remaining -= len;
    written += len;

    // Created time
    len = snprintf(data_ptr, remaining, "--> Created: %s\n", created_str);
    data_ptr += len;
    remaining -= len;
    written += len;

    // Last Modified
    len = snprintf(data_ptr, remaining, "--> Last Modified: %s\n", modified_str);
    data_ptr += len;
    remaining -= len;
    written += len;

    // Size
    len = snprintf(data_ptr, remaining, "--> Size: %zu bytes\n", file->file_size);
    data_ptr += len;
    remaining -= len;
    written += len;

    // Access list
    len = snprintf(data_ptr, remaining, "--> Access: ");
    data_ptr += len;
    remaining -= len;
    written += len;

    // List read users
    for (int i = 0; i < file->read_count; i++)
    {
        if (i > 0)
        {
            len = snprintf(data_ptr, remaining, ", ");
            data_ptr += len;
            remaining -= len;
            written += len;
        }

        // Check if user has write access too
        bool has_write = false;
        for (int j = 0; j < file->write_count; j++)
        {
            if (strcmp(file->read_users[i], file->write_users[j]) == 0)
            {
                has_write = true;
                break;
            }
        }

        len = snprintf(data_ptr, remaining, "%s (%s)",
                       file->read_users[i],
                       has_write ? "RW" : "R");
        data_ptr += len;
        remaining -= len;
        written += len;
    }

    len = snprintf(data_ptr, remaining, "\n");
    data_ptr += len;
    remaining -= len;
    written += len;

    // Last accessed
    len = snprintf(data_ptr, remaining, "--> Last Accessed: %s by %s\n",
                   accessed_str, file->owner);
    data_ptr += len;
    remaining -= len;
    written += len;

    pthread_mutex_unlock(&file_lock);

    response->data_length = written;
    response->type = RESP_DATA;
}

// Add read access to user
ErrorCode add_read_access(const char *filename, const char *username, const char *target_user)
{
    log_message(LOG_INFO, "NS", "ADDACCESS -R: %s for %s by %s", filename, target_user, username);

    // Check if requester is owner
    // Check if requester is owner
    if (!is_owner(filename, username))
    {
        return ERR_PERMISSION_DENIED; // ← CHANGED
    }
    pthread_mutex_lock(&file_lock);

    // Find file
    FileMetadata *file = NULL;
    for (int i = 0; i < file_count; i++)
    {
        if (strcmp(files[i].filename, filename) == 0)
        {
            file = &files[i];
            break;
        }
    }

    if (file == NULL)
    {
        pthread_mutex_unlock(&file_lock);
        return ERR_FILE_NOT_FOUND;
    }

    // Check if user already has read access
    for (int i = 0; i < file->read_count; i++)
    {
        if (strcmp(file->read_users[i], target_user) == 0)
        {
            pthread_mutex_unlock(&file_lock);
            return SUCCESS; // Already has access
        }
    }

    // Add to read list
    if (file->read_count < MAX_ACCESS_USERS)
    {
        strcpy(file->read_users[file->read_count], target_user);
        file->read_count++;
        log_message(LOG_INFO, "NS", "Read access granted: %s to %s", filename, target_user);
    }
    else
    {
        pthread_mutex_unlock(&file_lock);
        return ERR_ACCESS_LIST_FULL;
    }

    // Save updated metadata (we still hold the lock)
    _save_file_metadata_internal(file);

    pthread_mutex_unlock(&file_lock);
    return SUCCESS;
}

// Add write access to user
ErrorCode add_write_access(const char *filename, const char *username, const char *target_user)
{
    log_message(LOG_INFO, "NS", "ADDACCESS -W: %s for %s by %s", filename, target_user, username);

    // Check if requester is owner
    // Check if requester is owner
    if (!is_owner(filename, username))
    {
        return ERR_PERMISSION_DENIED; // ← CHANGED
    }

    pthread_mutex_lock(&file_lock);

    // Find file
    FileMetadata *file = NULL;
    for (int i = 0; i < file_count; i++)
    {
        if (strcmp(files[i].filename, filename) == 0)
        {
            file = &files[i];
            break;
        }
    }

    if (file == NULL)
    {
        pthread_mutex_unlock(&file_lock);
        return ERR_FILE_NOT_FOUND;
    }

    // Add to write list (write access includes read)
    bool already_has_write = false;
    for (int i = 0; i < file->write_count; i++)
    {
        if (strcmp(file->write_users[i], target_user) == 0)
        {
            already_has_write = true;
            break;
        }
    }

    if (!already_has_write && file->write_count < MAX_ACCESS_USERS)
    {
        strcpy(file->write_users[file->write_count], target_user);
        file->write_count++;
    }

    // Also add to read list if not there
    bool already_has_read = false;
    for (int i = 0; i < file->read_count; i++)
    {
        if (strcmp(file->read_users[i], target_user) == 0)
        {
            already_has_read = true;
            break;
        }
    }

    if (!already_has_read && file->read_count < MAX_ACCESS_USERS)
    {
        strcpy(file->read_users[file->read_count], target_user);
        file->read_count++;
    }

    log_message(LOG_INFO, "NS", "Write access granted: %s to %s", filename, target_user);

    // Save updated metadata (we still hold the lock)
    _save_file_metadata_internal(file);

    pthread_mutex_unlock(&file_lock);
    return SUCCESS;
}

// Remove all access from user
ErrorCode remove_access(const char *filename, const char *username, const char *target_user)
{
    log_message(LOG_INFO, "NS", "REMACCESS: %s for %s by %s", filename, target_user, username);

    // Check if requester is owner
    // Check if requester is owner
    if (!is_owner(filename, username))
    {
        return ERR_PERMISSION_DENIED; // ← CHANGED
    }

    pthread_mutex_lock(&file_lock);

    // Find file
    FileMetadata *file = NULL;
    for (int i = 0; i < file_count; i++)
    {
        if (strcmp(files[i].filename, filename) == 0)
        {
            file = &files[i];
            break;
        }
    }

    if (file == NULL)
    {
        pthread_mutex_unlock(&file_lock);
        return ERR_FILE_NOT_FOUND;
    }

    // Remove from read list
    for (int i = 0; i < file->read_count; i++)
    {
        if (strcmp(file->read_users[i], target_user) == 0)
        {
            // Shift remaining users
            for (int j = i; j < file->read_count - 1; j++)
            {
                strcpy(file->read_users[j], file->read_users[j + 1]);
            }
            file->read_count--;
            break;
        }
    }

    // Remove from write list
    for (int i = 0; i < file->write_count; i++)
    {
        if (strcmp(file->write_users[i], target_user) == 0)
        {
            // Shift remaining users
            for (int j = i; j < file->write_count - 1; j++)
            {
                strcpy(file->write_users[j], file->write_users[j + 1]);
            }
            file->write_count--;
            break;
        }
    }

    log_message(LOG_INFO, "NS", "Access removed: %s from %s", filename, target_user);

    // Save updated metadata (we still hold the lock)
    _save_file_metadata_internal(file);

    pthread_mutex_unlock(&file_lock);

    return SUCCESS;
}
//=============================================================================
// CHECKPOINT MANAGEMENT
//=============================================================================

// Find checkpoint storage for a file (or create new)
FileCheckpoints* get_file_checkpoints(const char* filename) {
    for (int i = 0; i < checkpoint_file_count; i++) {
        if (strcmp(file_checkpoints[i].filename, filename) == 0) {
            return &file_checkpoints[i];
        }
    }
    
    // Create new checkpoint storage for this file
    if (checkpoint_file_count < MAX_FILES) {
        strcpy(file_checkpoints[checkpoint_file_count].filename, filename);
        file_checkpoints[checkpoint_file_count].checkpoint_count = 0;
        checkpoint_file_count++;
        return &file_checkpoints[checkpoint_file_count - 1];
    }
    
    return NULL;
}

// Save checkpoint to disk
void save_checkpoint_to_disk(const char* filename, const char* tag, const char* content, const char* username) {
    char checkpoint_dir[MAX_PATH];
    snprintf(checkpoint_dir, sizeof(checkpoint_dir), "./storage/checkpoints");
    
    // Create checkpoint directory if doesn't exist
    struct stat st = {0};
    if (stat(checkpoint_dir, &st) == -1) {
        mkdir(checkpoint_dir, 0755);
    }
    
    // Create file-specific directory
    char file_checkpoint_dir[MAX_PATH];
    snprintf(file_checkpoint_dir, sizeof(file_checkpoint_dir), "%s/%s", checkpoint_dir, filename);
    if (stat(file_checkpoint_dir, &st) == -1) {
        mkdir(file_checkpoint_dir, 0755);
    }
    
    // Save checkpoint content
    char checkpoint_path[MAX_PATH];
    snprintf(checkpoint_path, sizeof(checkpoint_path), "%s/%s.ckpt", file_checkpoint_dir, tag);
    
    FILE* fp = fopen(checkpoint_path, "w");
    if (fp != NULL) {
        fprintf(fp, "filename=%s\n", filename);
        fprintf(fp, "tag=%s\n", tag);
        fprintf(fp, "created_by=%s\n", username);
        fprintf(fp, "created_time=%ld\n", time(NULL));
        fprintf(fp, "---CONTENT---\n");
        fprintf(fp, "%s", content);
        fclose(fp);
        log_message(LOG_INFO, "NS", "Saved checkpoint %s for file %s", tag, filename);
    }
}

// Load checkpoint content from disk
ErrorCode load_checkpoint_from_disk(const char* filename, const char* tag, char* content) {
    char checkpoint_path[MAX_PATH];
    snprintf(checkpoint_path, sizeof(checkpoint_path), "./storage/checkpoints/%s/%s.ckpt", filename, tag);
    
    FILE* fp = fopen(checkpoint_path, "r");
    if (fp == NULL) {
        return ERR_CHECKPOINT_NOT_FOUND;
    }
    
    char line[MAX_BUFFER];
    bool in_content = false;
    content[0] = '\0';
    
    while (fgets(line, sizeof(line), fp)) {
        if (strcmp(line, "---CONTENT---\n") == 0) {
            in_content = true;
            continue;
        }
        
        if (in_content) {
            strcat(content, line);
        }
    }
    
    fclose(fp);
    return SUCCESS;
}

// List all checkpoints for a file
int list_checkpoints_from_disk(const char* filename, char* output) {
    char checkpoint_dir[MAX_PATH];
    snprintf(checkpoint_dir, sizeof(checkpoint_dir), "./storage/checkpoints/%s", filename);
    
    DIR* dir = opendir(checkpoint_dir);
    if (dir == NULL) {
        strcpy(output, "No checkpoints found for this file.\n");
        return 0;
    }
    
    struct dirent* entry;
    int count = 0;
    char temp[MAX_BUFFER] = "";
    
    strcat(temp, "Checkpoints for ");
    strcat(temp, filename);
    strcat(temp, ":\n");
    
    while ((entry = readdir(dir)) != NULL) {
        if (strstr(entry->d_name, ".ckpt") != NULL) {
            // Remove .ckpt extension
            char tag[MAX_FILENAME];
            strcpy(tag, entry->d_name);
            char* ext = strstr(tag, ".ckpt");
            if (ext) *ext = '\0';
            
            // Read checkpoint metadata
            char checkpoint_path[MAX_PATH];
            snprintf(checkpoint_path, sizeof(checkpoint_path), "%s/%s", checkpoint_dir, entry->d_name);
            
            FILE* fp = fopen(checkpoint_path, "r");
            if (fp != NULL) {
                char line[MAX_BUFFER];
                char created_by[MAX_USERNAME] = "";
                time_t created_time = 0;
                
                while (fgets(line, sizeof(line), fp)) {
                    if (strncmp(line, "created_by=", 11) == 0) {
                        sscanf(line, "created_by=%s", created_by);
                    } else if (strncmp(line, "created_time=", 13) == 0) {
                        sscanf(line, "created_time=%ld", &created_time);
                    } else if (strcmp(line, "---CONTENT---\n") == 0) {
                        break;
                    }
                }
                fclose(fp);
                
                struct tm* tm_created = localtime(&created_time);
                char time_str[64];
                strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", tm_created);
                
                char entry_line[256];
                snprintf(entry_line, sizeof(entry_line), "  [%d] %s (by %s, %s)\n", 
                        count + 1, tag, created_by, time_str);
                strcat(temp, entry_line);
                count++;
            }
        }
    }
    
    closedir(dir);
    
    if (count == 0) {
        strcpy(output, "No checkpoints found for this file.\n");
    } else {
        strcpy(output, temp);
    }
    
    return count;
}

//=============================================================================
// ACCESS REQUEST HANDLERS
//=============================================================================

// Handle REQUEST ACCESS command
ErrorCode handle_request_access(const char *filename, const char *requester,
                                bool request_read, bool request_write)
{
    log_message(LOG_INFO, "NS", "ACCESS REQUEST: %s wants access to %s (R:%d W:%d)",
               requester, filename, request_read, request_write);
    
    // Check if file exists
    int file_index = hashmap_get(&file_map, filename);
    if (file_index == -1) {
        return ERR_FILE_NOT_FOUND;
    }
    
    pthread_mutex_lock(&file_lock);
    char owner[MAX_USERNAME];
    strcpy(owner, files[file_index].owner);
    pthread_mutex_unlock(&file_lock);
    
    // Check if requester is already the owner
    if (strcmp(owner, requester) == 0) {
        return ERR_ALREADY_OWNER;
    }
    
    // Check if requester already has the access they're requesting
    if (request_read && has_read_access(filename, requester)) {
        return ERR_ALREADY_HAS_ACCESS;
    }
    if (request_write && has_write_access(filename, requester)) {
        return ERR_ALREADY_HAS_ACCESS;
    }
    
    pthread_mutex_lock(&request_lock);
    
    // Check if request already exists (and is pending)
    for (int i = 0; i < request_count; i++) {
        if (strcmp(access_requests[i].filename, filename) == 0 &&
            strcmp(access_requests[i].requester, requester) == 0 &&
            access_requests[i].pending) {
            // Update existing request
            access_requests[i].request_read = request_read;
            access_requests[i].request_write = request_write;
            access_requests[i].request_time = time(NULL);
            
            pthread_mutex_unlock(&request_lock);
            log_message(LOG_INFO, "NS", "Updated existing access request");
            return SUCCESS;
        }
    }
    
    // Create new request
    if (request_count >= MAX_ACCESS_REQUESTS) {
        pthread_mutex_unlock(&request_lock);
        return ERR_REQUEST_QUEUE_FULL;
    }
    
    AccessRequest *req = &access_requests[request_count];
    strcpy(req->filename, filename);
    strcpy(req->requester, requester);
    strcpy(req->owner, owner);
    req->request_read = request_read;
    req->request_write = request_write;
    req->request_time = time(NULL);
    req->pending = true;
    request_count++;
    
    pthread_mutex_unlock(&request_lock);
    
    log_message(LOG_INFO, "NS", "Access request created: %s → %s (pending)",
               requester, filename);
    
    return SUCCESS;
}

// Handle VIEW REQUESTS command (for file owner)
void handle_view_requests(const char *username, Message *response)
{
    log_message(LOG_INFO, "NS", "VIEW REQUESTS by %s", username);
    
    pthread_mutex_lock(&request_lock);
    
    char *data_ptr = response->data;
    int remaining = MAX_BUFFER - 1;
    int found = 0;
    
    // Find all pending requests for files owned by this user
    for (int i = 0; i < request_count; i++) {
        if (access_requests[i].pending &&
            strcmp(access_requests[i].owner, username) == 0) {
            
            // Format: filename|requester|type|timestamp
            time_t ago = time(NULL) - access_requests[i].request_time;
            
            char access_type[16];
            if (access_requests[i].request_read && access_requests[i].request_write) {
                strcpy(access_type, "R+W");
            } else if (access_requests[i].request_write) {
                strcpy(access_type, "WRITE");
            } else {
                strcpy(access_type, "READ");
            }
            
            int len = snprintf(data_ptr, remaining, "%s|%s|%s|%ld\n",
                             access_requests[i].filename,
                             access_requests[i].requester,
                             access_type,
                             ago);
            
            if (len > 0 && len < remaining) {
                data_ptr += len;
                remaining -= len;
                found++;
            }
        }
    }
    
    pthread_mutex_unlock(&request_lock);
    
    response->data_length = strlen(response->data);
    response->error_code = SUCCESS;
    response->type = RESP_DATA;
    
    log_message(LOG_INFO, "NS", "Found %d pending requests for %s", found, username);
}

// Handle APPROVE REQUEST command
ErrorCode handle_approve_request(const char *filename, const char *requester,
                                const char *owner)
{
    log_message(LOG_INFO, "NS", "APPROVE REQUEST: %s → %s by owner %s",
               requester, filename, owner);
    
    // Verify that the approver is actually the owner
    if (!is_owner(filename, owner)) {
        return ERR_NOT_OWNER;
    }
    
    pthread_mutex_lock(&request_lock);
    
    // Find the pending request
    bool found = false;
    AccessRequest *req = NULL;
    
    for (int i = 0; i < request_count; i++) {
        if (strcmp(access_requests[i].filename, filename) == 0 &&
            strcmp(access_requests[i].requester, requester) == 0 &&
            access_requests[i].pending) {
            req = &access_requests[i];
            found = true;
            break;
        }
    }
    
    if (!found) {
        pthread_mutex_unlock(&request_lock);
        return ERR_REQUEST_NOT_FOUND;
    }
    
    // Grant the requested access
    ErrorCode result = SUCCESS;
    
    if (req->request_read) {
        result = add_read_access(filename, owner, requester);
    }
    
    if (result == SUCCESS && req->request_write) {
        result = add_write_access(filename, owner, requester);
    }
    
    if (result == SUCCESS) {
        // Mark request as handled (no longer pending)
        req->pending = false;
        log_message(LOG_INFO, "NS", "Access granted: %s can now access %s",
                   requester, filename);
    }
    
    pthread_mutex_unlock(&request_lock);
    
    return result;
}

// Handle DENY REQUEST command
ErrorCode handle_deny_request(const char *filename, const char *requester,
                              const char *owner)
{
    log_message(LOG_INFO, "NS", "DENY REQUEST: %s → %s by owner %s",
               requester, filename, owner);
    
    // Verify that the denier is actually the owner
    if (!is_owner(filename, owner)) {
        return ERR_NOT_OWNER;
    }
    
    pthread_mutex_lock(&request_lock);
    
    // Find the pending request
    bool found = false;
    
    for (int i = 0; i < request_count; i++) {
        if (strcmp(access_requests[i].filename, filename) == 0 &&
            strcmp(access_requests[i].requester, requester) == 0 &&
            access_requests[i].pending) {
            // Mark as denied (no longer pending)
            access_requests[i].pending = false;
            found = true;
            
            log_message(LOG_INFO, "NS", "Access denied: %s cannot access %s",
                       requester, filename);
            break;
        }
    }
    
    pthread_mutex_unlock(&request_lock);
    
    return found ? SUCCESS : ERR_REQUEST_NOT_FOUND;
}

//=============================================================================
// CLIENT HANDLER
//=============================================================================

void *handle_client_thread(void *arg)
{
    int client_sock = *(int *)arg;
    free(arg);

    // Get client IP and port for logging
    struct sockaddr_in client_addr;
    socklen_t addr_len = sizeof(client_addr);
    getpeername(client_sock, (struct sockaddr *)&client_addr, &addr_len);
    char client_ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, INET_ADDRSTRLEN);
    int client_port = ntohs(client_addr.sin_port);

    Message msg;
    int bytes = recv(client_sock, &msg, sizeof(Message), 0);

    if (bytes <= 0)
    {
        close(client_sock);
        return NULL;
    }

    // Register user when they send first command
    if (strlen(msg.username) > 0)
    {
        register_user(msg.username);
    }

    // Log incoming request
    log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                  "REQUEST", msg.filename);

    Message response = {0};
    response.type = RESP_SUCCESS;

    // Handle command
    switch (msg.type)
    {
    case CMD_CREATE:
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "CREATE", msg.filename);
        response.error_code = handle_create_command(msg.filename, msg.username);
        if (response.error_code == SUCCESS)
        {
            log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                          "CREATE_ACK", "SUCCESS");
        }
        else
        {
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "CREATE_ACK", get_error_message(response.error_code));
        }
        break;

    case CMD_DELETE:
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "DELETE", msg.filename);
        response.error_code = handle_delete_command(msg.filename, msg.username);
        if (response.error_code == SUCCESS)
        {
            log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                          "DELETE_ACK", "SUCCESS");
        }
        else
        {
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "DELETE_ACK", get_error_message(response.error_code));
        }
        break;

    case CMD_READ:
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "READ", msg.filename);
        response.error_code = handle_read_command(msg.filename, msg.username, &response);
        if (response.error_code == SUCCESS)
        {
            log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                          "READ_RESPONSE", "SS_INFO_SENT");
        }
        else
        {
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "READ_RESPONSE", get_error_message(response.error_code));
        }
        break;

    case CMD_VIEW:
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "VIEW", msg.flags & FLAG_ALL ? "ALL" : "USER");
        response.error_code = SUCCESS;
        handle_view_command(msg.username, msg.flags, &response);
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "VIEW_RESPONSE", "SUCCESS");
        break;

    case CMD_LIST:
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "LIST", "USERS");
        response.error_code = SUCCESS;
        handle_list_command(&response);
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "LIST_RESPONSE", "SUCCESS");
        break;

    case CMD_INFO:
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "INFO", msg.filename);
        handle_info_command(msg.filename, &response);
        if (response.error_code == SUCCESS)
        {
            log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                          "INFO_RESPONSE", "SUCCESS");
        }
        else
        {
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "INFO_RESPONSE", get_error_message(response.error_code));
        }
        break;

    case CMD_ADDACCESS:
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "ADDACCESS", msg.filename);
        if (msg.flags & ACCESS_READ)
        {
            response.error_code = add_read_access(msg.filename, msg.username, msg.target_user);
        }
        else if (msg.flags & ACCESS_WRITE)
        {
            response.error_code = add_write_access(msg.filename, msg.username, msg.target_user);
        }
        else
        {
            response.error_code = ERR_INVALID_COMMAND;
        }
        if (response.error_code == SUCCESS)
        {
            log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                          "ADDACCESS_ACK", "SUCCESS");
        }
        else
        {
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "ADDACCESS_ACK", get_error_message(response.error_code));
        }
        break;

    case CMD_REMACCESS:
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "REMACCESS", msg.filename);
        response.error_code = remove_access(msg.filename, msg.username, msg.target_user);
        if (response.error_code == SUCCESS)
        {
            log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                          "REMACCESS_ACK", "SUCCESS");
        }
        else
        {
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "REMACCESS_ACK", get_error_message(response.error_code));
        }
        break;

    case CMD_UNDO:
    {
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "UNDO", msg.filename);

        if (!check_file_exists(msg.filename))
        {
            response.error_code = ERR_FILE_NOT_FOUND;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "UNDO_RESPONSE", "FILE_NOT_FOUND");
            break;
        }

        if (!has_write_access(msg.filename, msg.username))
        {
            response.error_code = ERR_NO_WRITE_ACCESS;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "UNDO_RESPONSE", "NO_WRITE_ACCESS");
            break;
        }

        int undo_ss_id = find_storage_server_for_file(msg.filename);
        if (undo_ss_id < 0)
        {
            response.error_code = ERR_FILE_NOT_FOUND;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "UNDO_RESPONSE", "FILE_NOT_FOUND");
            break;
        }

        int undo_ss_idx = find_server_by_id(undo_ss_id);
        if (undo_ss_idx == -1)
        {
            response.error_code = ERR_SERVER_DOWN;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "UNDO_RESPONSE", "SERVER_NOT_FOUND");
            break;
        }

        response.type = RESP_SS_INFO;
        strcpy(response.data, storage_servers[undo_ss_idx].ip);
        response.word_index = storage_servers[undo_ss_idx].client_port;
        response.error_code = SUCCESS;

        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "UNDO_RESPONSE", "SS_INFO_SENT");
        break;
    }

    case CMD_EXEC:
    {
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "EXEC", msg.filename);

        if (!has_read_access(msg.filename, msg.username))
        {
            response.error_code = ERR_PERMISSION_DENIED;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "EXEC_RESPONSE", "PERMISSION_DENIED");
            break;
        }

        int exec_ss_id = find_storage_server_for_file(msg.filename);
        if (exec_ss_id < 0)
        {
            response.error_code = ERR_FILE_NOT_FOUND;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "EXEC_RESPONSE", "FILE_NOT_FOUND");
            break;
        }

        int exec_ss_idx = find_server_by_id(exec_ss_id);
        if (exec_ss_idx == -1)
        {
            response.error_code = ERR_SERVER_DOWN;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "EXEC_RESPONSE", "SERVER_NOT_FOUND");
            break;
        }

        // Connect to Storage Server to read file
        int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in ss_addr;
        ss_addr.sin_family = AF_INET;
        ss_addr.sin_port = htons(storage_servers[exec_ss_idx].client_port);
        ss_addr.sin_addr.s_addr = inet_addr(storage_servers[exec_ss_idx].ip);

        if (connect(ss_sock, (struct sockaddr *)&ss_addr, sizeof(ss_addr)) < 0)
        {
            response.error_code = ERR_CONNECTION_FAILED;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "EXEC_RESPONSE", "SS_CONNECTION_FAILED");
            close(ss_sock);
            break;
        }

        Message ss_msg = {0};
        ss_msg.type = CMD_READ;
        strcpy(ss_msg.filename, msg.filename);

        send(ss_sock, &ss_msg, sizeof(Message), 0);

        Message ss_response;
        recv(ss_sock, &ss_response, sizeof(Message), 0);
        close(ss_sock);

        if (ss_response.error_code != SUCCESS)
        {
            response.error_code = ss_response.error_code;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "EXEC_RESPONSE", get_error_message(ss_response.error_code));
            break;
        }

        // Parse and execute script
        char script[MAX_BUFFER] = "";
        char *token = strtok(ss_response.data, ".");
        bool first = true;

        while (token != NULL)
        {
            while (*token == ' ')
                token++;
            if (strlen(token) > 0)
            {
                if (!first)
                {
                    strcat(script, "\n");
                }
                strcat(script, token);
                first = false;
            }
            token = strtok(NULL, ".");
        }

        if (strlen(script) == 0)
        {
            strcpy(script, ss_response.data);
        }

        FILE *pipe = popen(script, "r");
        if (!pipe)
        {
            response.error_code = ERR_EXEC_FAILED;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "EXEC_RESPONSE", "EXECUTION_FAILED");
            break;
        }

        char output[MAX_BUFFER] = "";
        char line[256];
        while (fgets(line, sizeof(line), pipe) != NULL)
        {
            if (strlen(output) + strlen(line) < MAX_BUFFER - 1)
            {
                strcat(output, line);
            }
        }

        int status = pclose(pipe);
        if (status == -1)
        {
            response.error_code = ERR_EXEC_FAILED;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "EXEC_RESPONSE", "EXECUTION_FAILED");
            break;
        }

        strcpy(response.data, output);
        response.data_length = strlen(output);
        response.error_code = SUCCESS;
        response.type = RESP_DATA;

        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "EXEC_RESPONSE", "SUCCESS");
        break;
    }
    case CMD_SS_HEARTBEAT:
    {
        int ss_id = msg.word_index; // SS sends its ID

        pthread_mutex_lock(&ss_lock);

        // Find SS by ID (not by index)
        bool found = false;
        for (int i = 0; i < storage_server_count; i++)
        {
            if (storage_servers[i].id == ss_id)
            {
                storage_servers[i].last_heartbeat = time(NULL);
                storage_servers[i].is_alive = true;

                log_message(LOG_DEBUG, "NS", "Heartbeat received from SS %d", ss_id);

                response.error_code = SUCCESS;
                found = true;
                break;
            }
        }

        if (!found)
        {
            log_message(LOG_WARN, "NS", "Heartbeat from unknown SS %d", ss_id);
            response.error_code = ERR_INVALID_COMMAND;
        }

        pthread_mutex_unlock(&ss_lock);
        break;
    }
    case CMD_NOTIFY_WRITE:
    {
        // Storage server notifies that a write has been completed
        // Enqueue file for asynchronous replication
        log_message(LOG_INFO, "NS", "Write notification for file: %s from SS %d",
                    msg.filename, msg.word_index);

        int primary_ss_id = msg.word_index; // SS sends its ID
        // Parse optional metadata sent by SS in msg.data (format: "<size>:<modified_unix>:<words>:<chars>")
        if (strlen(msg.data) > 0)
        {
            size_t new_size = 0;
            long new_mtime = 0;
            int new_words = 0;
            int new_chars = 0;
            int parsed = sscanf(msg.data, "%zu:%ld:%d:%d", &new_size, &new_mtime, &new_words, &new_chars);
            if (parsed >= 2)
            {
                pthread_mutex_lock(&file_lock);
                int file_index = hashmap_get(&file_map, msg.filename);
                if (file_index != -1)
                {
                    files[file_index].file_size = new_size;
                    files[file_index].modified_time = (time_t)new_mtime;
                    files[file_index].accessed_time = time(NULL);
                    if (parsed >= 4)
                    {
                        files[file_index].word_count = new_words;
                        files[file_index].char_count = new_chars;
                    }
                    // Save updated metadata to disk
                    _save_file_metadata_internal(&files[file_index]);
                    log_message(LOG_INFO, "NS", "Updated metadata for %s: size=%zu, mtime=%ld, words=%d, chars=%d",
                                msg.filename, new_size, new_mtime, new_words, new_chars);
                }
                pthread_mutex_unlock(&file_lock);
            }
        }

        // Enqueue replication task so backups get the latest data
        enqueue_replication(msg.filename, primary_ss_id);

        response.error_code = SUCCESS;
        break;
    }
case CMD_CHECKPOINT:
    {
        log_message(LOG_INFO, "NS", "CHECKPOINT request: %s tag=%s by %s", 
                   msg.filename, msg.checkpoint_tag, msg.username);
        
        // Check if user has write access
        if (!has_write_access(msg.filename, msg.username)) {
            response.error_code = ERR_NO_WRITE_ACCESS;
            break;
        }
        
        // Get file content from storage server
        int ss_id = find_storage_server_for_file(msg.filename);
        if (ss_id < 0) {
            response.error_code = ERR_FILE_NOT_FOUND;
            break;
        }
        
        int ss_idx = find_server_by_id(ss_id);
        if (ss_idx == -1) {
            response.error_code = ERR_SERVER_DOWN;
            break;
        }
        
        // Connect to storage server and read file
        int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in ss_addr;
        ss_addr.sin_family = AF_INET;
        ss_addr.sin_port = htons(storage_servers[ss_idx].client_port);
        ss_addr.sin_addr.s_addr = inet_addr(storage_servers[ss_idx].ip);
        
        if (connect(ss_sock, (struct sockaddr*)&ss_addr, sizeof(ss_addr)) < 0) {
            response.error_code = ERR_SERVER_DOWN;
            close(ss_sock);
            break;
        }
        
        Message read_msg = {0};
        read_msg.type = CMD_READ;
        strcpy(read_msg.filename, msg.filename);
        strcpy(read_msg.username, msg.username);
        
        send(ss_sock, &read_msg, sizeof(Message), 0);
        
        Message read_response;
        recv(ss_sock, &read_response, sizeof(Message), 0);
        close(ss_sock);
        
        if (read_response.error_code != SUCCESS) {
            response.error_code = read_response.error_code;
            break;
        }
        
        // Save checkpoint
        pthread_mutex_lock(&checkpoint_lock);
        
        FileCheckpoints* fc = get_file_checkpoints(msg.filename);
        if (fc == NULL) {
            pthread_mutex_unlock(&checkpoint_lock);
            response.error_code = ERR_UNKNOWN;
            break;
        }
        
        // Check if checkpoint tag already exists
        bool tag_exists = false;
        for (int i = 0; i < fc->checkpoint_count; i++) {
            if (strcmp(fc->checkpoints[i].tag, msg.checkpoint_tag) == 0) {
                tag_exists = true;
                // Update existing checkpoint
                strcpy(fc->checkpoints[i].content, read_response.data);
                fc->checkpoints[i].created_time = time(NULL);
                strcpy(fc->checkpoints[i].created_by, msg.username);
                break;
            }
        }
        
        if (!tag_exists) {
            // Add new checkpoint
            if (fc->checkpoint_count >= MAX_CHECKPOINTS_PER_FILE) {
                pthread_mutex_unlock(&checkpoint_lock);
                response.error_code = ERR_UNKNOWN;
                strcpy(response.data, "Maximum checkpoints reached for this file");
                break;
            }
            
            strcpy(fc->checkpoints[fc->checkpoint_count].filename, msg.filename);
            strcpy(fc->checkpoints[fc->checkpoint_count].tag, msg.checkpoint_tag);
            strcpy(fc->checkpoints[fc->checkpoint_count].content, read_response.data);
            fc->checkpoints[fc->checkpoint_count].created_time = time(NULL);
            strcpy(fc->checkpoints[fc->checkpoint_count].created_by, msg.username);
            fc->checkpoint_count++;
        }
        
        // Save to disk
        save_checkpoint_to_disk(msg.filename, msg.checkpoint_tag, read_response.data, msg.username);
        
        pthread_mutex_unlock(&checkpoint_lock);
        
        response.error_code = SUCCESS;
        snprintf(response.data, sizeof(response.data), 
                "Checkpoint '%s' created for %s", msg.checkpoint_tag, msg.filename);
        break;
    }
    
    case CMD_VIEWCHECKPOINT:
    {
        log_message(LOG_INFO, "NS", "VIEWCHECKPOINT request: %s tag=%s by %s", 
                   msg.filename, msg.checkpoint_tag, msg.username);
        
        // Check if user has read access
        if (!has_read_access(msg.filename, msg.username)) {
            response.error_code = ERR_NO_READ_ACCESS;
            break;
        }
        
        // Load checkpoint from disk
        char checkpoint_content[MAX_BUFFER];
        ErrorCode result = load_checkpoint_from_disk(msg.filename, msg.checkpoint_tag, checkpoint_content);
        
        if (result != SUCCESS) {
            response.error_code = result;
            strcpy(response.data, "Checkpoint not found");
            break;
        }
        
        response.error_code = SUCCESS;
        strcpy(response.data, checkpoint_content);
        response.data_length = strlen(checkpoint_content);
        break;
    }
    
    case CMD_REVERT:
    {
        log_message(LOG_INFO, "NS", "REVERT request: %s to tag=%s by %s", 
                   msg.filename, msg.checkpoint_tag, msg.username);
        
        // Check if user has write access
        if (!has_write_access(msg.filename, msg.username)) {
            response.error_code = ERR_NO_WRITE_ACCESS;
            break;
        }
        
        // Load checkpoint content
        char checkpoint_content[MAX_BUFFER];
        ErrorCode result = load_checkpoint_from_disk(msg.filename, msg.checkpoint_tag, checkpoint_content);
        
        if (result != SUCCESS) {
            response.error_code = result;
            strcpy(response.data, "Checkpoint not found");
            break;
        }
        
        // Write checkpoint content to all replicas
        int file_index = hashmap_get(&file_map, msg.filename);
        if (file_index == -1) {
            response.error_code = ERR_FILE_NOT_FOUND;
            break;
        }
        
        pthread_mutex_lock(&file_lock);
        int replica_count = files[file_index].replica_count;
        int replica_servers[REPLICATION_FACTOR];
        for (int i = 0; i < replica_count; i++) {
            replica_servers[i] = files[file_index].replica_servers[i];
        }
        pthread_mutex_unlock(&file_lock);
        
        // Write to all replicas
        bool any_success = false;
        for (int i = 0; i < replica_count; i++) {
            int ss_idx = find_server_by_id(replica_servers[i]);
            if (ss_idx == -1) continue;
            
            int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
            struct sockaddr_in ss_addr;
            ss_addr.sin_family = AF_INET;
            ss_addr.sin_port = htons(storage_servers[ss_idx].nm_port);
            ss_addr.sin_addr.s_addr = inet_addr(storage_servers[ss_idx].ip);
            
            if (connect(ss_sock, (struct sockaddr*)&ss_addr, sizeof(ss_addr)) < 0) {
                close(ss_sock);
                continue;
            }
            
            // Delete old file first
            Message delete_msg = {0};
            delete_msg.type = CMD_DELETE;
            strcpy(delete_msg.filename, msg.filename);
            send(ss_sock, &delete_msg, sizeof(Message), 0);
            
            Message delete_resp;
            recv(ss_sock, &delete_resp, sizeof(Message), 0);
            close(ss_sock);
            
            // Create new file with checkpoint content
            ss_sock = socket(AF_INET, SOCK_STREAM, 0);
            if (connect(ss_sock, (struct sockaddr*)&ss_addr, sizeof(ss_addr)) < 0) {
                close(ss_sock);
                continue;
            }
            
            Message create_msg = {0};
            create_msg.type = CMD_CREATE;
            strcpy(create_msg.filename, msg.filename);
            strcpy(create_msg.username, msg.username);
            send(ss_sock, &create_msg, sizeof(Message), 0);
            
            Message create_resp;
            recv(ss_sock, &create_resp, sizeof(Message), 0);
            close(ss_sock);
            
            if (create_resp.error_code != SUCCESS) continue;
            
            // Write checkpoint content (simplified - you may need proper WRITE flow)
            // For now, directly write to file via system call
            char filepath[MAX_PATH];
            snprintf(filepath, sizeof(filepath), "./storage/server%d/files/%s", 
                    replica_servers[i], msg.filename);
            
            FILE* fp = fopen(filepath, "w");
            if (fp != NULL) {
                fwrite(checkpoint_content, 1, strlen(checkpoint_content), fp);
                fclose(fp);
                any_success = true;
            }
        }
        
        if (any_success) {
            response.error_code = SUCCESS;
            snprintf(response.data, sizeof(response.data), 
                    "File %s reverted to checkpoint '%s'", msg.filename, msg.checkpoint_tag);
        } else {
            response.error_code = ERR_SERVER_DOWN;
        }
        break;
    }
    
    case CMD_LISTCHECKPOINTS:
    {
        log_message(LOG_INFO, "NS", "LISTCHECKPOINTS request: %s by %s", 
                   msg.filename, msg.username);
        
        // Check if user has read access
        if (!has_read_access(msg.filename, msg.username)) {
            response.error_code = ERR_NO_READ_ACCESS;
            break;
        }
        
        char checkpoint_list[MAX_BUFFER];
        list_checkpoints_from_disk(msg.filename, checkpoint_list);
        
        response.error_code = SUCCESS;
        strcpy(response.data, checkpoint_list);
        response.data_length = strlen(checkpoint_list);
        break;
    }
    
    case CMD_REQUESTACCESS:
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                     "REQUESTACCESS", msg.filename);
        response.error_code = handle_request_access(msg.filename, msg.username,
                                                    msg.flags & ACCESS_READ,
                                                    msg.flags & ACCESS_WRITE);
        if (response.error_code == SUCCESS) {
            strcpy(response.data, "Access request sent successfully");
            log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                         "REQUESTACCESS_ACK", "SUCCESS");
        } else {
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                         "REQUESTACCESS_ACK", get_error_message(response.error_code));
        }
        break;
    
    case CMD_VIEWREQUESTS:
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                     "VIEWREQUESTS", "");
        handle_view_requests(msg.username, &response);
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                     "VIEWREQUESTS_RESPONSE", "SUCCESS");
        break;
    
    case CMD_APPROVEREQUEST:
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                     "APPROVEREQUEST", msg.filename);
        response.error_code = handle_approve_request(msg.filename,
                                                     msg.target_user,
                                                     msg.username);
        if (response.error_code == SUCCESS) {
            snprintf(response.data, sizeof(response.data),
                    "Access granted to %s for %s", msg.target_user, msg.filename);
            log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                         "APPROVEREQUEST_ACK", "SUCCESS");
        } else {
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                         "APPROVEREQUEST_ACK", get_error_message(response.error_code));
        }
        break;
    
    case CMD_DENYREQUEST:
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                     "DENYREQUEST", msg.filename);
        response.error_code = handle_deny_request(msg.filename,
                                                  msg.target_user,
                                                  msg.username);
        if (response.error_code == SUCCESS) {
            snprintf(response.data, sizeof(response.data),
                    "Access request denied for %s", msg.target_user);
            log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                         "DENYREQUEST_ACK", "SUCCESS");
        } else {
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                         "DENYREQUEST_ACK", get_error_message(response.error_code));
        }
        break;

    case CMD_STREAM:
    {
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "STREAM", msg.filename);

        if (!has_read_access(msg.filename, msg.username))
        {
            response.error_code = ERR_NO_READ_ACCESS;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "STREAM_RESPONSE", "NO_READ_ACCESS");
            break;
        }

        int stream_ss_id = find_storage_server_for_file(msg.filename);
        if (stream_ss_id < 0)
        {
            response.error_code = ERR_FILE_NOT_FOUND;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "STREAM_RESPONSE", "FILE_NOT_FOUND");
            break;
        }

        int stream_ss_idx = find_server_by_id(stream_ss_id);
        if (stream_ss_idx == -1)
        {
            response.error_code = ERR_SERVER_DOWN;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "STREAM_RESPONSE", "SERVER_NOT_FOUND");
            break;
        }

        response.type = RESP_SS_INFO;
        strcpy(response.data, storage_servers[stream_ss_idx].ip);
        response.word_index = storage_servers[stream_ss_idx].client_port;
        response.error_code = SUCCESS;

        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "STREAM_RESPONSE", "SS_INFO_SENT");
        break;
    }
    case CMD_WRITE:
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "WRITE", msg.filename);

        if (!has_write_access(msg.filename, msg.username))
        {
            response.error_code = ERR_NO_WRITE_ACCESS;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "WRITE_RESPONSE", "NO_WRITE_ACCESS");
            break;
        }

        int ss_id = find_storage_server_for_file(msg.filename);
        if (ss_id < 0)
        {
            response.error_code = ERR_FILE_NOT_FOUND;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "WRITE_RESPONSE", "FILE_NOT_FOUND");
            break;
        }

        int ss_idx = find_server_by_id(ss_id);
        if (ss_idx == -1)
        {
            response.error_code = ERR_SERVER_DOWN;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "WRITE_RESPONSE", "SERVER_NOT_FOUND");
            break;
        }

        response.type = RESP_SS_INFO;
        strcpy(response.data, storage_servers[ss_idx].ip);
        response.word_index = storage_servers[ss_idx].client_port;
        response.error_code = SUCCESS;

        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "WRITE_RESPONSE", "SS_INFO_SENT");
        break;

    // BONUS: Unique factor - who is editing
    case CMD_WHOISEDITING:
    {
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "WHOISEDITING", msg.filename);
        
        // Check file exists and user has access
        if (!check_file_exists(msg.filename))
        {
            response.error_code = ERR_FILE_NOT_FOUND;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "WHOISEDITING_RESPONSE", "FILE_NOT_FOUND");
            break;
        }
        
        if (!has_read_access(msg.filename, msg.username))
        {
            response.error_code = ERR_PERMISSION_DENIED;
            log_operation(LOG_ERROR, "NS", client_ip, client_port, msg.username,
                          "WHOISEDITING_RESPONSE", "PERMISSION_DENIED");
            break;
        }

        // Connect to SS to get lock info
        int ss_id = find_storage_server_for_file(msg.filename);
        if (ss_id < 0)
        {
            response.error_code = ERR_FILE_NOT_FOUND;
            break;
        }

        int ss_idx = find_server_by_id(ss_id);
        if (ss_idx == -1)
        {
            response.error_code = ERR_SERVER_DOWN;
            break;
        }
        
        int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in ss_addr;
        ss_addr.sin_family = AF_INET;
        ss_addr.sin_port = htons(storage_servers[ss_idx].client_port);
        ss_addr.sin_addr.s_addr = inet_addr(storage_servers[ss_idx].ip);

        if (connect(ss_sock, (struct sockaddr *)&ss_addr, sizeof(ss_addr)) < 0)
        {
            response.error_code = ERR_CONNECTION_FAILED;
            close(ss_sock);
            break;
        }

        // Forward WHOISEDITING request to SS
        Message ss_msg = msg;
        send(ss_sock, &ss_msg, sizeof(Message), 0);
        
        Message ss_response;
        recv(ss_sock, &ss_response, sizeof(Message), 0);
        close(ss_sock);

        response = ss_response;
        
        log_operation(LOG_INFO, "NS", client_ip, client_port, msg.username,
                      "WHOISEDITING_RESPONSE", "SUCCESS");
        break;
    }

    default:
        log_operation(LOG_WARN, "NS", client_ip, client_port, msg.username,
                      "UNKNOWN_COMMAND", "INVALID");
        response.error_code = ERR_INVALID_COMMAND;
    }

    if (response.error_code != SUCCESS && response.type != RESP_SS_INFO)
    {
        response.type = RESP_ERROR;
    }

    // Send response
    send(client_sock, &response, sizeof(Message), 0);
    close(client_sock);

    return NULL;
}

//=============================================================================
// STORAGE SERVER HANDLER
//=============================================================================

void *handle_storage_server_registration(void *arg)
{
    int ss_sock = *(int *)arg;
    free(arg);

    // First receive the registration message
    Message reg_msg;
    recv(ss_sock, &reg_msg, sizeof(Message), 0);

    // Then receive SS info
    StorageServerInfo ss_info;
    recv(ss_sock, &ss_info, sizeof(StorageServerInfo), 0);

    // Check if this is a reconnection BEFORE calling register
    pthread_mutex_lock(&ss_lock);
    bool is_reconnection = false;
    int reconnected_ss_id = -1;
    
    for (int i = 0; i < storage_server_count; i++)
    {
        if (storage_servers[i].id == ss_info.id && 
            strcmp(storage_servers[i].ip, ss_info.ip) == 0)
        {
            is_reconnection = true;
            reconnected_ss_id = ss_info.id;
            break;
        }
    }
    pthread_mutex_unlock(&ss_lock);

    int ss_id = register_storage_server(&ss_info);

    // Send ACK IMMEDIATELY (don't wait for sync)
    Message response = {0};
    response.type = RESP_SUCCESS;
    response.error_code = (ss_id >= 0) ? SUCCESS : ERR_SERVER_DOWN;
    response.word_index = ss_id; // Return SS ID

    send(ss_sock, &response, sizeof(Message), 0);
    close(ss_sock);

    // NOW start file sync asynchronously (after sending response)
    if (is_reconnection && reconnected_ss_id >= 0)
    {
        printf(" RECONNECTION DETECTED: SS %d\n", reconnected_ss_id);
        printf(" Starting file synchronization for SS %d...\n", reconnected_ss_id);
        sync_missing_files(reconnected_ss_id);
        printf("Sync complete for SS %d\n", reconnected_ss_id);
    }

    return NULL;
}


// Handle client registration
void *handle_client_registration(void *arg)
{
    int client_sock = *(int *)arg;
    free(arg);

    // Receive the registration message
    Message reg_msg;
    recv(client_sock, &reg_msg, sizeof(Message), 0);

    // Receive client info
    ClientInfo client_info;
    recv(client_sock, &client_info, sizeof(ClientInfo), 0);

    // Register the client
    int client_id = register_client(&client_info);

    // Send ACK
    Message response = {0};
    response.type = RESP_SUCCESS;
    response.error_code = (client_id >= 0) ? SUCCESS : ERR_CONNECTION_FAILED;

    send(client_sock, &response, sizeof(Message), 0);
    close(client_sock);

    return NULL;
}

// Monitor thread - checks if Storage Servers are alive
void *monitor_storage_servers(void *arg)
{
    (void)arg;

    while (1)
    {
        sleep(10); // Check every 10 seconds

        time_t now = time(NULL);

        pthread_mutex_lock(&ss_lock);

        for (int i = 0; i < storage_server_count; i++)
        {
            if (storage_servers[i].is_alive)
            {
                // Check if heartbeat timeout (no heartbeat for 15 seconds)
                if (now - storage_servers[i].last_heartbeat > 15)
                {
                    storage_servers[i].is_alive = false;
                    log_message(LOG_ERROR, "NS", "Storage Server %d marked as DOWN (heartbeat timeout)",
                                storage_servers[i].id); // ← Use .id, not index
                }
            }
        }

        pthread_mutex_unlock(&ss_lock);
    }


    return NULL;
}


// Replication worker thread - asynchronously replicates write changes
void *replication_worker(void *arg)
{
    (void)arg;

    log_message(LOG_INFO, "NS", "Replication worker thread started");
   
    while (1)
    {
        pthread_mutex_lock(&replication_lock);

        // Wait for replication tasks
        while (replication_head == replication_tail)
        {
            pthread_cond_wait(&replication_cond, &replication_lock);
        }

        // Get task from queue
        ReplicationTask task = replication_queue[replication_head];
        replication_head = (replication_head + 1) % MAX_REPLICATION_QUEUE;

        pthread_mutex_unlock(&replication_lock);

        // Process replication task
        log_message(LOG_INFO, "NS", "Processing replication for file: %s", task.filename);

        // Find file metadata to get all replicas
        int file_index = hashmap_get(&file_map, task.filename);
        if (file_index == -1)
        {
            log_message(LOG_WARN, "NS", "File %s not found in metadata, skipping replication", task.filename);
            continue;
        }

        pthread_mutex_lock(&file_lock);
        FileMetadata *file_meta = &files[file_index];
        int replica_count = file_meta->replica_count;
        int replica_servers[REPLICATION_FACTOR];

        for (int i = 0; i < replica_count; i++)
        {
            replica_servers[i] = file_meta->replica_servers[i];
        }
        pthread_mutex_unlock(&file_lock);

        // Replicate from primary to all backup replicas
        for (int i = 1; i < replica_count; i++)
        {
            int replica_ss_id = replica_servers[i];
            int replica_ss_idx = find_server_by_id(replica_ss_id);
            
            if (replica_ss_idx == -1)
            {
                log_message(LOG_WARN, "NS", "Replica SS %d not found, skipping replication", replica_ss_id);
                continue;
            }

            int primary_ss_idx = find_server_by_id(task.primary_ss_id);
            if (primary_ss_idx == -1)
            {
                log_message(LOG_WARN, "NS", "Primary SS %d not found, skipping replication", task.primary_ss_id);
                continue;
            }

            // Check if replica SS is alive
            pthread_mutex_lock(&ss_lock);
            bool is_alive = storage_servers[replica_ss_idx].is_alive;
            char replica_ip[MAX_IP_LENGTH];
            strcpy(replica_ip, storage_servers[replica_ss_idx].ip);
            int replica_port = storage_servers[replica_ss_idx].nm_port;

            char primary_ip[MAX_IP_LENGTH];
            strcpy(primary_ip, storage_servers[primary_ss_idx].ip);
            int primary_port = storage_servers[primary_ss_idx].client_port;
            pthread_mutex_unlock(&ss_lock);

            if (!is_alive)
            {
                log_message(LOG_WARN, "NS", "Replica SS %d is DOWN, skipping replication", replica_ss_id);
                continue;
            }

            // Send replication command to replica SS
            int replica_sock = socket(AF_INET, SOCK_STREAM, 0);
            struct sockaddr_in replica_addr;
            replica_addr.sin_family = AF_INET;
            replica_addr.sin_port = htons(replica_port);
            replica_addr.sin_addr.s_addr = inet_addr(replica_ip);

            if (connect(replica_sock, (struct sockaddr *)&replica_addr, sizeof(replica_addr)) < 0)
            {
                log_message(LOG_WARN, "NS", "Failed to connect to replica SS %d for replication", replica_ss_id);
                close(replica_sock);
                continue;
            }


            // Send replicate command with primary SS info
            Message replicate_msg = {0};
            replicate_msg.type = CMD_REPLICATE_FILE;
            strcpy(replicate_msg.filename, task.filename);
            strcpy(replicate_msg.data, primary_ip);  // Primary SS IP
            replicate_msg.word_index = primary_port; // Primary SS port

            send(replica_sock, &replicate_msg, sizeof(Message), 0);

            // Don't wait for response - fire and forget
            close(replica_sock);

            log_message(LOG_INFO, "NS", "Replicated %s to SS %d (from SS %d)",
                        task.filename, replica_ss_id, task.primary_ss_id);
        }
    }

    return NULL;
}

//=============================================================================
// MAIN SERVER
//=============================================================================

int main()
{
    log_message(LOG_INFO, "NS", "Name Server starting on port %d", NAME_SERVER_PORT);
    // Initialize HashMap
    hashmap_init(&file_map);
    log_message(LOG_INFO, "NS", "Initialized file HashMap for O(1) lookups");
    // Load existing metadata from disk

    // Initialize LRU Cache
    cache_init(&file_cache); // ← ADD THIS LINE

    load_all_metadata(); // ← ADD THIS
    
    init_access_requests();  // Initialize access request system

    int server_sock = socket(AF_INET, SOCK_STREAM, 0);

    int opt = 1;
    setsockopt(server_sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in server_addr;
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(NAME_SERVER_PORT);

    if (bind(server_sock, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0)
    {
        log_message(LOG_ERROR, "NS", "Bind failed");
        return 1;
    }

    if (listen(server_sock, 50) < 0)
    {
        log_message(LOG_ERROR, "NS", "Listen failed");
        return 1;
    }

    log_message(LOG_INFO, "NS", "Listening on 0.0.0.0:%d (accepting remote connections)",
                NAME_SERVER_PORT);

    // Start replication worker thread
    pthread_t replication_thread;
    if (pthread_create(&replication_thread, NULL, replication_worker, NULL) != 0)
    {
        log_message(LOG_ERROR, "NS", "Failed to create replication thread");
    }
    else
    {
        pthread_detach(replication_thread);
        log_message(LOG_INFO, "NS", "Replication worker thread started");
    }

    // Start SS monitor thread
    pthread_t monitor_thread;
    if (pthread_create(&monitor_thread, NULL, monitor_storage_servers, NULL) != 0)
    {
        log_message(LOG_ERROR, "NS", "Failed to create monitor thread");
    }
    else
    {
        pthread_detach(monitor_thread);
        log_message(LOG_INFO, "NS", "Storage Server monitor thread started");
    }

    while (1)
    {
        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);
        int client_sock = accept(server_sock, (struct sockaddr *)&client_addr, &addr_len);

        if (client_sock < 0)
        {
            continue;
        }

        log_message(LOG_INFO, "NS", "Connection from %s", inet_ntoa(client_addr.sin_addr));

        // Peek at first message to determine if it's SS or Client
        Message peek_msg;
        int bytes = recv(client_sock, &peek_msg, sizeof(Message), MSG_PEEK);

        pthread_t thread;
        int *sock_ptr = malloc(sizeof(int));
        *sock_ptr = client_sock;

        if (peek_msg.type == CMD_SS_REGISTER)
        {
            // Storage Server registration
            pthread_create(&thread, NULL, handle_storage_server_registration, sock_ptr);
        }
        else if (peek_msg.type == CMD_CLIENT_REGISTER)
        {
            // Client registration
            pthread_create(&thread, NULL, handle_client_registration, sock_ptr);
        }
        else
        {
            // Client request
            pthread_create(&thread, NULL, handle_client_thread, sock_ptr);
        }

        pthread_detach(thread);
    }

    close(server_sock);
    return 0;
}