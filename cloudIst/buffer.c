#include <stdlib.h>
#include "buffer.h"


int buffer_init(Buffer* buffer, size_t capacity){
    buffer->capacity = capacity;
    buffer->request = malloc(capacity * sizeof(ConnectRequest));
    if(buffer->request == NULL){
        return 1;
    }
    buffer->count = 0;
    buffer->in = 0;
    buffer->out=0;
    pthread_mutex_init(&buffer->lock, NULL);
    pthread_cond_init(&buffer->not_full, NULL);
    pthread_cond_init(&buffer->not_empty, NULL);
    return 0;
    
}

void buffer_insert(Buffer* buffer, const ConnectRequest* connect){
    pthread_mutex_lock(&buffer->lock);
    while(buffer->count == buffer->capacity){
        pthread_cond_wait(&buffer->not_full, &buffer->lock);
    }
    buffer->request[buffer->in] = *connect;
    buffer->in = (buffer->in + 1) % buffer->capacity;
    buffer->count++;
    pthread_cond_signal(&buffer->not_empty);
    pthread_mutex_unlock(&buffer->lock);
}

void buffer_remove(Buffer* buffer, ConnectRequest* connect_out){
    pthread_mutex_lock(&buffer->lock);
    while(buffer->count == 0){
        pthread_cond_wait(&buffer->not_empty, &buffer->lock);
    }
    *connect_out = buffer->request[buffer->out];
    buffer->out = (buffer->out + 1) % buffer->capacity;
    buffer->count--;
    pthread_cond_signal(&buffer->not_full);
    pthread_mutex_unlock(&buffer->lock);
}


void buffer_destroy(Buffer* buffer){
    pthread_mutex_destroy(&buffer->lock);
    pthread_cond_destroy(&buffer->not_full);
    pthread_cond_destroy(&buffer->not_empty);
    free(buffer->request);
    buffer->request = NULL;
}