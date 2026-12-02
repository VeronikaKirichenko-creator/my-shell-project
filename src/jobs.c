//таблица заданий и управление заданиями.
#include "common.h"
#include "jobs.h"
#include "memory.h"
#include "signals.h"
#include "state.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define JOBS_START_SIZE 8          
#define STATE_WIDTH     24         
#define MS_PER_SEC      1000L
#define NS_PER_MS       1000000L
#define NS_PER_SEC      1000000000L

void add_ms(struct timespec base, long ms, struct timespec* out) {
    out->tv_sec = base.tv_sec + ms / MS_PER_SEC;
    out->tv_nsec = base.tv_nsec + (ms % MS_PER_SEC) * NS_PER_MS;
    if(out->tv_nsec >= NS_PER_SEC) {
        out->tv_sec++;
        out->tv_nsec -= NS_PER_SEC;
    }
}

void jobs_wait_bg_block(void) {
    if(bg_until.tv_sec == 0 && bg_until.tv_nsec == 0) return;
    while(clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &bg_until, NULL) == EINTR) {
    }
    bg_until.tv_sec = 0;
    bg_until.tv_nsec = 0;
}

void jobs_init_shell(bool interactive) {
    shell_pid = getpid();
    shell_pgid = getpgrp();
    shell_interactive = interactive;
    if(!interactive) {
        signals_init_shell(false);
        return;
    }

    for(;;) {
        pid_t fg = tcgetpgrp(STDIN_FILENO);
        if(fg < 0) {
            sh_perror("tcgetpgrp");
            signals_init_shell(true);
            sh_error(NULL, "no job control in this shell");
            return;
        }
        if(fg == getpgrp()) break;
        if(kill(-getpgrp(), SIGTTIN) < 0) sh_perror("kill");
    }
    original_pgrp = getpgrp();

    signals_init_shell(true);

    if(getpgrp() != shell_pid && setpgid(0, shell_pid) < 0) {
        sh_perror("setpgid");
        sh_error(NULL, "no job control in this shell");
        return;
    }
    shell_pgid = shell_pid;

    if(tcsetpgrp(STDIN_FILENO, shell_pgid) < 0) {
        sh_perror("tcsetpgrp");
        return;
    }
    if(tcgetattr(STDIN_FILENO, &shell_settings) < 0) {
        sh_perror("tcgetattr");
        return;
    }
    job_control = true;
}

bool job_control_active(void) {
    return job_control && getpid() == shell_pid;
}

void jobs_shutdown(void) {
    if(shell_interactive && getpid() == shell_pid) {
        jobs_update();
        for(int i = 0; i < jobs.count; i++) {
            Job* j = &jobs.vector[i];
            if(j->status == J_DONE) continue;
            if(job_send_signal(j, SIGHUP) < 0 && errno != ESRCH) sh_perror("kill");
            if(j->status == J_STOPPED && job_send_signal(j, SIGCONT) < 0 && errno != ESRCH) sh_perror("kill");
        }
    }
    if(job_control_active() && original_pgrp != shell_pgid) {
        if(tcsetpgrp(STDIN_FILENO, original_pgrp) < 0 && errno != EPERM && errno != ESRCH) sh_perror("tcsetpgrp");
    }
    jobs_free_all();
}

static bool strip_ampersand(char* name) {
    size_t n = strlen(name);
    while(n > 0 && (name[n - 1] == ' ' || name[n - 1] == '\t')) n--;
    bool amp = n > 0 && name[n - 1] == '&';
    if(amp) {
        n--;
        while(n > 0 && (name[n - 1] == ' ' || name[n - 1] == '\t')) n--;
    }
    name[n] = '\0';
    return amp;
}

Job* jobs_add(pid_t pgid, const char* name) {
    int id = 1;
    for(int i = 0; i < jobs.count; i++) {
        if(jobs.vector[i].id >= id) id = jobs.vector[i].id + 1;
    }
    if(jobs.count == jobs.capacity) {
        jobs.capacity = jobs.capacity ? jobs.capacity * 2 : JOBS_START_SIZE;
        jobs.vector = er_realloc(jobs.vector, (size_t)jobs.capacity * sizeof(Job));
    }
    Job* j = &jobs.vector[jobs.count++];
    memset(j, 0, sizeof(*j));
    j->id = id;
    j->pgid = pgid;
    j->has_group = job_control_active();
    j->name = er_strdup(name);
    j->background = strip_ampersand(j->name);
    j->procs = er_malloc(sizeof(Proc));
    j->procs[0].pid = pgid;
    j->procs[0].state = P_RUNNING;
    j->procs[0].wstatus = 0;
    j->nprocs = 1;
    j->status = J_RUNNING;
    j->notified = false;
    j->order = ++order_counter;
    return j;
}

void job_set_procs(Job* job, const pid_t* pids, int count) {
    free(job->procs);
    job->procs = er_malloc((size_t)count * sizeof(Proc));
    for(int i = 0; i < count; i++) {
        job->procs[i].pid = pids[i];
        job->procs[i].state = P_RUNNING;
        job->procs[i].wstatus = 0;
    }
    job->nprocs = count;
}

static void refresh_status(Job* job) {
    JobStatus old = job->status;
    bool all_done = true;
    bool any_running = false;
    for(int i = 0; i < job->nprocs; i++) {
        if(job->procs[i].state != P_DONE) all_done = false;
        if(job->procs[i].state == P_RUNNING) any_running = true;
    }
    if(all_done) job->status = J_DONE;
    else if(any_running) job->status = J_RUNNING;
    else job->status = J_STOPPED;

    if(job->status != old) {
        job->notified = false;
        if(job->status == J_STOPPED) job->order = ++order_counter;
    }
}

void job_set_proc_status(Job* job, int index, int wstatus) {
    Proc* p = &job->procs[index];
    if(WIFSTOPPED(wstatus)) {
        p->state = P_STOPPED;
        p->wstatus = wstatus;
    } else if(WIFCONTINUED(wstatus)) {
        p->state = P_RUNNING;
    } else {
        p->state = P_DONE;
        p->wstatus = wstatus;
    }
    refresh_status(job);
}

void jobs_remove(Job* job) {
    int index = (int)(job - jobs.vector);
    free(job->name);
    free(job->procs);
    memmove(&jobs.vector[index], &jobs.vector[index + 1],
            (size_t)(jobs.count - index - 1) * sizeof(Job));
    jobs.count--;
}

void jobs_free_all(void) {
    for(int i = 0; i < jobs.count; i++) {
        free(jobs.vector[i].name);
        free(jobs.vector[i].procs);
    }
    free(jobs.vector);
    jobs.vector = NULL;
    jobs.count = 0;
    jobs.capacity = 0;
    free(orphans);
    orphans = NULL;
    orphan_count = 0;
}

void jobs_disown(Job* job) {
    for(int i = 0; i < job->nprocs; i++) {
        if(job->procs[i].state == P_DONE) continue;
        orphans = er_realloc(orphans, (size_t)(orphan_count + 1) * sizeof(pid_t));
        orphans[orphan_count++] = job->procs[i].pid;
    }
    jobs_remove(job);
}

static void reap_orphans(void) {
    for(int i = 0; i < orphan_count;) {
        pid_t r;
        do {
            r = waitpid(orphans[i], NULL, WNOHANG);
        } while(r < 0 && errno == EINTR);
        if(r == 0) {
            i++;
            continue;
        }
        orphans[i] = orphans[--orphan_count];
    }
}

int jobs_count_stopped(void) {
    int n = 0;
    for(int i = 0; i < jobs.count; i++) {
        if(jobs.vector[i].status == J_STOPPED) n++;
    }
    return n;
}

void jobs_update(void) {
    reap_orphans();
    for(int i = 0; i < jobs.count; i++) {
        Job* j = &jobs.vector[i];
        for(int k = 0; k < j->nprocs; k++) {
            if(j->procs[k].state == P_DONE) continue;
            int st = 0;
            pid_t r;
            do {
                r = waitpid(j->procs[k].pid, &st, WNOHANG | WUNTRACED | WCONTINUED);
            } while(r < 0 && errno == EINTR);
            if(r == 0) continue;
            if(r < 0) {
                j->procs[k].state = P_DONE;
                refresh_status(j);
                continue;
            }
            job_set_proc_status(j, k, st);
        }
    }
}

static bool ranks_higher(Job* a, Job* b) {
    bool sa = a->status == J_STOPPED;
    bool sb = b->status == J_STOPPED;
    if(sa != sb) return sa;
    return a->order > b->order;
}

static void find_current(int* cur_id, int* prev_id) {
    Job* cur = NULL;
    Job* prev = NULL;
    for(int i = 0; i < jobs.count; i++) {
        Job* j = &jobs.vector[i];
        if(cur == NULL || ranks_higher(j, cur)) {
            prev = cur;
            cur = j;
        } else if(prev == NULL || ranks_higher(j, prev)) {
            prev = j;
        }
    }
    *cur_id = cur ? cur->id : 0;
    *prev_id = prev ? prev->id : 0;
}

char job_marker(Job* job) {
    int cur = 0;
    int prev = 0;
    find_current(&cur, &prev);
    if(job->id == cur) return '+';
    if(job->id == prev) return '-';
    return ' ';
}

static int stop_signal(Job* job) {
    for(int i = job->nprocs - 1; i >= 0; i--) {
        if(job->procs[i].state == P_STOPPED && WIFSTOPPED(job->procs[i].wstatus)) {
            return WSTOPSIG(job->procs[i].wstatus);
        }
    }
    return SIGTSTP;
}

static void state_text(Job* job, Buf* out) {
    if(job->status == J_RUNNING) {
        buf_add_str(out, "Running");
    } else if(job->status == J_STOPPED) {
        switch(stop_signal(job)) {
            case SIGSTOP: buf_add_str(out, "Stopped (signal)"); break;
            case SIGTTIN: buf_add_str(out, "Stopped (tty input)"); break;
            case SIGTTOU: buf_add_str(out, "Stopped (tty output)"); break;
            default: buf_add_str(out, "Stopped"); break;
        }
    } else {
        int st = job->procs[job->nprocs - 1].wstatus;
        if(WIFSIGNALED(st)) buf_add_str(out, strsignal(WTERMSIG(st)));
        else if(WEXITSTATUS(st) != 0) buf_printf(out, "Exit %d", WEXITSTATUS(st));
        else buf_add_str(out, "Done");
    }
}

static char* format_line(Job* job, int cur, int prev) {
    char mark = ' ';
    if(job->id == cur) mark = '+';
    else if(job->id == prev) mark = '-';
    Buf state;
    buf_init(&state);
    state_text(job, &state);

    Buf line;
    buf_init(&line);
    buf_printf(&line, "[%d]%c  %-*s", job->id, mark, STATE_WIDTH, state.data);
    if(state.len >= STATE_WIDTH) buf_add_char(&line, ' ');
    buf_add_str(&line, job->name);
    if(job->background && job->status != J_DONE) buf_add_str(&line, " &");
    buf_add_char(&line, '\n');
    buf_free(&state);
    return buf_take(&line);
}

char* job_line(Job* job) {
    int cur = 0;
    int prev = 0;
    find_current(&cur, &prev);
    return format_line(job, cur, prev);
}

void jobs_notify(void) {
    int cur = 0;
    int prev = 0;
    find_current(&cur, &prev);
    for(int i = 0; i < jobs.count;) {
        Job* j = &jobs.vector[i];
        if(j->status == J_DONE) {
            if(!j->notified) {
                char* line = format_line(j, cur, prev);
                put_stderr(line);
                free(line);
            }
            jobs_remove(j);
            continue;
        }
        if(j->status == J_STOPPED && !j->notified) {
            if(stop_signal(j) == SIGTSTP) put_stderr("\n");
            char* line = format_line(j, cur, prev);
            put_stderr(line);
            free(line);
            j->notified = true;
        }
        i++;
    }
}

void jobs_forget_done(void) {
    for(int i = 0; i < jobs.count;) {
        if(jobs.vector[i].status == J_DONE) jobs_remove(&jobs.vector[i]);
        else i++;
    }
}

Job* jobs_find(const char* spec, const char** err) {
    *err = NULL;
    const char* s = spec[0] == '%' ? spec + 1 : spec;
    int cur = 0;
    int prev = 0;
    find_current(&cur, &prev);

    int id;
    if(s[0] == '\0' || strcmp(s, "%") == 0 || strcmp(s, "+") == 0) {
        id = cur;
    } else if(strcmp(s, "-") == 0) {
        id = prev;
    } else {
        char* end;
        long n = strtol(s, &end, DECIMAL_BASE);
        if(*end != '\0' || end == s) {
            *err = "job specification by command name is not supported";
            return NULL;
        }
        id = (int)n;
    }
    for(int i = 0; i < jobs.count; i++) {
        if(id != 0 && jobs.vector[i].id == id) return &jobs.vector[i];
    }
    return NULL;
}

int status_to_code(int wstatus) {
    if(WIFEXITED(wstatus)) return WEXITSTATUS(wstatus);
    if(WIFSIGNALED(wstatus)) return STATUS_SIGNAL + WTERMSIG(wstatus);
    if(WIFSTOPPED(wstatus)) return STATUS_SIGNAL + WSTOPSIG(wstatus);
    return STATUS_OK;
}

int job_exit_code(Job* job) {
    if(job->status == J_STOPPED) return STATUS_SIGNAL + stop_signal(job);
    return status_to_code(job->procs[job->nprocs - 1].wstatus);
}

bool job_wait(Job* job) {
    bool jc = job_control_active();
    for(int k = 0; k < job->nprocs; k++) {
        Proc* p = &job->procs[k];
        while(p->state != P_DONE && !(jc && p->state == P_STOPPED)) {
            int st = 0;
            pid_t r = waitpid(p->pid, &st, jc ? WUNTRACED : 0);
            if(r < 0) {
                if(errno == EINTR) {
                    if(signals_take_sigint()) return false;
                    continue;
                }
                p->state = P_DONE;
                refresh_status(job);
                break;
            }
            job_set_proc_status(job, k, st);
        }
    }
    return true;
}

static void take_terminal_back(void) {
    if(tcsetpgrp(STDIN_FILENO, shell_pgid) < 0) sh_perror("tcsetpgrp");
    if(tcsetattr(STDIN_FILENO, TCSADRAIN, &shell_settings) < 0) sh_perror("tcsetattr");
}

int job_foreground(Job* job) {
    job->background = false;
    if(tcsetpgrp(STDIN_FILENO, job->pgid) < 0) sh_perror("tcsetpgrp");
    for(int i = 0; i < job->nprocs; i++) {
        if(job->procs[i].state == P_STOPPED) job->procs[i].state = P_RUNNING;
    }
    refresh_status(job);
    if(job_send_signal(job, SIGCONT) < 0) sh_perror("fg");

    while(!job_wait(job)) {
    }
    take_terminal_back();

    int code = job_exit_code(job);
    if(job->status == J_DONE) jobs_remove(job);
    return code;
}

void job_continue_bg(Job* job) {
    for(int i = 0; i < job->nprocs; i++) {
        if(job->procs[i].state == P_STOPPED) job->procs[i].state = P_RUNNING;
    }
    refresh_status(job);
    job->background = true;
    job->order = ++order_counter;
    if(job_send_signal(job, SIGCONT) < 0) sh_perror("bg");
}

int job_send_signal(Job* job, int sig) {
    if(job->has_group) return kill(-job->pgid, sig);
    int rc = 0;
    int err = 0;
    for(int i = 0; i < job->nprocs; i++) {
        if(job->procs[i].state == P_DONE) continue;
        if(kill(job->procs[i].pid, sig) < 0) {
            rc = -1;
            err = errno;
        }
    }
    errno = err;
    return rc;
}
