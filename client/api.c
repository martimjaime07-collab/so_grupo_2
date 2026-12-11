#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "api.h"
#include "filesystem.h"   // read_all / write_all: 1 = ok, 0 = EOF, -1 = error
#include "parser.h"


/* ------------------------------------------------------------------ */
/* Session state: lives from cloudIst_connect to cloudIst_disconnect  */
/* ------------------------------------------------------------------ */

static int req_fd = -1;    // client -> server
static int resp_fd = -1;   // server -> client
static char req_path[MAX_PIPE_PATH_LENGTH];
static char resp_path[MAX_PIPE_PATH_LENGTH];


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

/* Writes a string into a fixed-size field of n bytes. The caller zeroed the
 * whole buffer first, so everything after the string is '\0'. */
static void put_str(char *buf, size_t *off, const char *src, size_t n) {
    size_t len = strnlen(src, n - 1);
    memcpy(buf + *off, src, len);
    *off += n;
}

/* Reads a fixed-size string field and forces the '\0' terminator. */
static void get_str(const char *buf, size_t *off, char *dst, size_t n) {
    get(buf, off, dst, n);
    dst[n - 1] = '\0';
}

/* Sends one request and reads the 1-byte result.
 * Returns 0 if the server answered result == 0, 1 otherwise. */
static int request_result(const char *msg, size_t len) {
    if (req_fd < 0 || resp_fd < 0) {
        return 1;                                   // no session
    }
    if (write_all(req_fd, msg, len) != 1) {
        return 1;
    }
    char result;
    if (read_all(resp_fd, &result, RESULT_SIZE) != 1) {
        return 1;
    }
    return result == 0 ? 0 : 1;
}

/* Closes our ends of the pipes and removes the FIFO files. */
static void cleanup_session(void) {
    if (req_fd >= 0) {
        close(req_fd);
        req_fd = -1;
    }
    if (resp_fd >= 0) {
        close(resp_fd);
        resp_fd = -1;
    }
    if (req_path[0] != '\0') {
        unlink(req_path);
        req_path[0] = '\0';
    }
    if (resp_path[0] != '\0') {
        unlink(resp_path);
        resp_path[0] = '\0';
    }
}


/* ------------------------------------------------------------------ */
/* Printing                                                           */
/* ------------------------------------------------------------------ */

void pretty_print_cloud_specs(size_t num_servers, size_t ram, size_t disk, double cpus) {
    printf("╔══════════════════════════════════════════╗\n");
    printf("║         CloudIST - Connected!            ║\n");
    printf("╠══════════════════════════════════════════╣\n");
    printf("║                                          ║\n");
    printf("║  Servers       : %-24zu║\n", num_servers);
    printf("║  RAM / Server  : %-24zu║\n", ram);
    printf("║  Disk / Server : %-24zu║\n", disk);
    printf("║  CPUs / Server : %-24.2f║\n", cpus);
    printf("║                                          ║\n");
    printf("╚══════════════════════════════════════════╝\n");
    printf("\n");
}

char *convert_vm_state_to_string(VMState state) {
    switch (state) {
        case VM_STATE_RESERVED:   return "RESERVED";
        case VM_STATE_RUNNING:    return "RUNNING";
        case VM_STATE_TERMINATED: return "TERMINATED";
        default:                  return "UNKNOWN";
    }
}

void print_vm(char * vm_id, char * vm_type_id, size_t server_id, char vm_state) {
    printf("VM ID : %s | VM Type: %s | Server ID: %zu | State: %s\n",
                vm_id,
                vm_type_id,
                server_id,
                convert_vm_state_to_string((VMState) vm_state));
}


/* ------------------------------------------------------------------ */
/* API                                                                */
/* ------------------------------------------------------------------ */

int cloudIst_connect(char const* req_pipe_path, char const* resp_pipe_path, char const* server_pipe_path, unsigned int client_id) {
    if (req_fd >= 0 || resp_fd >= 0) {
        return 1;                                   // already connected
    }
    if (strlen(req_pipe_path) >= MAX_PIPE_PATH_LENGTH ||
        strlen(resp_pipe_path) >= MAX_PIPE_PATH_LENGTH) {
        fprintf(stderr, "FIFO names must have at most %d characters.\n", MAX_PIPE_PATH_LENGTH - 1);
        return 1;
    }

    /* A write to a dead server would kill us with SIGPIPE and leave the FIFOs
     * behind; ignored, write_all just fails with EPIPE. */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGPIPE, &sa, NULL);

    /* 1. Create our two FIFOs (remove leftovers from a previous run first). */
    strncpy(req_path, req_pipe_path, sizeof(req_path) - 1);
    strncpy(resp_path, resp_pipe_path, sizeof(resp_path) - 1);
    unlink(req_path);
    unlink(resp_path);
    if (mkfifo(req_path, 0640) != 0) {
        perror("connect: mkfifo request pipe");
        req_path[0] = '\0';
        resp_path[0] = '\0';
        return 1;
    }
    if (mkfifo(resp_path, 0640) != 0) {
        perror("connect: mkfifo response pipe");
        cleanup_session();
        return 1;
    }

    /* 2. Send the connect request to the server's registration FIFO,
     *    in ONE write (<= PIPE_BUF, so it is atomic between clients). */
    int server_fd = open(server_pipe_path, O_WRONLY | O_CLOEXEC);
    if (server_fd < 0) {
        perror("connect: open server pipe");
        cleanup_session();
        return 1;
    }

    char request[CONNECT_REQ_SIZE];
    memset(request, 0, sizeof(request));
    char opcode = OPCODE_CONNECT;
    pid_t pid = getpid();
    size_t off = 0;
    put(request, &off, &opcode, sizeof(char));
    put_str(request, &off, req_path, MAX_PIPE_PATH_LENGTH);
    put_str(request, &off, resp_path, MAX_PIPE_PATH_LENGTH);
    put(request, &off, &client_id, sizeof(unsigned int));
    put(request, &off, &pid, sizeof(pid_t));

    int rc = write_all(server_fd, request, sizeof(request));
    close(server_fd);
    if (rc != 1) {
        fprintf(stderr, "connect: could not send the connect request.\n");
        cleanup_session();
        return 1;
    }

    /* 3. Open our pipes in the SAME order as the server: requests first, then
     *    responses. Each open() blocks until the server opens the other end
     *    (i.e. until a worker takes our request from the buffer). */
    req_fd = open(req_path, O_WRONLY | O_CLOEXEC);
    if (req_fd < 0) {
        perror("connect: open request pipe");
        cleanup_session();
        return 1;
    }
    resp_fd = open(resp_path, O_RDONLY | O_CLOEXEC);
    if (resp_fd < 0) {
        perror("connect: open response pipe");
        cleanup_session();
        return 1;
    }

    /* 4. Read the response: result | num_servers | ram | disk | cpus */
    char response[CONNECT_RESP_SIZE];
    if (read_all(resp_fd, response, sizeof(response)) != 1) {
        fprintf(stderr, "connect: no response from the server.\n");
        cleanup_session();
        return 1;
    }

    char result;
    size_t num_servers, ram, disk;
    double cpus;
    off = 0;
    get(response, &off, &result, sizeof(char));
    get(response, &off, &num_servers, sizeof(size_t));
    get(response, &off, &ram, sizeof(size_t));
    get(response, &off, &disk, sizeof(size_t));
    get(response, &off, &cpus, sizeof(double));

    if (result != 0) {
        fprintf(stderr, "connect: the server refused the connection.\n");
        cleanup_session();
        return 1;
    }

    //Print server's specifications to stdout
    pretty_print_cloud_specs(num_servers, ram, disk, cpus);
    return 0;
}


int cloudIst_disconnect(void) {
    if (req_fd < 0 || resp_fd < 0) {
        cleanup_session();
        return 1;                                   // no active session
    }

    /* No response to this request. Even if the send fails (server dead), we
     * still close and delete our FIFOs. */
    char opcode = OPCODE_DISCONNECT;
    int rc = write_all(req_fd, &opcode, sizeof(char)) == 1 ? 0 : 1;

    cleanup_session();
    return rc;
}

int cloudIst_define(VMType vm_type) {
    char msg[DEFINE_REQ_SIZE];
    memset(msg, 0, sizeof(msg));

    char opcode = OPCODE_DEFINE;
    size_t off = 0;
    put(msg, &off, &opcode, sizeof(char));
    put_str(msg, &off, vm_type.id, MAX_STRING_SIZE);
    put_str(msg, &off, vm_type.input_folder, MAX_PATH_SIZE);
    put_str(msg, &off, vm_type.exec_path, MAX_PATH_SIZE);
    put(msg, &off, &vm_type.required.ram, sizeof(size_t));
    put(msg, &off, &vm_type.required.disk, sizeof(size_t));
    put(msg, &off, &vm_type.required.cpu, sizeof(double));

    return request_result(msg, sizeof(msg));
}

int cloudIst_reserve(Reservation reservation) {
    if (reservation.items_count < 1 || reservation.items_count > MAX_RESERVATIONS_ITEMS) {
        return 1;
    }

    /* opcode | id | items_count | { vm_type_id | amount | server_id } * items_count | timeout */
    char msg[RESERVE_REQ_FIXED_SIZE + MAX_RESERVATIONS_ITEMS * RESERVE_ITEM_SIZE + RESERVE_TIMEOUT_SIZE];
    memset(msg, 0, sizeof(msg));

    char opcode = OPCODE_RESERVE;
    size_t off = 0;
    put(msg, &off, &opcode, sizeof(char));
    put_str(msg, &off, reservation.id, MAX_STRING_SIZE);
    put(msg, &off, &reservation.items_count, sizeof(size_t));
    for (size_t i = 0; i < reservation.items_count; i++) {
        put_str(msg, &off, reservation.items[i].vm_type_id, MAX_STRING_SIZE);
        put(msg, &off, &reservation.items[i].amount, sizeof(size_t));
        put(msg, &off, &reservation.items[i].server_id, sizeof(size_t));
    }
    put(msg, &off, &reservation.timeout, sizeof(unsigned int));

    /* `off` is the exact message size: only the used part is sent. */
    return request_result(msg, off);
}

int cloudIst_run(char *reservation_id) {
    char msg[RUN_REQ_SIZE];
    memset(msg, 0, sizeof(msg));

    char opcode = OPCODE_RUN;
    size_t off = 0;
    put(msg, &off, &opcode, sizeof(char));
    put_str(msg, &off, reservation_id, MAX_STRING_SIZE);

    return request_result(msg, sizeof(msg));
}

int cloudIst_list_vms() {
    if (req_fd < 0 || resp_fd < 0) {
        return 1;
    }

    char opcode = OPCODE_LIST;
    if (write_all(req_fd, &opcode, sizeof(char)) != 1) {
        return 1;
    }

    /* Fixed part: result | num_vms */
    char fixed[LIST_RESP_FIXED_SIZE];
    if (read_all(resp_fd, fixed, sizeof(fixed)) != 1) {
        return 1;
    }
    char result;
    size_t num_vms;
    size_t off = 0;
    get(fixed, &off, &result, sizeof(char));
    get(fixed, &off, &num_vms, sizeof(size_t));
    if (result != 0) {
        return 1;
    }

    /* Then num_vms entries. All of them are read (and printed). */
    for (size_t i = 0; i < num_vms; i++) {
        char entry[LIST_ENTRY_SIZE];
        if (read_all(resp_fd, entry, sizeof(entry)) != 1) {
            return 1;
        }

        char vm_id[MAX_VM_ID_STRING];
        char vm_type_id[MAX_STRING_SIZE];
        unsigned int client_id;
        size_t server_id;
        char vm_state;

        off = 0;
        get_str(entry, &off, vm_id, MAX_VM_ID_STRING);
        get_str(entry, &off, vm_type_id, MAX_STRING_SIZE);
        get(entry, &off, &client_id, sizeof(unsigned int));
        get(entry, &off, &server_id, sizeof(size_t));
        get(entry, &off, &vm_state, sizeof(char));

        (void)client_id;   // print_vm (given format) does not show it
        print_vm(vm_id, vm_type_id, server_id, vm_state);
    }
    return 0;
}


int send_command(ParsedCommand *cmd) {

    switch (cmd->type) {
        case CMD_DEFINE:
            if (cloudIst_define(cmd->data.vmtype)) {
                fprintf(stderr, "Error defining VM type %s\n", cmd->data.vmtype.id);
            } else {
                fprintf(stdout, "Defined VM %s\n", cmd->data.vmtype.id);
            }
            break;

        case CMD_RESERVE:
            if (cloudIst_reserve(cmd->data.reservation)) {
                fprintf(stderr, "Error making reservation %s\n", cmd->data.reservation.id);
            } else {
                fprintf(stdout, "Reserved %s\n", cmd->data.reservation.id);
            }
            break;

        case CMD_EXECUTE:
            if (cloudIst_run(cmd->data.id)) {
                fprintf(stderr, "Failed to execute reservation %s.\n", cmd->data.id);
            } else {
                printf("Running reservation %s\n", cmd->data.id);
            }
            break;

        case CMD_LIST:
            if (cloudIst_list_vms()) {
                fprintf(stderr, "Failed to list VMs.\n");
            }
            break;

        case CMD_WAIT:
            if (cmd->data.delay > 0) {
                printf("Waiting...\n");
                struct timespec delay = {
                    .tv_sec = (time_t)(cmd->data.delay / 1000U),
                    .tv_nsec = (long)(cmd->data.delay % 1000U) * 1000000L
                };
                nanosleep(&delay, NULL);
            }
            break;

        case CMD_EMPTY:
            break;

        case CMD_HELP:
            break;

        case CMD_INVALID:
            return 1;

        case EOC:              // also what "Q" returns: end the loop, main calls cloudIst_disconnect
            return 1;

    }

    return 0;
}