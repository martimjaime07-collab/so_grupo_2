#ifndef PROTOCOL__H
#define PROTOCOL__H

#include "constants.h"
#include <stddef.h>
#include <sys/types.h>
#include <limits.h>


#define CONNECT_REQ_SIZE (sizeof(char) + MAX_PIPE_PATH_LENGTH + MAX_PIPE_PATH_LENGTH + sizeof(unsigned int) + sizeof(pid_t))
#define CONNECT_RESP_SIZE (sizeof(char) + 3 * sizeof(size_t) + sizeof(double))
#define DEFINE_REQ_SIZE (sizeof(char) + MAX_STRING_SIZE + 2 * MAX_PATH_SIZE + 2 * sizeof(size_t) + sizeof(double))
#define RESERVE_REQ_FIXED_SIZE (sizeof(char) + MAX_STRING_SIZE + sizeof(size_t))
#define RESERVE_ITEM_SIZE (MAX_STRING_SIZE + 2 * sizeof(size_t))
#define RESERVE_TIMEOUT_SIZE (sizeof(unsigned int))
#define RUN_REQ_SIZE (sizeof(char) + MAX_STRING_SIZE)
#define LIST_RESP_FIXED_SIZE (sizeof(char) + sizeof(size_t))
#define LIST_ENTRY_SIZE (MAX_VM_ID_STRING + MAX_STRING_SIZE + sizeof(unsigned int) + sizeof(size_t) + sizeof(char))
#define RESULT_SIZE (sizeof(char))

#define NO_TIMEOUT UINT_MAX 

typedef enum{
    OPCODE_CONNECT = 1, 
    OPCODE_DISCONNECT, 
    OPCODE_DEFINE, 
    OPCODE_RESERVE,
    OPCODE_RUN,
    OPCODE_LIST 
}Opcodes;

typedef struct{
    char vm_id[MAX_VM_ID_STRING];
    char vm_type_id[MAX_STRING_SIZE];
    unsigned int client_id;
    size_t server_id;
    char vm_state;
}VMListEntry;

typedef struct {
    char req_pipe[MAX_PIPE_PATH_LENGTH];   // client -> server pipe (always '\0'-terminated)
    char resp_pipe[MAX_PIPE_PATH_LENGTH];  // server -> client pipe (always '\0'-terminated)
    unsigned int client_id;
    pid_t client_pid;
} ConnectRequest;
#endif // PROTOCOL_H