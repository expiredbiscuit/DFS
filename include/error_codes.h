/**
 * @file error_codes.h
 * @brief Error codes and messages
 */

#ifndef ERROR_CODES_H
#define ERROR_CODES_H

//=============================================================================
// ERROR CODES
//=============================================================================

typedef enum {
    SUCCESS                     = 0,
    
    // File errors
    ERR_FILE_NOT_FOUND          = 1,
    ERR_FILE_ALREADY_EXISTS     = 2,
    ERR_FILE_CREATE_FAILED      = 3,
    ERR_FILE_READ_FAILED        = 4,
    ERR_FILE_WRITE_FAILED       = 5,
    ERR_FILE_DELETE_FAILED      = 6,
    
    // Permission errors
    ERR_PERMISSION_DENIED       = 20,
    ERR_NOT_OWNER               = 21,
    ERR_NO_READ_ACCESS          = 22,
    ERR_NO_WRITE_ACCESS         = 23,
    ERR_ACCESS_LIST_FULL        = 24,

    // Lock errors
    ERR_SENTENCE_LOCKED         = 30,
    ERR_WRITE_IN_PROGRESS       = 31,
    ERR_LOCK_TIMEOUT            = 32,
    
    // Index errors
    ERR_INDEX_OUT_OF_RANGE      = 40,
    ERR_INVALID_SENTENCE_INDEX  = 41,
    ERR_INVALID_WORD_INDEX      = 42,
    ERR_SENTENCE_OUT_OF_RANGE   = 43,
    ERR_WORD_INDEX_OUT_OF_RANGE = 44,
    
    // Undo errors
    ERR_NO_UNDO_AVAILABLE       = 45,
    
    // Checkpoint errors
    ERR_CHECKPOINT_NOT_FOUND    = 46,
    
    // Network errors
    ERR_CONNECTION_FAILED       = 50,
    ERR_SEND_FAILED             = 51,
    ERR_RECEIVE_FAILED          = 52,
    
    // Server errors
    ERR_SERVER_DOWN             = 60,
    ERR_STORAGE_SERVER_DOWN     = 61,
    ERR_NAME_SERVER_DOWN        = 62,
    
    // Command errors
    ERR_INVALID_COMMAND         = 70,
    ERR_INVALID_ARGUMENTS       = 71,
    
    // Execution errors
    ERR_EXEC_FAILED             = 75,
    
    // User errors
    ERR_USER_NOT_FOUND          = 80,
    
    // Access request errors
    ERR_ALREADY_OWNER           = 85,
    ERR_ALREADY_HAS_ACCESS      = 86,
    ERR_REQUEST_QUEUE_FULL      = 87,
    ERR_REQUEST_NOT_FOUND       = 88,
    ERR_REQUEST_ALREADY_EXISTS  = 89,
    ERR_CANNOT_REQUEST_OWN_FILE = 90,
    
    ERR_UNKNOWN                 = 99
} ErrorCode;

//=============================================================================
// ERROR MESSAGES
//=============================================================================

static inline const char* get_error_message(ErrorCode code) {
    switch(code) {
        case SUCCESS:                   return "Success";
        case ERR_FILE_NOT_FOUND:        return "File not found";
        case ERR_FILE_ALREADY_EXISTS:   return "File already exists";
        case ERR_FILE_CREATE_FAILED:    return "Failed to create file";
        case ERR_FILE_READ_FAILED:      return "Failed to read file";
        case ERR_FILE_WRITE_FAILED:     return "Failed to write file";
        case ERR_FILE_DELETE_FAILED:    return "Failed to delete file";
        case ERR_PERMISSION_DENIED:     return "Permission denied";
        case ERR_NOT_OWNER:             return "Only file owner can perform this operation";
        case ERR_NO_READ_ACCESS:        return "No read access to file";
        case ERR_NO_WRITE_ACCESS:       return "No write access to file";
        case ERR_ACCESS_LIST_FULL:      return "Access list is full";
        
        case ERR_SENTENCE_LOCKED:       return "Sentence is locked by another user";
        case ERR_WRITE_IN_PROGRESS:     return "Write operation in progress";
        case ERR_LOCK_TIMEOUT:          return "Lock acquisition timeout";
        
        case ERR_INDEX_OUT_OF_RANGE:    return "Index out of range";
        case ERR_INVALID_SENTENCE_INDEX: return "Invalid sentence index";
        case ERR_INVALID_WORD_INDEX:    return "Invalid word index";
        case ERR_SENTENCE_OUT_OF_RANGE: return "Sentence index out of range";
        case ERR_WORD_INDEX_OUT_OF_RANGE: return "Word index out of range";
        
        case ERR_NO_UNDO_AVAILABLE:     return "No undo available for this file";
        
        case ERR_CHECKPOINT_NOT_FOUND:  return "Checkpoint not found";
        
        case ERR_CONNECTION_FAILED:     return "Connection failed";
        case ERR_SEND_FAILED:           return "Failed to send data";
        case ERR_RECEIVE_FAILED:        return "Failed to receive data";
        case ERR_SERVER_DOWN:           return "Server is down";
        case ERR_STORAGE_SERVER_DOWN:   return "Storage server is down";
        case ERR_NAME_SERVER_DOWN:      return "Name server is down";
        case ERR_INVALID_COMMAND:       return "Invalid command";
        case ERR_INVALID_ARGUMENTS:     return "Invalid arguments";
        
        case ERR_EXEC_FAILED:           return "Execution failed";
        
        case ERR_USER_NOT_FOUND:        return "User not found";
        
        case ERR_ALREADY_OWNER:         return "You already own this file";
        case ERR_ALREADY_HAS_ACCESS:    return "You already have this access";
        case ERR_REQUEST_QUEUE_FULL:    return "Request queue is full";
        case ERR_REQUEST_NOT_FOUND:     return "Request not found";
        case ERR_REQUEST_ALREADY_EXISTS: return "Access request already exists";
        case ERR_CANNOT_REQUEST_OWN_FILE: return "Cannot request access to own file";
        
        default:                        return "Unknown error";
    }
}

#endif // ERROR_CODES_H