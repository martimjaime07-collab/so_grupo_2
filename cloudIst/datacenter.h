#ifndef DATACENTER__H
#define DATACENTER__H

#include <stdio.h>
#include <sys/types.h>
#include <pthread.h>

#include "resources.h"
#include "../common/constants.h"
#include "../common/filesystem.h"
#include "../common/common.h"
#include "../common/protocol.h"


typedef struct DataCenter {
    Server *servers;                 // List of Servers.
    size_t num_servers;              // Number of Servers.

    pthread_mutex_t lock;     // Protects shared DataCenter state, including running.

    VMType vm_types[MAX_VM_TYPES];
    size_t num_vm_types;

    Reservation reservations[MAX_RESERVATIONS];
    size_t num_reservations;

    int running;                 
    pthread_t waiter_tid;
    pthread_t timeout_tid;           // Thread that enforces reservation timeouts.

    size_t local_cores;
} DataCenter;
/**
 * Thread-safe printf: prints to stdout while holding the print lock
 * and flushes stdout before returning.
 *
 * Must not be called by a child process after fork().
 *
 * @param format printf-style format string.
 */
void datacenter_printf(const char *format, ...)
    __attribute__((format(printf, 1, 2)));

/**
 * Initializes a Data Center.
 *
 * @param dc DataCenter being initialized.
 * 
 * @return 0 on success.
 * @return 1 on error.
 */
int datacenter_init(DataCenter *dc);

/**
 * Stops the VM waiter, waits for running VMs to finish, and frees the
 * Data Center's allocated resources.
 *
 * @param dc DatacCenter being destroyed.
 */
void datacenter_destroy(DataCenter *dc);

/**
 * Creates the Data Center's servers, each with the given resources,
 * and stores the number of local machine cores available to CloudIST.
 *
 * @param dc Pointer to the Data Center being configured.
 * @param num_servers Number of servers to create.
 * @param resources Pointer to the resources of each server.
 * @param local_cores Number of local machine cores selected for CloudIST.
 *
 * @return 0 on success.
 * @return 1 on error.
 */
int datacenter_run(DataCenter *dc, size_t num_servers, Resources *resources, size_t local_cores);

/**
 * Defines a VM for the Data Center
 *
 * @param dc Pointer to a Data Center.
 * @param type Pointer to VM type.
 * 
 * @return 0 on success.
 * @return 1 on error.
 */
int datacenter_define_VM(DataCenter *dc, struct VMType *type);

/**
 * Reserves a set of VMs for a given reservation.
 *
 * @param dc Pointer to a Data Center.
 * @param reservation Pointer to a Reservation.
 * 
 * @return 0 on success.
 * @return 1 on error.
 */
int datacenter_reserve(DataCenter *dc, Reservation *reservation);

/**
 * Removes every pending reservation (made with 'R' but not executed) of a
 * client, giving its VMs' resources back to their servers. Running
 * reservations and VM types are kept, but their client_pid is set to 0 so
 * no SIGUSR1 is sent to a client that already left. Takes the Data Center
 * lock itself.
 *
 * @param dc Pointer to a Data Center.
 * @param client_id Id of the client whose reservations are handled.
 * @param client_pid PID of that client's process.
 */
void datacenter_remove_client_reservations(DataCenter *dc, unsigned int client_id, pid_t client_pid);
/**
 * Lists the current state of the Data Center.
 *
 * @param dc Pointer to a Data Center.
 * 
 * @return 0 on success.
 * @return 1 on error.
 */
size_t datacenter_list(DataCenter *dc, VMListEntry *entries, size_t max_entries);
/**
 * Executes a reservation, launching the VMs.
 *
 * @param dc Pointer to a Data Center.
 * @param reservation_id ID of the reservation to execute.
 * 
 * @return 0 on success.
 * @return 1 on error.
 */
int datacenter_execute(DataCenter *dc, const char *reservation_id);



#endif // DATACENTER__H