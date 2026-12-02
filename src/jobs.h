#ifndef JOBS_H
#define JOBS_H

#include "common.h"
#include <termios.h>
#include <time.h>

#define BG_BLOCK_MS 50

typedef enum { P_RUNNING,
               P_STOPPED,
               P_DONE } ProcState;

typedef enum { J_RUNNING,
               J_STOPPED,
               J_DONE } JobStatus;

typedef struct {
    pid_t pid;
    ProcState state;
    int wstatus;
} Proc;

typedef struct {
    int id;
    pid_t pgid;
    bool has_group;
    char* name;
    bool background;
    Proc* procs;
    int nprocs;
    JobStatus status;
    bool notified;
    long order;
} Job;

typedef struct {
    Job* vector;
    int count;
    int capacity;
} JobTable;

void add_ms(struct timespec base, long ms, struct timespec* out);

void jobs_wait_bg_block(void);

void jobs_init_shell(bool interactive);

void jobs_shutdown(void);

bool job_control_active(void);

Job* jobs_add(pid_t pgid, const char* name);

void job_set_procs(Job* job, const pid_t* pids, int count);

void job_set_proc_status(Job* job, int index, int wstatus);

void jobs_remove(Job* job);

void jobs_update(void);

void jobs_notify(void);

void jobs_forget_done(void);

Job* jobs_find(const char* spec, const char** err);

char job_marker(Job* job);

char* job_line(Job* job);

int job_exit_code(Job* job);

int status_to_code(int wstatus);

bool job_wait(Job* job);

void jobs_disown(Job* job);

int job_foreground(Job* job);

void job_continue_bg(Job* job);

int job_send_signal(Job* job, int sig);

int jobs_count_stopped(void);

void jobs_free_all(void);

#endif
