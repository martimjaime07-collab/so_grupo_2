#include "datacenter.h"
#include "datacenter_utils.h"

#include <stdio.h>
#include <stdarg.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <unistd.h>

#include "../common/parser.h"


static pthread_mutex_t print_lock = PTHREAD_MUTEX_INITIALIZER;

void datacenter_printf(const char *format, ...) {
  va_list args;

  pthread_mutex_lock(&print_lock);

  va_start(args, format);
  vprintf(format, args);
  va_end(args);

  fflush(stdout);

  pthread_mutex_unlock(&print_lock);
}

void * datacenter_vm_wait_thread(void *arg) {
  DataCenter *dc = (DataCenter *) arg;

  while (1) {
    // Read running under the same lock used when shutdown changes it.
    pthread_mutex_lock(&dc->lock);
    int should_stop = !dc->running;
    pthread_mutex_unlock(&dc->lock);

    if (should_stop)
      break;

    int wstatus = 0;
    pid_t term_pid = waitpid(-1, &wstatus, 0);

    if (term_pid == -1 && errno == EINTR)
      continue;

    if (term_pid > 0) {
      vm_destroy(dc, term_pid);
    } else if (errno == ECHILD) {
      // No child is available; pause to avoid spinning while the waiter is idle.
      // There's a better way to do this, but it requires more complex synchronization.
      sleep(1);
    } else {
      perror("Failed to wait for VM");
      sleep(1);
    }
  }

  // Go backwards through the reservations to wait for all VMs to finish, since
  // removing reservations from the front of the list will shift the remaining reservations down.
  size_t i = dc->num_reservations;
  while (i > 0) {
    i--;
    wait_for_all_vms(dc, &dc->reservations[i]);
  }

  return NULL;
}

static time_t elapsed_seconds(struct timespec current_time, struct timespec start_time) {
    time_t secs = current_time.tv_sec - start_time.tv_sec; // Look only for the full second
    if (current_time.tv_nsec < start_time.tv_nsec) {       // If nanosecond is bigger on the start time, remove a second so
        secs -= 1;                                         // if it starts at 10:50 and gets checked at 12:10 it doesnt end way earlier
    }
    return secs;
}

static void * datacenter_vm_timeout_thread(void *arg) {   // FIX: static, it is only used in this file
  DataCenter *dc = (DataCenter *) arg;
  struct timespec interval = { .tv_sec = 0, .tv_nsec = 100 * 1000000L }; // NOVO: 100 ms between checks

  while (1) {

    struct timespec now;

    pthread_mutex_lock(&dc->lock);
    int should_stop = !dc->running;
    pthread_mutex_unlock(&dc->lock);

    if (should_stop) {
      break;
    }

    if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) {
      perror("clock_gettime");
      nanosleep(&interval, NULL);                          // FIX: nanosleep instead of sleep(1)
      continue;
    }

    pthread_mutex_lock(&dc->lock);
    for (size_t i = 0; i < dc->num_reservations; i++) {

      Reservation *res = &dc->reservations[i];

      if (res->timeout == NO_TIMEOUT) { continue; }
      if (res->state != RES_STATE_RUNNING) { continue; }
      if (res->timeout_state == TIMEOUT_STATE_DONE) { continue; }

      if (res->timeout_state == TIMEOUT_STATE_NONE) {
    if (elapsed_seconds(now, res->start_time) >= (time_t)res->timeout) {
        for (size_t j = 0; j < res->num_vms; j++) {
            if (res->vms[j] != NULL && res->vms[j]->pid > 0) {
                if (kill(res->vms[j]->pid, SIGTERM) == -1 && errno != ESRCH) {
                    perror("kill SIGTERM");
                }
            }
        }
        res->term_sent_time = now;
        res->timeout_state = TIMEOUT_STATE_TERM_SENT;
    }
}
      else if (res->timeout_state == TIMEOUT_STATE_TERM_SENT) {
        // FIX: conta desde o term_sent_time e compara com 2 s (nao com start_time/timeout)
        if (elapsed_seconds(now, res->term_sent_time) >= 2) {
          for (size_t j = 0; j < res->num_vms; j++) {
            if (res->vms[j] != NULL && res->vms[j]->pid > 0) {
              // FIX: SIGKILL em vez de SIGTERM
              if (kill(res->vms[j]->pid, SIGKILL) == -1 && errno != ESRCH) {
                perror("kill SIGKILL");
              }
            }
          }
          res->timeout_state = TIMEOUT_STATE_DONE;        // NOVO: nao voltar a matar
        }
      }
      // FIX: o "else if()" vazio foi removido; o DONE ja e saltado la em cima
    }

    pthread_mutex_unlock(&dc->lock);
    nanosleep(&interval, NULL);                            // FIX: nanosleep instead of sleep(1)
  }
  return NULL;
}


int datacenter_init(DataCenter *dc) {
  dc->servers = NULL;
  dc->num_servers = 0;
  dc->num_vm_types = 0;
  dc->num_reservations = 0;

  int init_error = pthread_mutex_init(&dc->lock, NULL);
  if (init_error != 0) {
    fprintf(stderr, "Failed to initialize Data Center mutex: %s\n",
            strerror(init_error));
    return 1;
  }

  dc->running = 1;
  init_error = pthread_create(&dc->waiter_tid, NULL, datacenter_vm_wait_thread, (void*) dc);
  if (init_error != 0) {
    fprintf(stderr, "Failed to create VM waiting thread: %s\n",
            strerror(init_error));
    pthread_mutex_destroy(&dc->lock);
    return 1;
  }

  return 0;
}

void datacenter_destroy(DataCenter *dc) {
  // Set the stop flag under the lock so the waiter sees it consistently.
  pthread_mutex_lock(&dc->lock);
  dc->running = 0;
  pthread_mutex_unlock(&dc->lock);

  pthread_join(dc->waiter_tid, NULL);

  for (size_t i = 0; i < dc->num_servers; i++) {
    for(size_t j = 0; j < dc->servers[i].num_hosted_vms; j++){
      free(dc->servers[i].hosted_vms[j]);
    }
  }
  free(dc->servers);
  pthread_mutex_destroy(&dc->lock);
}


int datacenter_run(DataCenter *dc, size_t num_servers, Resources *resources, size_t local_cores) {
  if (num_servers == 0 || resources->ram == 0 || resources->disk == 0 || resources->cpu <= 0.0) {
    fprintf(stderr, "Invalid configuration values.\n");
    return 1;
  }

  dc->servers = (Server*)malloc(num_servers*sizeof(Server));

  if(dc->servers == NULL){
    fprintf(stderr, "Failed to allocate memory for servers.\n");
    return 1;
  }

  for (size_t i = 0; i < num_servers; i++) {
    dc->servers[i].id = i+1;
    dc->servers[i].total = *resources;
    dc->servers[i].available = *resources;
    dc->servers[i].num_hosted_vms = 0;
  }

  dc->num_servers = num_servers;
  dc->local_cores = local_cores;

  

  return 0;
}

int datacenter_define_VM(DataCenter *dc, VMType *type){
    if (!file_exists(type->exec_path)) {
        fprintf(stderr, "Invalid executable path %s.\n", type->exec_path);
        return 1;
    }

    if (!path_exists(type->input_folder)) {
        fprintf(stderr, "Invalid input folder %s.\n", type->input_folder);
        return 1;
    }

    pthread_mutex_lock(&dc->lock);
    if(VMType_exists(dc, type->id) != NULL){
        pthread_mutex_unlock(&dc->lock);
        fprintf(stderr, "VM type with id %s already exists.\n", type->id);
        return 1;
    }

    if(dc->num_vm_types >= MAX_VM_TYPES){
        pthread_mutex_unlock(&dc->lock);
        fprintf(stderr, "Maximum of VM types reached.\n");
        return 1;
    }

    dc->vm_types[dc->num_vm_types++] = *type;

    pthread_mutex_unlock(&dc->lock);

    return 0;
}

int datacenter_reserve(DataCenter *dc, Reservation *reservation) {
    if(reservation_validate(dc, reservation)) {
        return 1;
    }

    while(1) {
        switch(reservation_try_apply(dc, reservation)) {
            case 0: // success
                return 0;

            case 2: // failure, don't try again
                return 1;

            case 1: // failure, resources in used

                fprintf(stderr, "No enough current capacity. Waiting...\n");
                // Wait for 1 second before trying again 
                //(could be improved with a condition variable to avoid busy waiting)
                sleep(1); 
                continue;

            default:
                return 1;
        }
    }  
}

int datacenter_execute(DataCenter *dc, const char *reservation_id) {
    pthread_mutex_lock(&dc->lock);
    Reservation *res = find_pending_reservation(dc, reservation_id);

    if (!res) {
        pthread_mutex_unlock(&dc->lock);
        return 1;
    }

    // Must be set before spawn_all_vms, otherwise might race with the waiting thread
    res->running_vms = res->num_vms;
    if (spawn_all_vms(res) != 0) {
        pthread_mutex_unlock(&dc->lock);
        return 1;
    }

    res->state = RES_STATE_RUNNING;

    clockid_t clockid = CLOCK_MONOTONIC;
    clock_gettime(clockid, &res->start_time);

    pthread_mutex_unlock(&dc->lock);

    return 0;
}




void datacenter_remove_client_reservations(DataCenter *dc, int client_id) {
  pthread_mutex_lock(&dc->lock);

  // Go backwards: reservation_destroy() shifts the following reservations
  // down one position, so going forwards would skip one of them.
  size_t i = dc->num_reservations;
  while (i > 0) {
    i--;
    Reservation *res = &dc->reservations[i];

    // Only pending reservations of this client are removed; running ones
    // keep their VMs running after the client leaves.
    if (res->client_id != client_id || res->state != RES_STATE_PENDING)
      continue;

    for (size_t k = 0; k < res->num_vms; k++) {
      VM *vm = res->vms[k];

      if (vm == NULL)
        continue;

      Server *server = vm->server;

      // Undo what reservation_apply() did: give the resources back...
      resources_add(&server->available, vm->type->required);

      // ...and remove the VM from the server's hosted VM list.
      for (size_t j = 0; j < server->num_hosted_vms; j++) {
        if (server->hosted_vms[j] == vm) {
          memmove(&server->hosted_vms[j], &server->hosted_vms[j + 1], (server->num_hosted_vms - j - 1) * sizeof(VM *));
          server->num_hosted_vms--;
          break;
        }
      }

      free(vm);
      res->vms[k] = NULL;
    }

    // A pending reservation has running_vms == 0, so it is removed here.
    // res must not be used after this call.
    reservation_destroy(dc, res);
  }

  pthread_mutex_unlock(&dc->lock);
}


size_t datacenter_list(DataCenter *dc, VMListEntry *entries, size_t max_entries) {
  pthread_mutex_lock(&dc->lock);
  size_t contador = 0;

  for (size_t i = 0; i < dc->num_servers; i++) {
    Server *server = &dc->servers[i];

    for (size_t j = 0; j < server->num_hosted_vms; j++) {
        VM *vm = server->hosted_vms[j];

        // The caller's array is full: stop without writing past its end.
        if (contador >= max_entries) {
            pthread_mutex_unlock(&dc->lock);
            return contador;
        }

        snprintf(entries[contador].vm_id, sizeof(entries[contador].vm_id), "%s", vm->id);
        snprintf(entries[contador].vm_type_id, sizeof(entries[contador].vm_type_id), "%s", vm->type ? vm->type->id : "");
        entries[contador].client_id = vm->client_id;
        entries[contador].server_id = server->id;
        entries[contador].vm_state = (char)vm->state;
        contador++;
    }
  }

  pthread_mutex_unlock(&dc->lock);

  return contador;
}

