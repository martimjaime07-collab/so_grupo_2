#ifndef SESSION__H
#define SESSION__H

#include <sys/types.h>

#include "datacenter.h"
#include "../common/constants.h"
#include "../common/protocol.h"


/**
 * Serves one client session, from the connect handshake until the client
 * disconnects (or disappears). Called by a worker task for each request
 * taken from the buffer. Blocks for the whole duration of the session.
 *
 * Does NOT unlink the client's FIFOs (the client does that).
 */
void session_run(DataCenter *dc, const ConnectRequest *req);


/**
 * Fills `req` from the CONNECT_REQ_SIZE bytes of a connect message (opcode
 * included) read from the registration FIFO.
 */
void session_parse_connect(const char *msg, ConnectRequest *req);

#endif // SESSION__H