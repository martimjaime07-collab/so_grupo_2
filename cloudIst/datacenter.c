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
#include <signal.h>
#include <sys/time.h>
#include "../common/parser.h"


static pthread_mutex_t print_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t alarm_received = 0;
static void alarm_handler(int sinal){
  (void) sinal;
  alarm_received = 1;  
}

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

// Sends sig to every VM of the reservation that has not been reaped yet.
// A NULL entry was already collected by waitpid, so its pid may be reused;
// pid 0 would signal the server's whole process group.
static void signal_reservation_vms(Reservation *res, int sig) {
  for (size_t j = 0; j < res->num_vms; j++) {
    if (res->vms[j] != NULL && res->vms[j]->pid > 0) {
      // ESRCH: the VM ended between the check and the kill.
      if (kill(res->vms[j]->pid, sig) == -1 && errno != ESRCH) {
        perror("Failed to signal VM");
      }
    }
  }
}

// Applies the timeout state machine to every running reservation:
// NONE --(timeout reached)--> SIGTERM, TERM_SENT --(2 s later)--> SIGKILL, DONE.
// Resources and the reservation itself are released by the waiting thread
// when it reaps the VMs. Must hold dc->lock before calling.
static void check_timeouts(DataCenter *dc) {
  struct timespec now;
  if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) {
    perror("Failed to read the clock");
    return;
  }

  for (size_t i = 0; i < dc->num_reservations; i++) {
    Reservation *res = &dc->reservations[i];

    if (res->timeout == NO_TIMEOUT) { continue; }
    if (res->state != RES_STATE_RUNNING) { continue; }

    if (res->timeout_state == TIMEOUT_STATE_NONE) {
      if (elapsed_seconds(now, res->start_time) >= (time_t)res->timeout) {
        signal_reservation_vms(res, SIGTERM);
        res->term_sent_time = now;
        res->timeout_state = TIMEOUT_STATE_TERM_SENT;
      }
    } else if (res->timeout_state == TIMEOUT_STATE_TERM_SENT) {
      // Counted from term_sent_time: SIGKILL comes 2 s after SIGTERM.
      if (elapsed_seconds(now, res->term_sent_time) >= 2) {
        signal_reservation_vms(res, SIGKILL);
        res->timeout_state = TIMEOUT_STATE_DONE;
      }
    }
  }
}

// Timeout thread: woken every 100 ms by SIGALRM (setitimer) to check the
// timeouts. It is the only thread with SIGALRM unblocked (main blocks it
// before any thread is created), so the signal is always delivered here.

static void* datacenter_timeout_thread(void * vigil){
  DataCenter* dc = (DataCenter*) vigil;

  sigset_t alarm_set;
  sigemptyset(&alarm_set);
  sigaddset(&alarm_set, SIGALRM);
  int err = pthread_sigmask(SIG_UNBLOCK, &alarm_set, NULL);
  if ( err != 0){
    fprintf(stderr, "Failed to unblock SIGALRM: %s\n", strerror(err));
    return NULL;}

  struct itimerval timer;
  memset(&timer, 0, sizeof(timer));
  timer.it_value.tv_sec = 0;
  timer.it_value.tv_usec = 100000;
  timer.it_interval.tv_sec = 0;
  timer.it_interval.tv_usec = 100000;
  if (setitimer(ITIMER_REAL, &timer, NULL) !=0 ){
    perror("Failed to start timeout timer");
    return NULL;
  }

  while(1){
    pause();
    pthread_mutex_lock(&dc->lock);
    if(dc->running == 0) {
      pthread_mutex_unlock(&dc->lock);
      break;}
    if (alarm_received == 1) {
      alarm_received = 0;
      check_timeouts(dc);
    }

    pthread_mutex_unlock(&dc->lock);
  }
   

  memset(&timer, 0, sizeof(timer));
  setitimer(ITIMER_REAL, &timer, NULL);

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

  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = alarm_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags=0;
  if(sigaction(SIGALRM, &sa, NULL) != 0){
    perror("Failed to install SIGALRM handler");
    pthread_mutex_destroy(&dc->lock);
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

  init_error = pthread_create(&dc->timeout_tid, NULL, datacenter_timeout_thread, (void*) dc);
  if (init_error != 0) {
    fprintf(stderr, "Failed to create timeout thread: %s\n",
            strerror(init_error));
    pthread_mutex_lock(&dc->lock);
    dc->running = 0;
    pthread_mutex_unlock(&dc->lock);
    pthread_join(dc->waiter_tid, NULL);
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
  pthread_join(dc->timeout_tid, NULL);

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
    if (spawn_all_vms(dc, res) != 0) {
        pthread_mutex_unlock(&dc->lock);
        return 1;
    }

    res->state = RES_STATE_RUNNING;

    clockid_t clockid = CLOCK_MONOTONIC;
    clock_gettime(clockid, &res->start_time);

    pthread_mutex_unlock(&dc->lock);

    return 0;
}




void datacenter_remove_client_reservations(DataCenter *dc, unsigned int client_id, pid_t client_pid) {
  pthread_mutex_lock(&dc->lock);

  // Go backwards: reservation_destroy() shifts the following reservations
  // down one position, so going forwards would skip one of them.
  size_t i = dc->num_reservations;
  while (i > 0) {
    i--;
    Reservation *res = &dc->reservations[i];

    // Only pending reservations of this client are removed; running ones
    // keep their VMs running after the client leaves.
    if (res->client_id != client_id || res->client_pid != client_pid)
      continue;

    if (res->state == RES_STATE_RUNNING) {
      res->client_pid = 0;
      continue;
    }

    if (res->state != RES_STATE_PENDING)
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