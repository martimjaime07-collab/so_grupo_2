#ifndef BUFFER__H
#define BUFFER__H

#include "../common/protocol.h"
#include <pthread.h>
#include <stddef.h>

typedef struct{
    ConnectRequest* request;
    size_t capacity;
    size_t in;
    size_t out;
    size_t count;
    pthread_mutex_t lock;
    pthread_cond_t not_full;
    pthread_cond_t not_empty;
}Buffer;

int buffer_init(Buffer* buffer, size_t capacity);
void buffer_insert(Buffer* buffer, const ConnectRequest* connect);
void buffer_remove(Buffer* buffer, ConnectRequest* connect_out);
void buffer_destroy(Buffer* buffer);


#endif // BUFFER_H