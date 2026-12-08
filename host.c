#include "host.h"

#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include "session.h"
#include "../common/filesystem.h"
#include "../common/protocol.h"

int host_loop(const char *fifo, Buffer *buffer) {

    unlink(fifo); // remove existing FIFO if it already exists
    if (mkfifo(fifo, 0640) != 0){ // owner can read and write, group members can read
        perror("mkfifo registration pipe");
        return 1;
    }

    int reg_r = open(fifo, O_RDONLY | O_CLOEXEC);   // blocks until the first client
    if (reg_r < 0){ // if problem opening file, cleanup
        perror("open registration pipe (read)");
        unlink(fifo);
        return 1;
    }
    // create fake writer so read_all doesnt receive EOF after reading client
    int reg_w = open(fifo, O_WRONLY | O_CLOEXEC);

    if (reg_w < 0){
        perror("open registration pipe (write)");
        close(reg_r);
        unlink(fifo);
        return 1; }

    // indefinite loop
    while(1){
        char msg[CONNECT_REQ_SIZE];
        // until client writes in fifo, program is stopped
        if (read_all(reg_r, msg, sizeof(msg)) != 1)
        {break;}
        if (msg[0] != OPCODE_CONNECT)
        {continue;}
        ConnectRequest req;
        session_parse_connect(msg, &req);
        buffer_insert(buffer, &req);
    }

    close(reg_r);
    close(reg_w);
    unlink(fifo);
    return 1;
}