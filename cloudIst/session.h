#ifndef SESSION__H
#define SESSION__H

#include <sys/types.h>

#include "datacenter.h"
#include "../common/constants.h"
#include "../common/protocol.h"

/**
 * A connect request, as taken from the registration FIFO by the host task
 * and handed (through the producer-consumer buffer) to a worker task.
 *
 * NOTE: the buffer (1.6) stores these. Keep ONE definition of this struct
 * (here or in buffer.h) and include it from the other file.
 */
typedef struct {
    char req_pipe[MAX_PIPE_PATH_LENGTH];   // client -> server pipe (always '\0'-terminated)
    char resp_pipe[MAX_PIPE_PATH_LENGTH];  // server -> client pipe (always '\0'-terminated)
    unsigned int client_id;
    pid_t client_pid;
} ConnectRequest;

/**
 * Serves one client session, from the connect handshake until the client
 * disconnects (or disappears). Called by a worker task for each request
 * taken from the buffer. Blocks for the whole duration of the session.
 *
 * Does NOT unlink the client's FIFOs (the client does that).
 */
void session_run(DataCenter *dc, const ConnectRequest *req);

#endif // SESSION__H