#ifndef HOST__H
#define HOST__H

#include "buffer.h"

/**
 * Host task: creates the registration FIFO and, forever, reads connect
 * requests from it and inserts them in the producer-consumer buffer.
 *
 * @param fifo Pathname of the registration FIFO (7th server argument).
 * @param buffer Buffer shared with the worker tasks.
 *
 * @return 1 on error (it only returns on error).
 */
int host_loop(const char *fifo, Buffer *buffer);

#endif // HOST__H