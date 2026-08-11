/**
 * @file protocol.h
 * @brief Communication protocol definitions
 */

#ifndef PROTOCOL_H
#define PROTOCOL_H

#include "common.h"
#include "error_codes.h"

//=============================================================================
// MESSAGE TYPES
//=============================================================================

typedef enum {
    // File operations (Client -> Name Server)
    CMD_CREATE          = 1,
    CMD_READ            = 2,
    CMD_WRITE           = 3,
    CMD_DELETE          = 4,
    CMD_INFO            = 5,
    CMD_VIEW            = 6,
    CMD_LIST            = 7,
    CMD_STREAM          = 8,
    
    // Access control
    CMD_ADDACCESS       = 9,
    CMD_REMACCESS       = 10,
    CMD_UNDO            = 11,
    CMD_EXEC            = 12,

    // WRITE command flow
    CMD_WRITE_LOCK      = 13,   // Lock sentence for editing
    CMD_WRITE_WORD      = 14,   // Update word in sentence
    CMD_WRITE_UNLOCK    = 15,   // Unlock and save (ETIRW)
    
    // Replication (internal)
    CMD_REPLICATE_FILE  = 16,   // Replicate file content from primary to replica
    CMD_NOTIFY_WRITE    = 17,   // Storage server notifies NS of write completion
    
    // Checkpoint commands
    CMD_CHECKPOINT      = 18,   // Create a checkpoint
    CMD_VIEWCHECKPOINT  = 19,   // View checkpoint content
    CMD_REVERT          = 20,   // Revert to checkpoint
    CMD_LISTCHECKPOINTS = 21,   // List all checkpoints
    
    // Access Request commands
    CMD_REQUESTACCESS   = 22,   // Request access to file
    CMD_VIEWREQUESTS    = 23,   // View pending access requests
    CMD_APPROVEREQUEST  = 24,   // Approve access request
    CMD_DENYREQUEST     = 25,   // Deny access request
    
    // BONUS: Unique factor - Real-time collaboration awareness
    CMD_WHOISEDITING    = 29,   // Check who is currently editing a file
    
    // Storage Server registration
    CMD_SS_REGISTER     = 100,
    CMD_SS_HEARTBEAT    = 101,
    
    // Client registration
    CMD_CLIENT_REGISTER = 102,  // Client registers with Name Server
    
    // Name Server responses
    RESP_SUCCESS        = 200,
    RESP_ERROR          = 201,
    RESP_DATA           = 202,
    RESP_SS_INFO        = 203,
    RESP_STOP           = 204
} MessageType;

//=============================================================================
// FLAGS (for VIEW and ACCESS commands)
//=============================================================================

#define FLAG_NONE       0x00
#define FLAG_ALL        0x01    // -a flag (VIEW)
#define FLAG_LONG       0x02    // -l flag (VIEW)
#define ACCESS_READ     0x01    // -R flag (ADDACCESS)
#define ACCESS_WRITE    0x02    // -W flag (ADDACCESS)

//=============================================================================
// MESSAGE STRUCTURE
//=============================================================================

typedef struct {
    MessageType type;
    char username[MAX_USERNAME];
    char filename[MAX_FILENAME];
    char target_user[MAX_USERNAME];     // For access control
    char checkpoint_tag[MAX_FILENAME];  // ← ADD THIS LINE for checkpoint tag
    char data[MAX_BUFFER];
    int sentence_num;
    int word_index;
    int flags;
    ErrorCode error_code;
    int data_length;
} Message;

//=============================================================================
// WRITE SESSION (tracks active WRITE operations)
//=============================================================================

typedef struct {
    char filename[MAX_FILENAME];
    int sentence_num;
    char username[MAX_USERNAME];
    char temp_sentence[MAX_BUFFER];  // Temporary buffer for edits
    bool is_active;
    time_t start_time;
    int client_sock;  // To detect disconnection
} WriteSession;



//=============================================================================
// CLIENT INFO (for client registration)
//=============================================================================

typedef struct {
    char username[MAX_USERNAME];
    char ip[MAX_IP_LENGTH];
    int nm_port;            // Port for Name Server communication
    int ss_port;            // Port for Storage Server communication
    time_t connected_time;
    bool is_active;
} ClientInfo;

//=============================================================================
// STORAGE SERVER INFO
//=============================================================================

typedef struct {
    int id;
    char ip[MAX_IP_LENGTH];
    int nm_port;            // Port for Name Server
    int client_port;        // Port for Clients
    bool is_alive;
    time_t last_heartbeat;
    char files[MAX_FILES][MAX_FILENAME];
    int file_count;
} StorageServerInfo;

//=============================================================================
// FILE METADATA
//=============================================================================

typedef struct {
    char filename[MAX_FILENAME];
    char owner[MAX_USERNAME];
    int storage_server_id;  // Primary storage server (for backward compatibility)
    int replica_servers[REPLICATION_FACTOR];  // All replicas (including primary)
    int replica_count;      // Actual number of replicas
    time_t created_time;
    time_t modified_time;
    time_t accessed_time;
    size_t file_size;
    int word_count;
    int char_count;
    
    // Access control lists
    char read_users[MAX_USERS][MAX_USERNAME];
    int read_count;
    char write_users[MAX_USERS][MAX_USERNAME];
    int write_count;
} FileMetadata;

//=============================================================================
#endif // PROTOCOL_H