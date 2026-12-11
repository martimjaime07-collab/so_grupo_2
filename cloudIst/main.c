#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include <string.h>

#include "../common/parser.h"
#include "datacenter.h"
#include "../common/constants.h"
#include "../common/filesystem.h"
#include "buffer.h"
#include "session.h"   // session_run and host_loop (colleague's files)
#include "host.h"

// Arguments shared by every worker task. pthread_create passes a single
// void *, and a worker needs both the buffer and the Data Center.
typedef struct {
    DataCenter *dc;   // Data Center handed to every session.
    Buffer *buffer;   // Buffer where the host task puts connect requests.
} WorkerArgs;

// Worker task: takes one connect request at a time from the buffer and
// serves that client's whole session. Never returns.
static void *worker(void *arg) {
    WorkerArgs *args = (WorkerArgs *)arg;

    while (1) {
        ConnectRequest req;
        buffer_remove(args->buffer, &req);   // blocks until a client arrives
        session_run(args->dc, &req);         // blocks until the client leaves
    }

    return NULL;
}

int main(int argc, char **argv){
    // Nothing has been created yet, so errors up to datacenter_init()
    // just return: there is nothing to release.
    if (argc != 8) {
        fprintf(stderr, "Usage: %s <servers> <ram> <disk> <cpus> <num_cores> <max_clients> <FIFO_name>\n", argv[0]);
        return 1;
    }

    size_t servers;
    size_t ram;
    size_t disk;
    double cpu;
    size_t num_cores;
    size_t max_clients;

    if (parse_size_t_arg(argv[1], &servers) != 0 ||
            parse_size_t_arg(argv[2], &ram) != 0 ||
            parse_size_t_arg(argv[3], &disk) != 0 ||
            parse_double_arg(argv[4], &cpu) != 0 ||
            parse_size_t_arg(argv[5], &num_cores) != 0 ||
            parse_size_t_arg(argv[6], &max_clients) != 0 ||
            num_cores == 0 || max_clients == 0) {
        fprintf(stderr, "Invalid command line arguments.\n");
        return 1;
    }

    // Ignore SIGPIPE: writing to the pipe of a client that died must not
    // kill the server; write() fails with EPIPE instead and the session ends.
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGPIPE, &sa, NULL) == -1) {
        perror("Failed to ignore SIGPIPE");
        return 1;
    }
    
    // Block SIGALRM before any thread is created: new threads inherit the
    // signal mask, so every thread (waiter, workers, host) starts with it
    // blocked. Only the timeout thread unblocks it, so the periodic timer
    // signal is always delivered to that thread and never interrupts a
    // blocking call (read, waitpid) in the others.
    sigset_t alarm_set;
    sigemptyset(&alarm_set);
    sigaddset(&alarm_set, SIGALRM);
    int err = pthread_sigmask(SIG_BLOCK, &alarm_set, NULL);
    if ( err != 0){
        fprintf(stderr, "Failed to block SIGALRM: %s\n", strerror(err));
        return 1;
    }

    DataCenter dc;
    if (datacenter_init(&dc)) {
        return 1;
    }

    // From here until the workers are created, errors go to cleanup,
    // which releases the Data Center.
    int result = 1;

    Resources resources = {
        .ram = ram,
        .disk = disk,
        .cpu = cpu
    };

    if (datacenter_run(&dc, servers, &resources, num_cores) != 0) {
        fprintf(stderr, "Failed to configure Data Center.\n");
        goto cleanup;
    }

    Buffer buffer;
    if (buffer_init(&buffer, max_clients) != 0) {
        fprintf(stderr, "Failed to initialize the connection buffer.\n");
        goto cleanup;
    }

    // One WorkerArgs for all workers: they only read it. It lives in main's
    // stack, which is fine because main never returns while they run.
    WorkerArgs worker_args = {
        .dc = &dc,
        .buffer = &buffer
    };

    // From here on there is no going back: the workers use dc, buffer and
    // worker_args, which live in main, so nothing may be destroyed.
    for (size_t i = 0; i < max_clients; i++) {
        pthread_t tid;
        if (pthread_create(&tid, NULL, worker, &worker_args) != 0) {
            fprintf(stderr, "Failed to create worker task.\n");
            return 1;
        }
    }

    // The main task becomes the host task: it only returns on error.
    host_loop(argv[7], &buffer);
    fprintf(stderr, "Host task stopped.\n");
    return 1;

cleanup:
    // Only reached before the workers exist: release the Data Center.
    datacenter_destroy(&dc);
    return result;
}