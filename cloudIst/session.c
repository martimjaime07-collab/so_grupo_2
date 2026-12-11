#include "session.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../common/filesystem.h"   // read_all / write_all: 1 = ok, 0 = EOF, -1 = error

/* ------------------------------------------------------------------ */
/* Integration points with task 1.4 (data center).                    */
/* CONFIRM these two signatures with whoever does 1.4.                */
/* ------------------------------------------------------------------ */

/* Fills at most `max_entries` entries of `entries` and returns how many it
 * filled. Must copy everything under dc->lock and release it before
 * returning (we write to the pipe afterwards). */
extern size_t datacenter_list(DataCenter *dc, VMListEntry *entries, size_t max_entries);

/* Deletes the client's reservations that are NOT running (returns their
 * resources, frees their VMs). Keeps running reservations and VM types. */
extern void datacenter_remove_client_reservations(DataCenter *dc, unsigned int client_id, pid_t client_pid);

/* ------------------------------------------------------------------ */
/* Field-by-field (de)serialization helpers.                          */
/* Never send/receive a whole struct: the compiler adds padding.      */
/* ------------------------------------------------------------------ */

static void put(char *buf, size_t *off, const void *src, size_t n) {
    memcpy(buf + *off, src, n);
    *off += n;
}

static void get(const char *buf, size_t *off, void *dst, size_t n) {
    memcpy(dst, buf + *off, n);
    *off += n;
}

/* Reads a fixed-size string field into an array of the same size and
 * forces the '\0' terminator (never trust what comes from the pipe). */
static void get_str(const char *buf, size_t *off, char *dst, size_t n) {
    get(buf, off, dst, n);
    dst[n - 1] = '\0';
}

/* Turns the CONNECT_REQ_SIZE bytes read from the registration FIFO into a
 * ConnectRequest. The caller has already checked that msg[0] is OPCODE_CONNECT. */
void session_parse_connect(const char *msg, ConnectRequest *req) {
    size_t off = 1;                                  // skip the opcode
    get_str(msg, &off, req->req_pipe, sizeof(req->req_pipe));
    get_str(msg, &off, req->resp_pipe, sizeof(req->resp_pipe));
    get(msg, &off, &req->client_id, sizeof(unsigned int));
    get(msg, &off, &req->client_pid, sizeof(pid_t));
}

static int send_result(int fd, char result) {
    return write_all(fd, &result, RESULT_SIZE) == 1 ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* Handlers. Each returns 0 to keep the session going, 1 to end it.   */
/* The whole request is ALWAYS read before replying, so the stream    */
/* stays aligned even when the answer is an error.                    */
/* ------------------------------------------------------------------ */

static int handle_define(DataCenter *dc, int req_fd, int resp_fd) {
    char buf[DEFINE_REQ_SIZE - 1];
    if (read_all(req_fd, buf, sizeof(buf)) != 1) {
        return 1;
    }

    VMType type;
    memset(&type, 0, sizeof(type));

    size_t off = 0;
    get_str(buf, &off, type.id, sizeof(type.id));
    get_str(buf, &off, type.input_folder, sizeof(type.input_folder));
    get_str(buf, &off, type.exec_path, sizeof(type.exec_path));
    get(buf, &off, &type.required.ram, sizeof(size_t));
    get(buf, &off, &type.required.disk, sizeof(size_t));
    get(buf, &off, &type.required.cpu, sizeof(double));

    char result = (char)datacenter_define_VM(dc, &type);
    return send_result(resp_fd, result);
}

static int handle_reserve(DataCenter *dc, const ConnectRequest *req,
                          int req_fd, int resp_fd, int *has_reservation) {
    /* Fixed part: reservation_id | items_count */
    char fixed[RESERVE_REQ_FIXED_SIZE - 1];
    if (read_all(req_fd, fixed, sizeof(fixed)) != 1) {
        return 1;
    }

    char reservation_id[MAX_STRING_SIZE];
    size_t items_count;
    size_t off = 0;
    get_str(fixed, &off, reservation_id, sizeof(reservation_id));
    get(fixed, &off, &items_count, sizeof(size_t));

    /* The spec guarantees well-formed clients; if not, we cannot know how
     * many bytes follow, so the session is dropped. */
    if (items_count < 1 || items_count > MAX_RESERVATIONS_ITEMS) {
        return 1;
    }

    /* Items | timeout */
    char items[MAX_RESERVATIONS_ITEMS * RESERVE_ITEM_SIZE];
    if (read_all(req_fd, items, items_count * RESERVE_ITEM_SIZE) != 1) {
        return 1;
    }
    unsigned int timeout;
    if (read_all(req_fd, &timeout, RESERVE_TIMEOUT_SIZE) != 1) {
        return 1;
    }

    char result;
    if (*has_reservation) {
        result = 1;                      // only one reservation per session
    } else {
        Reservation reservation;
        memset(&reservation, 0, sizeof(reservation));

        memcpy(reservation.id, reservation_id, sizeof(reservation.id));
        reservation.items_count = items_count;
        reservation.client_id = req->client_id;
        reservation.client_pid = req->client_pid;
        reservation.timeout = timeout;

        size_t item_off = 0;
        for (size_t i = 0; i < items_count; i++) {
            get_str(items, &item_off, reservation.items[i].vm_type_id, MAX_STRING_SIZE);
            get(items, &item_off, &reservation.items[i].amount, sizeof(size_t));
            get(items, &item_off, &reservation.items[i].server_id, sizeof(size_t));
        }

        /* May block while waiting for free resources (same as part 1). */
        result = (char)datacenter_reserve(dc, &reservation);
        if (result == 0) {
            *has_reservation = 1;
        }
    }

    return send_result(resp_fd, result);
}

static int handle_run(DataCenter *dc, int req_fd, int resp_fd) {
    char buf[RUN_REQ_SIZE - 1];
    if (read_all(req_fd, buf, sizeof(buf)) != 1) {
        return 1;
    }

    char reservation_id[MAX_STRING_SIZE];
    size_t off = 0;
    get_str(buf, &off, reservation_id, sizeof(reservation_id));

    char result = (char)datacenter_execute(dc, reservation_id);
    return send_result(resp_fd, result);
}

static int handle_list(DataCenter *dc, int resp_fd) {
    /* num_servers never changes after datacenter_run, so no lock needed. */
    size_t capacity = dc->num_servers * MAX_HOSTED_VMS;
    VMListEntry *entries = malloc(capacity * sizeof(VMListEntry));

    size_t count = 0;
    char result = 0;
    if (entries == NULL) {
        result = 1;
    } else {
        count = datacenter_list(dc, entries, capacity);   // lock already released here
        if (count > capacity) {
            count = capacity;
        }
    }

    size_t total = LIST_RESP_FIXED_SIZE + count * LIST_ENTRY_SIZE;
    char *out = calloc(1, total);
    if (out == NULL) {
        free(entries);
        return 1;
    }

    size_t off = 0;
    put(out, &off, &result, sizeof(char));
    put(out, &off, &count, sizeof(size_t));
    for (size_t i = 0; i < count; i++) {
        put(out, &off, entries[i].vm_id, MAX_VM_ID_STRING);
        put(out, &off, entries[i].vm_type_id, MAX_STRING_SIZE);
        put(out, &off, &entries[i].client_id, sizeof(unsigned int));
        put(out, &off, &entries[i].server_id, sizeof(size_t));
        put(out, &off, &entries[i].vm_state, sizeof(char));
    }

    int rc = write_all(resp_fd, out, total) == 1 ? 0 : 1;   // ONE write for the whole reply
    free(out);
    free(entries);
    return rc;
}

static int send_connect_response(DataCenter *dc, int resp_fd) {
    /* All servers have the same resources (see datacenter_run); `total`
     * never changes, so no lock is needed. */
    char out[CONNECT_RESP_SIZE];
    memset(out, 0, sizeof(out));

    char result = 0;
    size_t num_servers = dc->num_servers;
    size_t ram = dc->servers[0].total.ram;
    size_t disk = dc->servers[0].total.disk;
    double cpus = dc->servers[0].total.cpu;

    size_t off = 0;
    put(out, &off, &result, sizeof(char));
    put(out, &off, &num_servers, sizeof(size_t));
    put(out, &off, &ram, sizeof(size_t));
    put(out, &off, &disk, sizeof(size_t));
    put(out, &off, &cpus, sizeof(double));

    return write_all(resp_fd, out, sizeof(out)) == 1 ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* Session                                                            */
/* ------------------------------------------------------------------ */

void session_run(DataCenter *dc, const ConnectRequest *req) {
    int req_fd = -1;
    int resp_fd = -1;
    int has_reservation = 0;

    /* Same order as the client: requests first, then responses. Each open()
     * blocks until the client opens the other end; a different order would
     * block both sides forever. */
    req_fd = open(req->req_pipe, O_RDONLY | O_CLOEXEC);
    if (req_fd < 0) {
        perror("session: open request pipe");
        goto done;
    }
    resp_fd = open(req->resp_pipe, O_WRONLY | O_CLOEXEC);
    if (resp_fd < 0) {
        perror("session: open response pipe");
        goto done;
    }

    if (send_connect_response(dc, resp_fd) != 0) {
        goto done;
    }

    for (;;) {
        char opcode;
        if (read_all(req_fd, &opcode, 1) != 1) {
            break;                                   // EOF / error: client is gone, same as disconnect
        }

        int end = 0;
        switch (opcode) {
        case OPCODE_DISCONNECT:
            end = 1;                                 // no response
            break;
        case OPCODE_DEFINE:
            end = handle_define(dc, req_fd, resp_fd);
            break;
        case OPCODE_RESERVE:
            end = handle_reserve(dc, req, req_fd, resp_fd, &has_reservation);
            break;
        case OPCODE_RUN:
            end = handle_run(dc, req_fd, resp_fd);
            break;
        case OPCODE_LIST:
            end = handle_list(dc, resp_fd);
            break;
        default:
            end = 1;                                 // unknown opcode: spec says it never happens
            break;
        }

        if (end) {
            break;
        }
    }

done:
    if (req_fd >= 0) {
        close(req_fd);
    }
    if (resp_fd >= 0) {
        close(resp_fd);
    }

    /* Free what this client left behind: pending reservations go away,
     * running ones (and VM types) stay. */
    datacenter_remove_client_reservations(dc, req->client_id, req->client_pid);
}