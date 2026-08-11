#include "../../include/common.h"
#include "../../include/protocol.h"
#include "../../include/logger.h"
#include <sys/time.h>  // For struct timeval
// #include <linux/time.h>
// #define _POSIX_C_SOURCE 199309L  // Enable POSIX features
// #include <time.h>


#define SERVER_ID 1
#define PORT 8000
int assigned_ss_id = -1;  // Stores ID assigned by NS
int current_port = PORT;   // Actual port being used (can be overridden)
int requested_server_id = SERVER_ID;  // Server ID requested during registration

// Storage paths (can be overridden in main)
char storage_path[MAX_PATH] = "";
char metadata_path[MAX_PATH] = "";

// Forward declarations
void notify_write_completion(const char *filename);

//=============================================================================
// LOGGING MACRO - Automatically adds server ID to all log messages
//=============================================================================
#define LOG_SS(level, fmt, ...) \
    log_message(level, "SS", "[SS%d] " fmt, (assigned_ss_id != -1 ? assigned_ss_id : requested_server_id), ##__VA_ARGS__)

//=============================================================================
// READERS-WRITERS LOCK (Fair Solution with serviceQueue)
//=============================================================================

typedef struct {
    int readers;
    sem_t mutex;         // Protects readers count
    sem_t writelock;     // Exclusive writer lock
    sem_t serviceQueue;  // Prevents starvation (turnstile)
} RWLock;

void rwlock_init(RWLock* rw) {
    rw->readers = 0;
    sem_init(&rw->mutex, 0, 1);
    sem_init(&rw->writelock, 0, 1);
    sem_init(&rw->serviceQueue, 0, 1);
}

void rwlock_destroy(RWLock* rw) {
    sem_destroy(&rw->mutex);
    sem_destroy(&rw->writelock);
    sem_destroy(&rw->serviceQueue);
}

// Acquire read lock
void acquire_readlock(RWLock* rw) {
    sem_wait(&rw->serviceQueue);  // Wait in fair queue
    sem_post(&rw->serviceQueue);   // Let next in queue proceed
    
    sem_wait(&rw->mutex);
    rw->readers++;
    if (rw->readers == 1) {
        sem_wait(&rw->writelock);  // First reader blocks writers
    }
    sem_post(&rw->mutex);
}

// Release read lock
void release_readlock(RWLock* rw) {
    sem_wait(&rw->mutex);
    rw->readers--;
    if (rw->readers == 0) {
        sem_post(&rw->writelock);  // Last reader unblocks writers
    }
    sem_post(&rw->mutex);
}

// Acquire write lock (exclusive)
void acquire_writelock(RWLock* rw) {
    sem_wait(&rw->serviceQueue);  // Wait in fair queue
    sem_wait(&rw->writelock);     // Exclusive access
    sem_post(&rw->serviceQueue);   // Let next in queue proceed
}

// Acquire write lock (exclusive) with timeout
int acquire_writelock_timeout(RWLock* rw, int timeout_sec) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_sec;
    
    // Wait in fair queue with timeout
    if (sem_timedwait(&rw->serviceQueue, &ts) != 0) {
        return -1;  // Timeout or error
    }
    
    // Try to get exclusive access with timeout
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_sec;
    
    if (sem_timedwait(&rw->writelock, &ts) != 0) {
        sem_post(&rw->serviceQueue);  // Release queue position
        return -1;  // Timeout or error
    }
    
    sem_post(&rw->serviceQueue);  // Let next in queue proceed
    return 0;  // Success
}
// Release write lock
void release_writelock(RWLock* rw) {
    sem_post(&rw->writelock);
}

//=============================================================================
// PER-FILE SENTENCE LOCK MANAGER
//=============================================================================

// We maintain a small fixed-size table of lock entries per file on this SS.
// Each FileLockEntry contains an array of RWLocks (one per sentence index).
typedef struct {
    bool in_use;
    char filename[MAX_FILENAME];
    RWLock locks[MAX_SENTENCES];  // One lock per sentence index
    char locked_by[MAX_SENTENCES][MAX_USERNAME];
    time_t lock_times[MAX_SENTENCES];
    pthread_mutex_t lock_mutex; // protects this entry's metadata
} FileLockEntry;

static FileLockEntry file_locks[MAX_FILES];

// Active write sessions - track current sentence being edited
typedef struct {
    char filename[MAX_FILENAME];
    int sentence_num;
    char username[MAX_USERNAME];
    char current_sentence[MAX_SENTENCE_LENGTH];
    bool is_active;
    time_t start_time;
} ActiveWriteSession;

ActiveWriteSession active_sessions[MAX_CLIENTS];
int session_count = 0;
pthread_mutex_t session_lock = PTHREAD_MUTEX_INITIALIZER;

// Initialize file lock table
void init_sentence_manager() {
    for (int i = 0; i < MAX_FILES; i++) {
        file_locks[i].in_use = false;
        file_locks[i].filename[0] = '\0';
        pthread_mutex_init(&file_locks[i].lock_mutex, NULL);
        for (int s = 0; s < MAX_SENTENCES; s++) {
            file_locks[i].locked_by[s][0] = '\0';
            file_locks[i].lock_times[s] = 0;
            rwlock_init(&file_locks[i].locks[s]);
        }
    }

    // Clear all active sessions
    memset(active_sessions, 0, sizeof(active_sessions));
    session_count = 0;

    LOG_SS(LOG_INFO, "Per-file sentence manager initialized (max files: %d)", MAX_FILES);
}

void cleanup_sentence_manager() {
    for (int i = 0; i < MAX_FILES; i++) {
        for (int s = 0; s < MAX_SENTENCES; s++) {
            rwlock_destroy(&file_locks[i].locks[s]);
        }
        pthread_mutex_destroy(&file_locks[i].lock_mutex);
    }
    LOG_SS(LOG_INFO, "Per-file sentence manager cleaned up");
}

// Thread: periodically clean up zombie locks that exceeded timeout across all files
void* zombie_lock_cleanup_thread(void* arg) {
    (void)arg;
    while (1) {
        sleep(5);
        time_t now = time(NULL);
        for (int f = 0; f < MAX_FILES; f++) {
            if (!file_locks[f].in_use) continue;
            pthread_mutex_lock(&file_locks[f].lock_mutex);
            for (int s = 0; s < MAX_SENTENCES; s++) {
                if (file_locks[f].locked_by[s][0] != '\0') {
                    if (now - file_locks[f].lock_times[s] > WRITE_LOCK_TIMEOUT) {
                        LOG_SS(LOG_WARN, "Zombie lock detected on %s sentence %d (held by %s), forcing unlock",
                                    file_locks[f].filename, s, file_locks[f].locked_by[s]);
                        // Clear metadata and release semaphore
                        file_locks[f].locked_by[s][0] = '\0';
                        file_locks[f].lock_times[s] = 0;
                        release_writelock(&file_locks[f].locks[s]);
                    }
                }
            }
            pthread_mutex_unlock(&file_locks[f].lock_mutex);
        }
    }
    return NULL;
}
// Thread: periodically clean up expired write sessions (abandoned write sessions)
void* session_cleanup_thread(void* arg) {
    (void)arg;
    while (1) {
        sleep(5);
        time_t now = time(NULL);

        pthread_mutex_lock(&session_lock);
        for (int i = 0; i < session_count; i++) {
            if (active_sessions[i].is_active) {
                if (now - active_sessions[i].start_time > WRITE_LOCK_TIMEOUT) {
                    LOG_SS(LOG_WARN, "Expiring abandoned write session: %s sentence %d (user: %s)",
                                active_sessions[i].filename, active_sessions[i].sentence_num,
                                active_sessions[i].username);

                    // Best-effort unlock and session close
                    unlock_sentence(active_sessions[i].filename, active_sessions[i].sentence_num);
                    active_sessions[i].is_active = false;
                }
            }
        }
        pthread_mutex_unlock(&session_lock);
    }
    return NULL;
}
// Find or create write session
ActiveWriteSession* get_write_session(const char* filename, int sentence_num, const char* username) {
    pthread_mutex_lock(&session_lock);
    
    // Find existing session
    for (int i = 0; i < session_count; i++) {
        if (active_sessions[i].is_active &&
            strcmp(active_sessions[i].filename, filename) == 0 &&
            active_sessions[i].sentence_num == sentence_num &&
            strcmp(active_sessions[i].username, username) == 0) {
            pthread_mutex_unlock(&session_lock);
            return &active_sessions[i];
        }
    }
    
    // Create new session
    if (session_count < MAX_CLIENTS) {
        ActiveWriteSession* session = &active_sessions[session_count];
        strcpy(session->filename, filename);
        session->sentence_num = sentence_num;
        strcpy(session->username, username);
        session->current_sentence[0] = '\0';
        session->is_active = true;
        session->start_time = time(NULL);
        session_count++;
        pthread_mutex_unlock(&session_lock);
        return session;
    }
    
    pthread_mutex_unlock(&session_lock);
    return NULL;
}

// Close write session
void close_write_session(const char* filename, int sentence_num, const char* username) {
    pthread_mutex_lock(&session_lock);
    
    for (int i = 0; i < session_count; i++) {
        if (active_sessions[i].is_active &&
            strcmp(active_sessions[i].filename, filename) == 0 &&
            active_sessions[i].sentence_num == sentence_num &&
            strcmp(active_sessions[i].username, username) == 0) {
            active_sessions[i].is_active = false;
            break;
        }
    }
    
    pthread_mutex_unlock(&session_lock);
}

//=============================================================================
// SENTENCE PARSING
//=============================================================================

// Split file content into sentences (by . ! ?)
int parse_sentences(const char* content, char sentences[][MAX_SENTENCE_LENGTH]) {
    int sentence_count = 0;
    int sent_start = 0;
    
    for (int i = 0; content[i] != '\0' && sentence_count < MAX_SENTENCES; i++) {
        // Check for sentence delimiters
        if (content[i] == '.' || content[i] == '!' || content[i] == '?') {
            // Copy sentence including delimiter
            int len = i - sent_start + 1;
            if (len > 0 && len < MAX_SENTENCE_LENGTH) {
                strncpy(sentences[sentence_count], &content[sent_start], len);
                sentences[sentence_count][len] = '\0';
                sentence_count++;
                sent_start = i + 1;
                
                // Skip spaces after delimiter
                while (content[sent_start] == ' ') {
                    sent_start++;
                }
            }
        }
    }
    
    // Handle remaining text without delimiter
    if (sent_start < strlen(content) && sentence_count < MAX_SENTENCES) {
        strcpy(sentences[sentence_count], &content[sent_start]);
        if (strlen(sentences[sentence_count]) > 0) {
            sentence_count++;
        }
    }
    
    return sentence_count;
}

// Split sentence into words
int parse_words(const char* sentence, char words[][MAX_WORD_LENGTH]) {
    int word_count = 0;
    char temp[MAX_SENTENCE_LENGTH];
    strcpy(temp, sentence);
    
    char* token = strtok(temp, " ");
    while (token != NULL && word_count < MAX_SENTENCE_LENGTH / 2) {
        strcpy(words[word_count], token);
        word_count++;
        token = strtok(NULL, " ");
    }
    
    return word_count;
}

// Reconstruct sentence from words
void reconstruct_sentence(char words[][MAX_WORD_LENGTH], int word_count, char* output) {
    output[0] = '\0';
    for (int i = 0; i < word_count; i++) {
        if (i > 0) strcat(output, " ");
        strcat(output, words[i]);
    }
}

//=============================================================================
// WRITE LOCK OPERATIONS
//=============================================================================

// // Check if sentence is locked by another user
// bool is_sentence_locked(const char* filename, int sentence_num, const char* username) {
//     (void)filename;  // Unused parameter
    
//     pthread_mutex_lock(&sentence_manager.manager_lock);
    
//     bool locked = false;
//     if (strlen(sentence_manager.locked_by[sentence_num]) > 0 &&
//         strcmp(sentence_manager.locked_by[sentence_num], username) != 0) {
        
//         // Check timeout (10 seconds)
//         time_t now = time(NULL);
//         if (now - sentence_manager.lock_times[sentence_num] > WRITE_LOCK_TIMEOUT) {
//             // Timeout - force release BOTH metadata AND semaphore
//             LOG_SS(LOG_WARN, "Lock timeout for sentence %d (was held by %s), forcing release", 
//                        sentence_num, sentence_manager.locked_by[sentence_num]);
            
//             // Clear lock metadata
//             sentence_manager.locked_by[sentence_num][0] = '\0';
//             sentence_manager.lock_times[sentence_num] = 0;
            
//             // CRITICAL: Release the semaphore to unblock waiters
//             // This is safe because the lock has timed out
//             sem_post(&sentence_manager.locks[sentence_num].writelock);
            
//             // Lock is now available
//             locked = false;
//         } else {
//             locked = true;
//         }
//     }
    
//     pthread_mutex_unlock(&sentence_manager.manager_lock);
//     return locked;
// }

// Check if sentence is locked by another user
bool is_sentence_locked(const char* filename, int sentence_num, const char* username) {
    // Locate per-file entry
    for (int f = 0; f < MAX_FILES; f++) {
        if (!file_locks[f].in_use) continue;
        if (strcmp(file_locks[f].filename, filename) == 0) {
            pthread_mutex_lock(&file_locks[f].lock_mutex);
            bool locked = false;
            if (strlen(file_locks[f].locked_by[sentence_num]) > 0 &&
                strcmp(file_locks[f].locked_by[sentence_num], username) != 0) {
                time_t now = time(NULL);
                if (now - file_locks[f].lock_times[sentence_num] > WRITE_LOCK_TIMEOUT) {
                    // Timeout - clear metadata only
                    LOG_SS(LOG_WARN, "Lock timeout for %s sentence %d (was held by %s), clearing metadata",
                                filename, sentence_num, file_locks[f].locked_by[sentence_num]);
                    file_locks[f].locked_by[sentence_num][0] = '\0';
                    file_locks[f].lock_times[sentence_num] = 0;
                    locked = false;
                } else {
                    locked = true;
                }
            }
            pthread_mutex_unlock(&file_locks[f].lock_mutex);
            return locked;
        }
    }

    // If file has no entry, it's not locked
    return false;
}


// ErrorCode lock_sentence(const char* filename, int sentence_num, const char* username) {
//     pthread_mutex_lock(&sentence_manager.manager_lock);
    
//     // Check if already locked by someone else
//     if (strlen(sentence_manager.locked_by[sentence_num]) > 0 &&
//         strcmp(sentence_manager.locked_by[sentence_num], username) != 0) {
        
//         // Check timeout - if timed out, force cleanup
//         time_t now = time(NULL);
//         if (now - sentence_manager.lock_times[sentence_num] > WRITE_LOCK_TIMEOUT) {
//             // Zombie lock detected - force cleanup
//             LOG_SS(LOG_WARN, "Forcing cleanup of zombie lock on sentence %d (was held by %s)", 
//                        sentence_num, sentence_manager.locked_by[sentence_num]);
            
//             // Clear metadata
//             sentence_manager.locked_by[sentence_num][0] = '\0';
//             sentence_manager.lock_times[sentence_num] = 0;
            
//             // Force release the semaphore
//             // Note: This might cause the semaphore value to become > 1 if called multiple times,
//             // but sem_wait will still work correctly (it will just decrement)
//             sem_post(&sentence_manager.locks[sentence_num].writelock);
            
//             // Fall through to acquire the lock normally below
//         } else {
//             // Lock is still valid
//             pthread_mutex_unlock(&sentence_manager.manager_lock);
//             LOG_SS(LOG_WARN, "Sentence %d locked by %s (time remaining: %ld sec)", 
//                         sentence_num, sentence_manager.locked_by[sentence_num],
//                         WRITE_LOCK_TIMEOUT - (now - sentence_manager.lock_times[sentence_num]));
//             return ERR_SENTENCE_LOCKED;
//         }
//     }
    
//     // Mark sentence as being locked
//     strcpy(sentence_manager.locked_by[sentence_num], username);
//     sentence_manager.lock_times[sentence_num] = time(NULL);
    
//     pthread_mutex_unlock(&sentence_manager.manager_lock);
    
//     // Try to acquire write lock with timeout
//     LOG_SS(LOG_INFO, "Attempting to acquire write lock for sentence %d by %s", sentence_num, username);
    
//     if (acquire_writelock_timeout(&sentence_manager.locks[sentence_num], 2) != 0) {
//         // Failed to acquire lock within timeout - rollback metadata
//         pthread_mutex_lock(&sentence_manager.manager_lock);
//         sentence_manager.locked_by[sentence_num][0] = '\0';
//         pthread_mutex_unlock(&sentence_manager.manager_lock);
        
//         LOG_SS(LOG_ERROR, "Failed to acquire write lock for sentence %d (timeout/busy)", sentence_num);
//         return ERR_SENTENCE_LOCKED;
//     }
    
//     LOG_SS(LOG_INFO, "Sentence %d locked by %s", sentence_num, username);
//     return SUCCESS;
// }
ErrorCode lock_sentence(const char* filename, int sentence_num, const char* username) {
    // Find or create file lock entry
    int idx = -1;
    for (int f = 0; f < MAX_FILES; f++) {
        if (file_locks[f].in_use && strcmp(file_locks[f].filename, filename) == 0) {
            idx = f;
            break;
        }
    }
    if (idx == -1) {
        // Create a new entry
        for (int f = 0; f < MAX_FILES; f++) {
            if (!file_locks[f].in_use) {
                file_locks[f].in_use = true;
                strncpy(file_locks[f].filename, filename, MAX_FILENAME-1);
                file_locks[f].filename[MAX_FILENAME-1] = '\0';
                idx = f;
                break;
            }
        }
    }
    if (idx == -1) {
        LOG_SS(LOG_ERROR, "No space for new file lock entry for %s", filename);
        return ERR_UNKNOWN;
    }

    // Now operate on file_locks[idx]
    pthread_mutex_lock(&file_locks[idx].lock_mutex);

    // Check if already locked by someone else
    if (strlen(file_locks[idx].locked_by[sentence_num]) > 0 &&
        strcmp(file_locks[idx].locked_by[sentence_num], username) != 0) {
        pthread_mutex_unlock(&file_locks[idx].lock_mutex);
        LOG_SS(LOG_WARN, "%s sentence %d already locked by %s",
                    filename, sentence_num, file_locks[idx].locked_by[sentence_num]);
        return ERR_SENTENCE_LOCKED;
    }

    // Mark sentence as being locked
    strcpy(file_locks[idx].locked_by[sentence_num], username);
    file_locks[idx].lock_times[sentence_num] = time(NULL);
    pthread_mutex_unlock(&file_locks[idx].lock_mutex);

    // Try to acquire write lock with timeout
    LOG_SS(LOG_INFO, "Attempting to acquire write lock for %s sentence %d by %s",
                filename, sentence_num, username);
    int lock_timeout = WRITE_LOCK_TIMEOUT + 2;
    if (acquire_writelock_timeout(&file_locks[idx].locks[sentence_num], lock_timeout) != 0) {
        // Failed to acquire lock within timeout - rollback metadata
        pthread_mutex_lock(&file_locks[idx].lock_mutex);
        file_locks[idx].locked_by[sentence_num][0] = '\0';
        pthread_mutex_unlock(&file_locks[idx].lock_mutex);

        LOG_SS(LOG_ERROR, "Failed to acquire write lock for %s sentence %d (timeout/busy)",
                    filename, sentence_num);
        return ERR_SENTENCE_LOCKED;
    }

    LOG_SS(LOG_INFO, "%s sentence %d locked by %s", filename, sentence_num, username);
    return SUCCESS;
}

// Release sentence lock for a given file and sentence
void unlock_sentence(const char* filename, int sentence_num) {
    // Find entry
    for (int f = 0; f < MAX_FILES; f++) {
        if (!file_locks[f].in_use) continue;
        if (strcmp(file_locks[f].filename, filename) == 0) {
            pthread_mutex_lock(&file_locks[f].lock_mutex);
            file_locks[f].locked_by[sentence_num][0] = '\0';
            file_locks[f].lock_times[sentence_num] = 0;
            release_writelock(&file_locks[f].locks[sentence_num]);
            pthread_mutex_unlock(&file_locks[f].lock_mutex);
            LOG_SS(LOG_INFO, "%s sentence %d unlocked", filename, sentence_num);
            return;
        }
    }
    LOG_SS(LOG_WARN, "unlock_sentence: no lock entry found for %s", filename);
}

//=============================================================================
// UNDO MANAGEMENT
//=============================================================================

typedef struct {
    char filename[MAX_FILENAME];
    char backup_content[MAX_BUFFER];
    time_t backup_time;
} UndoBuffer;

UndoBuffer undo_buffers[MAX_FILES];
int undo_buffer_count = 0;
pthread_mutex_t undo_lock = PTHREAD_MUTEX_INITIALIZER;

// Save file state for undo (before WRITE)
void save_undo_state(const char* filename, const char* content) {
    pthread_mutex_lock(&undo_lock);
    
    // Find existing or create new
    int idx = -1;
    for (int i = 0; i < undo_buffer_count; i++) {
        if (strcmp(undo_buffers[i].filename, filename) == 0) {
            idx = i;
            break;
        }
    }
    
    if (idx == -1 && undo_buffer_count < MAX_FILES) {
        idx = undo_buffer_count++;
        strcpy(undo_buffers[idx].filename, filename);
    }
    
    if (idx >= 0) {
        strncpy(undo_buffers[idx].backup_content, content, MAX_BUFFER - 1);
        undo_buffers[idx].backup_content[MAX_BUFFER - 1] = '\0';
        undo_buffers[idx].backup_time = time(NULL);
        LOG_SS(LOG_INFO, "Undo state saved for %s", filename);
    }
    
    pthread_mutex_unlock(&undo_lock);
}

// Restore file from undo buffer
ErrorCode restore_undo_state(const char* filename, char* restored_content) {
    pthread_mutex_lock(&undo_lock);
    
    for (int i = 0; i < undo_buffer_count; i++) {
        if (strcmp(undo_buffers[i].filename, filename) == 0) {
            strcpy(restored_content, undo_buffers[i].backup_content);
            pthread_mutex_unlock(&undo_lock);
            LOG_SS(LOG_INFO, "Undo restored for %s", filename);
            return SUCCESS;
        }
    }
    
    pthread_mutex_unlock(&undo_lock);
    return ERR_NO_UNDO_AVAILABLE;
}


/////////////////////////



void init_storage()
{
    // Storage path is now set in main(), just ensure directory exists
    struct stat st = {0};
    if (stat(storage_path, &st) == -1)
    {
        // Create parent directory first
        char parent_dir[MAX_PATH];
        snprintf(parent_dir, sizeof(parent_dir), "%s", storage_path);
        char *last_slash = strrchr(parent_dir, '/');
        if (last_slash) {
            *last_slash = '\0';
            mkdir(parent_dir, 0700);
        }
        mkdir(storage_path, 0700);
    }
    
    // Also create metadata directory
    if (strlen(metadata_path) > 0) {
        if (stat(metadata_path, &st) == -1) {
            char parent_dir[MAX_PATH];
            snprintf(parent_dir, sizeof(parent_dir), "%s", metadata_path);
            char *last_slash = strrchr(parent_dir, '/');
            if (last_slash) {
                *last_slash = '\0';
                mkdir(parent_dir, 0700);
            }
            mkdir(metadata_path, 0700);
        }
    }
    
    LOG_SS(LOG_INFO, "Storage initialized at %s", storage_path);
}

ErrorCode handle_create(const char *filename)
{
    char filepath[MAX_PATH];
    snprintf(filepath, sizeof(filepath), "%s/%s", storage_path, filename);

    if (access(filepath, F_OK) == 0)
    {
        return ERR_FILE_ALREADY_EXISTS;
    }

    FILE *file = fopen(filepath, "w");
    if (!file)
        return ERR_FILE_CREATE_FAILED;

    fclose(file);
    LOG_SS(LOG_INFO, "Created file: %s", filename);
    return SUCCESS;
}

ErrorCode handle_read(const char *filename, char *data, size_t *data_len)
{
    char filepath[MAX_PATH];
    snprintf(filepath, sizeof(filepath), "%s/%s", storage_path, filename);

    if (access(filepath, F_OK) != 0)
    {
        return ERR_FILE_NOT_FOUND;
    }

    FILE *file = fopen(filepath, "r");
    if (!file)
        return ERR_FILE_READ_FAILED;

    *data_len = fread(data, 1, MAX_BUFFER - 1, file);
    data[*data_len] = '\0';

    fclose(file);
    LOG_SS(LOG_INFO, "Read file: %s (%zu bytes)", filename, *data_len);
    return SUCCESS;
}
ErrorCode handle_delete(const char *filename)
{
    char filepath[MAX_PATH];
    snprintf(filepath, sizeof(filepath), "%s/%s", storage_path, filename);

    // Check if file exists
    if (access(filepath, F_OK) != 0)
    {
        return ERR_FILE_NOT_FOUND;
    }

    // Delete file
    if (remove(filepath) != 0)
    {
        return ERR_FILE_DELETE_FAILED;
    }

    LOG_SS(LOG_INFO, "Deleted file: %s", filename);
    return SUCCESS;
}

//=============================================================================
// WRITE COMMAND HANDLER
//=============================================================================

ErrorCode handle_write_lock(const char *filename, int sentence_num, const char *username,
                            char *sentence_content)
{
    char filepath[MAX_PATH];
    snprintf(filepath, sizeof(filepath), "%s/%s", storage_path, filename);

    // Check if file exists
    if (access(filepath, F_OK) != 0)
    {
        return ERR_FILE_NOT_FOUND;
    }

    // Read entire file
    FILE *file = fopen(filepath, "r");
    if (!file)
        return ERR_FILE_READ_FAILED;

    char file_content[MAX_BUFFER];
    size_t len = fread(file_content, 1, MAX_BUFFER - 1, file);
    file_content[len] = '\0';
    fclose(file);

    // Parse into sentences
    char sentences[MAX_SENTENCES][MAX_SENTENCE_LENGTH];
    int sentence_count = parse_sentences(file_content, sentences);

    // Validate sentence number
    // Allow sentence_num == sentence_count for appending new sentence
    if (sentence_num < 0 || sentence_num > sentence_count) {
        return ERR_SENTENCE_OUT_OF_RANGE;
    }

    // Handle appending new sentence (sentence_num == sentence_count)
    if (sentence_num == sentence_count) {
        sentences[sentence_count][0] = '\0';  // Empty sentence to append
        sentence_count++;
        LOG_SS(LOG_INFO, "Creating new sentence %d for appending to %s", sentence_num, filename);
    }
    
    // Handle empty file editing sentence 0
    if (sentence_count == 0 && sentence_num == 0) {
        sentences[0][0] = '\0';
        sentence_count = 1;
    }

    // Check if sentence is locked by another user
    if (is_sentence_locked(filename, sentence_num, username))
    {
        return ERR_SENTENCE_LOCKED;
    }

    // Save undo state (entire file before editing)
    save_undo_state(filename, file_content);

    // Lock the sentence
    ErrorCode lock_result = lock_sentence(filename, sentence_num, username);
    if (lock_result != SUCCESS)
    {
        return lock_result;
    }

    // Create write session to track edits
    ActiveWriteSession* session = get_write_session(filename, sentence_num, username);
    if (session) {
        strcpy(session->current_sentence, sentences[sentence_num]);
    }

    // Return the sentence content for editing
    strcpy(sentence_content, sentences[sentence_num]);

    LOG_SS(LOG_INFO, "WRITE_LOCK: %s sentence %d by %s",
                filename, sentence_num, username);

    return SUCCESS;
}

ErrorCode handle_write_word(const char *filename, int sentence_num, const char *username,
                            int word_index, const char *new_content,
                            char *updated_sentence)
{
    // Get the active write session
    ActiveWriteSession* session = get_write_session(filename, sentence_num, username);
    if (!session || !session->is_active) {
        return ERR_SENTENCE_LOCKED;  // Session not found or expired
    }

    // Parse current sentence into words
    char words[MAX_SENTENCE_LENGTH / 2][MAX_WORD_LENGTH];
    int word_count = parse_words(session->current_sentence, words);

    // Validate word index (1-indexed as per requirement examples)
    // User enters 1 for first word, 2 for second, etc.
    // Allow word_count+1 for appending at the end
    // if (word_index < 1 || word_index > word_count + 1)
    if (word_index < 0 || word_index > word_count+1)
    {
        return ERR_WORD_INDEX_OUT_OF_RANGE;
    }

    // Parse new_content into individual words (may contain multiple words)
    char new_words[MAX_SENTENCE_LENGTH / 2][MAX_WORD_LENGTH];
    int new_word_count = parse_words(new_content, new_words);

    // Build result array
    char result_words[MAX_SENTENCE_LENGTH][MAX_WORD_LENGTH];
    int result_count = 0;

    // Insert AFTER word at position word_index
    // So we copy words 0 to word_index-1 (inclusive), then insert new words
    int insert_after = word_index;  // Number of words to copy before inserting

    // Copy words before insertion point (up to and including word_index)
    for (int i = 0; i < insert_after && i < word_count; i++) {
        if (result_count < MAX_SENTENCE_LENGTH - 1) {
            strcpy(result_words[result_count], words[i]);
            result_count++;
        }
    }

    // Insert new words at the specified position
    for (int i = 0; i < new_word_count; i++) {
        if (result_count < MAX_SENTENCE_LENGTH - 1) {
            strcpy(result_words[result_count], new_words[i]);
            result_count++;
        }
    }

    // Copy remaining original words after insertion point
    for (int i = insert_after; i < word_count; i++) {
        if (result_count < MAX_SENTENCE_LENGTH - 1) {
            strcpy(result_words[result_count], words[i]);
            result_count++;
        }
    }

    // Reconstruct sentence from result words
    reconstruct_sentence(result_words, result_count, updated_sentence);
    
    // Update session with new sentence
    strcpy(session->current_sentence, updated_sentence);

    LOG_SS(LOG_INFO, "WRITE_WORD: %s sentence %d index %d -> '%s' (result: %s)",
                filename, sentence_num, word_index, new_content, updated_sentence);

    return SUCCESS;
}
ErrorCode handle_write_unlock(const char *filename, int sentence_num, const char *username,
                              const char *final_sentence)
{
    char filepath[MAX_PATH];
    snprintf(filepath, sizeof(filepath), "%s/%s", storage_path, filename);

    // Get the active write session to get the final edited sentence
    ActiveWriteSession* session = get_write_session(filename, sentence_num, username);
    // Use session's current_sentence if available, otherwise fallback to parameter
    const char* edited_sentence = session ? session->current_sentence : final_sentence;

    // Read entire file
    FILE *file = fopen(filepath, "r");
    if (!file)
        return ERR_FILE_READ_FAILED;

    char file_content[MAX_BUFFER];
    size_t len = fread(file_content, 1, MAX_BUFFER - 1, file);
    file_content[len] = '\0';
    fclose(file);

    // Parse into sentences
    char sentences[MAX_SENTENCES][MAX_SENTENCE_LENGTH];
    int sentence_count = parse_sentences(file_content, sentences);
    
    LOG_SS(LOG_DEBUG, "WRITE_UNLOCK: File content: [%s], sentence_count: %d", file_content, sentence_count);
    for (int s = 0; s < sentence_count; s++) {
        LOG_SS(LOG_DEBUG, "  Sentence %d: [%s]", s, sentences[s]);
    }

    // Handle empty file - create first sentence
    if (sentence_count == 0 && sentence_num == 0) {
        sentence_count = 1;
        sentences[0][0] = '\0';
    }

    // Replace the edited sentence or append new sentence
    if (sentence_num < sentence_count)
    {
        strcpy(sentences[sentence_num], edited_sentence);
    }
    else if (sentence_num == sentence_count)
    {
        // Appending new sentence
        strcpy(sentences[sentence_count], edited_sentence);
        sentence_count++;
    }

    // Handle sentence splitting (check for delimiters in edited_sentence)
    char new_sentences[MAX_SENTENCES][MAX_SENTENCE_LENGTH];
    int new_count = 0;

    LOG_SS(LOG_DEBUG, "WRITE_UNLOCK: Before splitting, edited_sentence: [%s], sentence_count: %d", edited_sentence, sentence_count);

    for (int i = 0; i < sentence_count; i++)
    {
        if (i == sentence_num)
        {
            // Split the edited sentence (use session's current_sentence, not parameter)
            int split_count = parse_sentences(edited_sentence, &new_sentences[new_count]);
            LOG_SS(LOG_DEBUG, "  Edited sentence %d split into %d parts", i, split_count);
            new_count += split_count;
        }
        else
        {
            strcpy(new_sentences[new_count], sentences[i]);
            LOG_SS(LOG_DEBUG, "  Copied unchanged sentence %d: [%s]", i, sentences[i]);
            new_count++;
        }
    }
    
    LOG_SS(LOG_DEBUG, "WRITE_UNLOCK: After splitting, new_count: %d", new_count);
    for (int s = 0; s < new_count; s++) {
        LOG_SS(LOG_DEBUG, "  New sentence %d: [%s]", s, new_sentences[s]);
    }

    // Reconstruct entire file
    char new_file_content[MAX_BUFFER] = "";
    for (int i = 0; i < new_count; i++)
    {
        strcat(new_file_content, new_sentences[i]);
        if (i < new_count - 1)
        {
            strcat(new_file_content, " ");
        }
    }
    
    LOG_SS(LOG_DEBUG, "WRITE_UNLOCK: Final file content: [%s]", new_file_content);

    // Write to temporary swap file first (atomic commit)
    char temp_filepath[MAX_PATH];
    snprintf(temp_filepath, sizeof(temp_filepath), "%s/.%s.tmp", storage_path, filename);
    
    FILE* temp_file = fopen(temp_filepath, "w");
    if (!temp_file)
    {
        unlock_sentence(filename, sentence_num);
        return ERR_FILE_WRITE_FAILED;
    }

    fprintf(temp_file, "%s", new_file_content);
    fclose(temp_file);
    
    // Atomically replace original file with temporary file
    if (rename(temp_filepath, filepath) != 0)
    {
        remove(temp_filepath);  // Clean up temp file on failure
        unlock_sentence(filename, sentence_num);
        return ERR_FILE_WRITE_FAILED;
    }

    // Release lock
    unlock_sentence(filename, sentence_num);
    
    // Close write session
    close_write_session(filename, sentence_num, username);

    LOG_SS(LOG_INFO, "WRITE_UNLOCK: %s sentence %d committed",
                filename, sentence_num);
    
    // Notify Name Server of write completion for asynchronous replication
    notify_write_completion(filename);

    return SUCCESS;
}

void handle_client(int client_sock) {
    Message msg;
    Message response;
    bool keep_alive = false;
    
    // Track which sentence this client has locked (for cleanup on disconnect)
    char locked_filename[MAX_FILENAME] = "";
    int locked_sentence = -1;
    char locked_username[MAX_USERNAME] = "";
    bool has_lock = false;
    
    do {
        memset(&msg, 0, sizeof(Message));
        memset(&response, 0, sizeof(Message));
        response.type = RESP_SUCCESS;
        
        // Receive message
        int bytes = recv(client_sock, &msg, sizeof(Message), 0);
        if (bytes <= 0) {
            LOG_SS(LOG_ERROR, "Failed to receive message or client disconnected");
            break;
        }
        
        LOG_SS(LOG_INFO, "Received command: %d, file: %s", msg.type, msg.filename);
        
        // Handle command
        switch(msg.type) {
            case CMD_CREATE:
                response.error_code = handle_create(msg.filename);
                keep_alive = false;
                break;
                
            case CMD_READ: {
                size_t len;
                response.error_code = handle_read(msg.filename, response.data, &len);
                response.data_length = len;
                keep_alive = false;
                break;
            }
            
            case CMD_DELETE:
                response.error_code = handle_delete(msg.filename);
                keep_alive = false;
                break;
            
            case CMD_WRITE_LOCK: {
                char sentence_content[MAX_SENTENCE_LENGTH];
                response.error_code = handle_write_lock(msg.filename, msg.sentence_num, 
                                                         msg.username, sentence_content);
                if (response.error_code == SUCCESS) {
                    // Track this lock for cleanup
                    strcpy(locked_filename, msg.filename);
                    locked_sentence = msg.sentence_num;
                    strcpy(locked_username, msg.username);
                    has_lock = true;
                    
                    strcpy(response.data, sentence_content);
                    response.data_length = strlen(sentence_content);
                    keep_alive = true;  // Keep connection open for word updates
                } else {
                    keep_alive = false;
                }
                break;
            }
            
         case CMD_WRITE_WORD: {
    char updated_sentence[MAX_SENTENCE_LENGTH];
    response.error_code = handle_write_word(msg.filename, msg.sentence_num, 
                                             msg.username, msg.word_index, 
                                             msg.data, updated_sentence);
    if (response.error_code == SUCCESS) {
        strcpy(response.data, updated_sentence);
        response.data_length = strlen(updated_sentence);
    }
    // Always keep connection alive during WRITE session
    // User can fix errors and continue editing
    keep_alive = true;
    break;
}
            
            case CMD_WRITE_UNLOCK:
                response.error_code = handle_write_unlock(msg.filename, msg.sentence_num, 
                                                           msg.username, msg.data);
                // Clear tracked lock since it's being properly unlocked
                has_lock = false;
                keep_alive = false;  // Close connection after unlock
                break;
            
            case CMD_UNDO: {
                char restored_content[MAX_BUFFER];
                response.error_code = restore_undo_state(msg.filename, restored_content);
                
                if (response.error_code == SUCCESS) {
                    // Write restored content back to file using atomic rename
                    char temp_filepath[MAX_PATH];
                    snprintf(temp_filepath, sizeof(temp_filepath), "%s/.%s.undo.tmp", 
                            storage_path, msg.filename);
                    
                    FILE* file = fopen(temp_filepath, "w");
                    if (!file) {
                        response.error_code = ERR_FILE_WRITE_FAILED;
                    } else {
                        fprintf(file, "%s", restored_content);
                        fclose(file);
                        
                        char filepath[MAX_PATH];
                        snprintf(filepath, sizeof(filepath), "%s/%s", storage_path, msg.filename);
                        
                        if (rename(temp_filepath, filepath) != 0) {
                            remove(temp_filepath);
                            response.error_code = ERR_FILE_WRITE_FAILED;
                        } else {
                            LOG_SS(LOG_INFO, "UNDO completed for %s", msg.filename);
                        }
                    }
                }
                keep_alive = false;
                break;
            }
case CMD_STREAM: {
    // Read entire file
    size_t len;
    ErrorCode read_result = handle_read(msg.filename, response.data, &len);
    
    if (read_result != SUCCESS) {
        response.error_code = read_result;
        response.type = RESP_ERROR;
        send(client_sock, &response, sizeof(Message), 0);
        keep_alive = false;
        break;
    }
    
    // Parse file into words
    char *word = strtok(response.data, " \n\t");
    
    while (word != NULL) {
        Message word_msg = {0};
        word_msg.type = RESP_SUCCESS;
        strcpy(word_msg.data, word);
        word_msg.data_length = strlen(word);
        
        // Send word
        if (send(client_sock, &word_msg, sizeof(Message), 0) <= 0) {
            LOG_SS(LOG_ERROR, "Failed to send word during streaming");
            break;
        }
        
        //  ADD THIS LINE: 0.1 second delay between words
        usleep(100000);  // 100,000 microseconds = 0.1 seconds
        
        // Get next word
        word = strtok(NULL, " \n\t");
    }
    
    // Send empty message to signal end
    Message end_msg = {0};
    end_msg.type = RESP_SUCCESS;
    end_msg.data_length = 0;
    send(client_sock, &end_msg, sizeof(Message), 0);
    
    keep_alive = false;
    LOG_SS(LOG_INFO, "STREAM completed for %s", msg.filename);
    break;
}
            case CMD_REPLICATE_FILE: {
                // Replicate file from primary storage server
                LOG_SS(LOG_INFO, "Replication request for %s", msg.filename);
                
                char primary_ip[MAX_IP_LENGTH];
                strcpy(primary_ip, msg.data);
                int primary_port = msg.word_index;
                
                // Connect to primary SS
                int primary_sock = socket(AF_INET, SOCK_STREAM, 0);
                struct sockaddr_in primary_addr;
                primary_addr.sin_family = AF_INET;
                primary_addr.sin_port = htons(primary_port);
                primary_addr.sin_addr.s_addr = inet_addr(primary_ip);
                
                if (connect(primary_sock, (struct sockaddr*)&primary_addr, sizeof(primary_addr)) < 0) {
                    LOG_SS(LOG_ERROR, "Failed to connect to primary SS for replication");
                    response.error_code = ERR_CONNECTION_FAILED;
                    close(primary_sock);
                    keep_alive = false;
                    break;
                }
                
                // Request file content from primary
                Message read_msg = {0};
                read_msg.type = CMD_READ;
                strcpy(read_msg.filename, msg.filename);
                
                send(primary_sock, &read_msg, sizeof(Message), 0);
                
                // Receive file content
                Message read_response;
                recv(primary_sock, &read_response, sizeof(Message), 0);
                close(primary_sock);
                
                if (read_response.error_code != SUCCESS) {
                    LOG_SS(LOG_ERROR, "Failed to read from primary for replication");
                    response.error_code = read_response.error_code;
                    keep_alive = false;
                    break;
                }
                
                // Save content locally
                char filepath[MAX_PATH];
                snprintf(filepath, sizeof(filepath), "%s/%s", storage_path, msg.filename);
                
                FILE* file = fopen(filepath, "w");
                if (!file) {
                    LOG_SS(LOG_ERROR, "Failed to create replica file");
                    response.error_code = ERR_FILE_WRITE_FAILED;
                    keep_alive = false;
                    break;
                }
                
                fprintf(file, "%s", read_response.data);
                fclose(file);
                
                LOG_SS(LOG_INFO, "Successfully replicated %s from %s:%d", 
                           msg.filename, primary_ip, primary_port);
                
                response.error_code = SUCCESS;
                keep_alive = false;
                break;
            }
            
            // BONUS: WHOISEDITING - show active locks
            case CMD_WHOISEDITING: {
                LOG_SS(LOG_INFO, "WHOISEDITING request for %s", msg.filename);
                
                // Find file lock entry
                int file_idx = -1;
                for (int i = 0; i < MAX_FILES; i++) {
                    if (file_locks[i].in_use && strcmp(file_locks[i].filename, msg.filename) == 0) {
                        file_idx = i;
                        break;
                    }
                }
                
                if (file_idx == -1) {
                    strcpy(response.data, "");
                    response.data_length = 0;
                    response.error_code = SUCCESS;
                    keep_alive = false;
                    break;
                }
                
                // Build list of locked sentences
                pthread_mutex_lock(&file_locks[file_idx].lock_mutex);
                
                char output[MAX_BUFFER] = "";
                bool has_locks = false;
                
                for (int s = 0; s < MAX_SENTENCES; s++) {
                    if (file_locks[file_idx].locked_by[s][0] != '\0') {
                        char line[256];
                        snprintf(line, sizeof(line), "  Sentence %d: %s\n", 
                                s, file_locks[file_idx].locked_by[s]);
                        
                        if (strlen(output) + strlen(line) < MAX_BUFFER) {
                            strcat(output, line);
                            has_locks = true;
                        }
                    }
                }
                
                pthread_mutex_unlock(&file_locks[file_idx].lock_mutex);
                
                strcpy(response.data, output);
                response.data_length = strlen(output);
                response.error_code = SUCCESS;
                
                LOG_SS(LOG_INFO, "WHOISEDITING response for %s: %d locks", 
                           msg.filename, has_locks ? 1 : 0);
                
                keep_alive = false;
                break;
            }
            
            default:
                response.error_code = ERR_INVALID_COMMAND;
                keep_alive = false;
        }
        
        if (response.error_code != SUCCESS) {
            response.type = RESP_ERROR;
            LOG_SS(LOG_ERROR, "Command failed: %s", get_error_message(response.error_code));
        }
        
        // Send response
        send(client_sock, &response, sizeof(Message), 0);
        
    } while (keep_alive);
    
    // CRITICAL: Clean up any locks held by this client on disconnect
    if (has_lock) {
        LOG_SS(LOG_WARN, "Client disconnected while holding lock on %s sentence %d, forcing cleanup",
                    locked_filename, locked_sentence);
        unlock_sentence(locked_filename, locked_sentence);
        close_write_session(locked_filename, locked_sentence, locked_username);
    }
    
    close(client_sock);
    LOG_SS(LOG_INFO, "Client disconnected");
}
// Thread wrapper for handle_client
void* handle_client_thread(void* arg) {
    int client_sock = *(int*)arg;
    free(arg);
    handle_client(client_sock);
    return NULL;
}

void register_with_name_server()
{
    LOG_SS(LOG_INFO, "Registering with Name Server...");

    int ns_sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    // Set socket timeout for registration
    struct timeval timeout;
    timeout.tv_sec = 5;  // 5 second timeout
    timeout.tv_usec = 0;
    setsockopt(ns_sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    if (connect(ns_sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        LOG_SS(LOG_ERROR, "Failed to connect to Name Server at %s:%d",
                    get_name_server_ip(), NAME_SERVER_PORT);
        close(ns_sock);
        return;
    }

    // Prepare registration info
    StorageServerInfo ss_info = {0};
    ss_info.id = requested_server_id;  // Send our server ID for reconnection detection
    strcpy(ss_info.ip, get_storage_server_ip());
    ss_info.nm_port = current_port;
    ss_info.client_port = current_port;
    ss_info.file_count = 0;

    // Mark this as SS registration
    Message reg_msg = {0};
    reg_msg.type = CMD_SS_REGISTER;

    // First send registration message
    send(ns_sock, &reg_msg, sizeof(Message), 0);

    // Then send SS info
    send(ns_sock, &ss_info, sizeof(StorageServerInfo), 0);

    // Wait for response
    Message response;
    int recv_result = recv(ns_sock, &response, sizeof(Message), 0);

    if (recv_result <= 0)
    {
        LOG_SS(LOG_ERROR, "Registration timeout or connection closed");
        close(ns_sock);
        return;
    }

    if (response.error_code == SUCCESS)
    {
        assigned_ss_id = response.word_index;  // ← SAVE THE ASSIGNED ID
        LOG_SS(LOG_INFO, "Successfully registered with Name Server (ID: %d)",
                    assigned_ss_id);
    }
    else
    {
        LOG_SS(LOG_ERROR, "Registration failed");
    }

    close(ns_sock);
}

// Notify Name Server that a write has completed (for asynchronous replication)
void notify_write_completion(const char *filename)
{
    if (assigned_ss_id == -1) {
        LOG_SS(LOG_WARN, "Cannot notify write - not registered yet");
        return;
    }
    
    int ns_sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(ns_sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        LOG_SS(LOG_WARN, "Failed to notify NS of write completion");
        close(ns_sock);
        return;
    }

    // Gather file metadata (size, modified time, word_count, char_count) to send to Name Server
    char filepath[MAX_PATH];
    snprintf(filepath, sizeof(filepath), "%s/%s", storage_path, filename);
    struct stat st;
    char meta_info[256] = "";
    int word_count = 0;
    int char_count = 0;

    if (stat(filepath, &st) == 0) {
        // Read file content to compute words/chars
        FILE *f = fopen(filepath, "r");
        if (f) {
            char buf[MAX_BUFFER];
            size_t r = fread(buf, 1, sizeof(buf) - 1, f);
            buf[r] = '\0';
            fclose(f);

            // char_count: total bytes
            char_count = (int)strlen(buf);

            // word_count: split on whitespace
            char tmp[MAX_BUFFER];
            strncpy(tmp, buf, sizeof(tmp)-1);
            tmp[sizeof(tmp)-1] = '\0';
            char *tok = strtok(tmp, " \t\n\r");
            while (tok) { word_count++; tok = strtok(NULL, " \t\n\r"); }
        }

        // Format: <size>:<modified_unix>:<words>:<chars>
        snprintf(meta_info, sizeof(meta_info), "%zu:%ld:%d:%d", (size_t)st.st_size, (long)st.st_mtime, word_count, char_count);
    }

    Message notify_msg = {0};
    notify_msg.type = CMD_NOTIFY_WRITE;
    strcpy(notify_msg.filename, filename);
    // Attach meta_info in data so NS can update its metadata
    strncpy(notify_msg.data, meta_info, sizeof(notify_msg.data)-1);
    notify_msg.word_index = assigned_ss_id;  // Send our SS ID

    send(ns_sock, &notify_msg, sizeof(Message), 0);
    
    // Wait for acknowledgment
    Message response;
    recv(ns_sock, &response, sizeof(Message), 0);
    
    close(ns_sock);
    
    LOG_SS(LOG_DEBUG, "Notified NS of write completion for %s", filename);
}

void start_server_on_port(int port)
{
    int server_sock, client_sock;
    struct sockaddr_in server_addr, client_addr;
    socklen_t addr_len = sizeof(client_addr);

    // Create socket
    server_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (server_sock < 0)
    {
        LOG_SS(LOG_ERROR, "Socket creation failed");
        return;
    }

    // Allow reuse of address
    int opt = 1;
    setsockopt(server_sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    // Setup address
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(port);

    // Bind
    if (bind(server_sock, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0)
    {
        LOG_SS(LOG_ERROR, "Bind failed on port %d", port);
        close(server_sock);
        return;
    }

    // Listen
    if (listen(server_sock, 10) < 0)
    {
        LOG_SS(LOG_ERROR, "Listen failed");
        close(server_sock);
        return;
    }

    LOG_SS(LOG_INFO, "Listening on 0.0.0.0:%d (accepting remote connections)", port);

    // Register with Name Server now that we're listening
    register_with_name_server();

    // Accept loop with threading for concurrent clients
    while (1)
    {
        client_sock = accept(server_sock, (struct sockaddr *)&client_addr, &addr_len);
        if (client_sock < 0)
        {
            LOG_SS(LOG_ERROR, "Accept failed");
            continue;
        }

        LOG_SS(LOG_INFO, "Client connected from %s", inet_ntoa(client_addr.sin_addr));
        
        // Create thread for this client
        pthread_t thread;
        int* sock_ptr = malloc(sizeof(int));
        *sock_ptr = client_sock;
        
        if (pthread_create(&thread, NULL, handle_client_thread, sock_ptr) != 0) {
            LOG_SS(LOG_ERROR, "Failed to create thread for client");
            close(client_sock);
            free(sock_ptr);
            continue;
        }
        
        // Detach thread so it cleans up automatically
        pthread_detach(thread);
    }

    close(server_sock);
}
void test_sentence_parser() {
    printf("\n========== SENTENCE PARSER TEST ==========\n");
    
    // Test 1: Basic sentences
    char test1[] = "Hello world. This is a test! How are you?";
    char sentences1[MAX_SENTENCES][MAX_SENTENCE_LENGTH];
    int count1 = parse_sentences(test1, sentences1);
    
    printf("\nTest 1: Basic sentences\n");
    printf("Input: \"%s\"\n", test1);
    printf("Found %d sentences:\n", count1);
    for (int i = 0; i < count1; i++) {
        printf("  [%d]: '%s'\n", i, sentences1[i]);
    }
    
    // Test 2: Sentence with e.g.
    char test2[] = "I like e.g. programming. It is fun!";
    char sentences2[MAX_SENTENCES][MAX_SENTENCE_LENGTH];
    int count2 = parse_sentences(test2, sentences2);
    
    printf("\nTest 2: Sentence with 'e.g.'\n");
    printf("Input: \"%s\"\n", test2);
    printf("Found %d sentences:\n", count2);
    for (int i = 0; i < count2; i++) {
        printf("  [%d]: '%s'\n", i, sentences2[i]);
    }
    
    // Test 3: Word parsing
    char sentence[] = "Hello world this is a test";
    char words[100][MAX_WORD_LENGTH];
    int word_count = parse_words(sentence, words);
    
    printf("\nTest 3: Word parsing\n");
    printf("Input: \"%s\"\n", sentence);
    printf("Found %d words:\n", word_count);
    for (int i = 0; i < word_count; i++) {
        printf("  [%d]: '%s'\n", i, words[i]);
    }
    
    printf("\n==========================================\n\n");
}

// Heartbeat thread - sends periodic heartbeat to Name Server
void* heartbeat_thread(void* arg) {
    (void)arg;
    
    // Wait for registration to complete
    while (assigned_ss_id == -1) {
        sleep(1);
        LOG_SS(LOG_DEBUG, "Waiting for registration to complete...");
    }
    
    LOG_SS(LOG_INFO, "Starting heartbeats with ID %d", assigned_ss_id);
    
    while (1) {
        sleep(5);  // Send heartbeat every 5 seconds
        
        int ns_sock = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in ns_addr;
        ns_addr.sin_family = AF_INET;
        ns_addr.sin_port = htons(NAME_SERVER_PORT);
        ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());
        
        if (connect(ns_sock, (struct sockaddr*)&ns_addr, sizeof(ns_addr)) < 0) {
            LOG_SS(LOG_WARN, "Heartbeat failed - NS unreachable");
            close(ns_sock);
            continue;
        }
        
        Message heartbeat = {0};
        heartbeat.type = CMD_SS_HEARTBEAT;
        heartbeat.word_index = assigned_ss_id;  // ← USE ASSIGNED ID
        
        send(ns_sock, &heartbeat, sizeof(Message), 0);
        
        Message response;
        recv(ns_sock, &response, sizeof(Message), 0);
        
        close(ns_sock);
        
        if (response.error_code == SUCCESS) {
            LOG_SS(LOG_DEBUG, "Heartbeat sent successfully (ID: %d)", assigned_ss_id);
        } else {
            LOG_SS(LOG_WARN, "Heartbeat rejected by NS (ID: %d)", assigned_ss_id);
        }
    }
    
    return NULL;
}

int main(int argc, char *argv[]) {
    int port = PORT;
    int server_id = SERVER_ID;
    
    // Allow server ID and port override via command line
    // Usage: ./bin/storage_server [server_id] [ns_port] [nm_port] [client_port]
    // Or simpler: ./bin/storage_server [server_id] [port]
    if (argc >= 2) {
        server_id = atoi(argv[1]);
    }
    if (argc >= 3) {
        port = atoi(argv[2]);
    }
    // Note: ns_port (argv[3]) and client_port (argv[4]) are ignored for now
    
    // Set global variables
    current_port = port;
    requested_server_id = server_id;  // Store for registration
    
    LOG_SS(LOG_INFO, "Storage Server starting (ID: %d, Port: %d)", server_id, port);
    
    // Use different storage path for each server
    char server_storage_path[MAX_PATH];
    snprintf(server_storage_path, sizeof(server_storage_path), "./storage/server%d", server_id);
    snprintf(storage_path, sizeof(storage_path), "%s/files", server_storage_path);
    snprintf(metadata_path, sizeof(metadata_path), "%s/metadata", server_storage_path);
    
    init_storage();
    init_sentence_manager();
    
    // RUN TEST
    // test_sentence_parser();
    
    // Start heartbeat thread
    pthread_t hb_thread;
    if (pthread_create(&hb_thread, NULL, heartbeat_thread, NULL) != 0) {
        LOG_SS(LOG_ERROR, "Failed to create heartbeat thread");
    } else {
        pthread_detach(hb_thread);
        LOG_SS(LOG_INFO, "Heartbeat thread started");
    }

    // Start zombie lock cleanup thread
    pthread_t zl_thread;
    if (pthread_create(&zl_thread, NULL, zombie_lock_cleanup_thread, NULL) != 0) {
        LOG_SS(LOG_ERROR, "Failed to create zombie lock cleanup thread");
    } else {
        pthread_detach(zl_thread);
        LOG_SS(LOG_INFO, "Zombie lock cleanup thread started");
    }

    // Start write-session cleanup thread (abandoned write sessions)
    pthread_t sc_thread;
    if (pthread_create(&sc_thread, NULL, session_cleanup_thread, NULL) != 0) {
        LOG_SS(LOG_ERROR, "Failed to create session cleanup thread");
    } else {
        pthread_detach(sc_thread);
        LOG_SS(LOG_INFO, "Write-session cleanup thread started");
    }

    // Start server - it will block here, so registration happens inside
    start_server_on_port(port);
    
    return 0;
}
