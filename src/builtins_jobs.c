// встроенные команды управления заданиями: jobs, fg, bg, kill, wait, disown.
#include "common.h"
#include "builtins.h"
#include "jobs.h"
#include "memory.h"
#include "signals.h"
#include "state.h"
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static Job* job_from_arg(const char* cmd, const char* arg) {
    const char* err;
    Job* j = jobs_find(arg ? arg : "%+", &err);
    if(j) return j;
    if(arg == NULL) sh_error(cmd, "current: no such job");
    else sh_error(cmd, "%s: %s", arg, err ? err : "no such job");
    return NULL;
}

int bi_jobs(int argc, char** argv) {
    if(argc > 1 && is_option(argv[1])) {
        sh_error("jobs", "%s: invalid option", argv[1]);
        return STATUS_SYNTAX;
    }
    jobs_update();
    int status = STATUS_OK;
    Buf out;
    buf_init(&out);
    for(int i = 0; i < jobs.count; i++) {
        Job* j = &jobs.vector[i];
        bool wanted = argc == 1;
        for(int a = 1; a < argc && !wanted; a++) {
            const char* err;
            wanted = jobs_find(argv[a], &err) == j;
        }
        if(!wanted) continue;
        char* line = job_line(j);
        buf_add_str(&out, line);
        free(line);
        j->notified = true;
    }
    for(int a = 1; a < argc; a++) {
        const char* err;
        if(jobs_find(argv[a], &err) == NULL) {
            sh_error("jobs", "%s: %s", argv[a], err ? err : "no such job");
            status = STATUS_FAIL;
        }
    }
    if(out.len > 0 && write_all(STDOUT_FILENO, out.data, out.len) < 0) status = write_error("jobs");
    buf_free(&out);

    for(int i = 0; i < jobs.count;) {
        if(jobs.vector[i].status == J_DONE && jobs.vector[i].notified) jobs_remove(&jobs.vector[i]);
        else i++;
    }
    return status;
}

int bi_fg(int argc, char** argv) {
    if(!job_control_active()) {
        sh_error("fg", "no job control");
        return STATUS_FAIL;
    }
    Job* j = job_from_arg("fg", argc > 1 ? argv[1] : NULL);
    if(j == NULL) return STATUS_FAIL;
    if(out_printf("%s\n", j->name) < 0) (void)write_error("fg");
    return job_foreground(j);
}

int bi_bg(int argc, char** argv) {
    if(!job_control_active()) {
        sh_error("bg", "no job control");
        return STATUS_FAIL;
    }
    Job* j = job_from_arg("bg", argc > 1 ? argv[1] : NULL);
    if(j == NULL) return STATUS_FAIL;
    if(j->status != J_STOPPED) {
        sh_error("bg", "job %d already in background", j->id);
        return STATUS_OK;
    }
    job_continue_bg(j);
    if(out_printf("[%d]%c %s &\n", j->id, job_marker(j), j->name) < 0) return write_error("bg");
    return STATUS_OK;
}

static int kill_usage(void) {
    sh_error("kill", "usage: kill [-s sigspec | -sigspec] pid | jobspec ...");
    return STATUS_SYNTAX;
}

static int kill_job(const char* spec, int sig) {
    const char* err;
    Job* j = jobs_find(spec, &err);
    if(j == NULL) {
        sh_error("kill", "%s: %s", spec, err ? err : "no such job");
        return STATUS_FAIL;
    }
    if(job_send_signal(j, sig) < 0) {
        sh_error("kill", "%s: %s", spec, strerror(errno));
        return STATUS_FAIL;
    }
    if(j->status == J_STOPPED && (sig == SIGTERM || sig == SIGHUP) && job_send_signal(j, SIGCONT) < 0) {
        sh_error("kill", "%s: %s", spec, strerror(errno));
        return STATUS_FAIL;
    }
    return STATUS_OK;
}

static bool kill_signal_arg(int argc, char** argv, int* i, int* sig) {
    if(*i < argc && strcmp(argv[*i], "-s") == 0) {
        if(*i + 1 >= argc) {
            sh_error("kill", "-s: option requires an argument");
            return false;
        }
        *sig = signal_by_name(argv[*i + 1]);
        if(*sig < 0) {
            sh_error("kill", "%s: invalid signal specification", argv[*i + 1]);
            return false;
        }
        *i += 2;
    } else if(*i < argc && is_option(argv[*i]) && strcmp(argv[*i], "--") != 0) {
        *sig = signal_by_name(argv[*i] + 1);
        if(*sig < 0) {
            sh_error("kill", "%s: invalid signal specification", argv[*i] + 1);
            return false;
        }
        (*i)++;
    }
    return true;
}

int bi_kill(int argc, char** argv) {
    int sig = SIGTERM;
    int i = 1;
    if(!kill_signal_arg(argc, argv, &i, &sig)) return STATUS_FAIL;
    if(i < argc && strcmp(argv[i], "--") == 0) i++;
    if(i >= argc) return kill_usage();

    int status = STATUS_OK;
    for(; i < argc; i++) {
        if(argv[i][0] == '%') {
            if(kill_job(argv[i], sig) != STATUS_OK) status = STATUS_FAIL;
            continue;
        }
        long pid;
        if(!parse_number(argv[i], &pid) || (pid_t)pid != pid) {
            sh_error("kill", "%s: arguments must be process or job IDs", argv[i]);
            status = STATUS_FAIL;
            continue;
        }
        if(kill((pid_t)pid, sig) < 0) {
            sh_error("kill", "(%ld) - %s", pid, strerror(errno));
            status = STATUS_FAIL;
        }
    }
    return status;
}

static int wait_all(void) {
    bool jc = job_control_active();
    for(int i = 0; i < jobs.count; i++) {
        Job* j = &jobs.vector[i];
        if(j->status != J_RUNNING && (jc || j->status != J_STOPPED)) continue;
        if(!job_wait(j)) return STATUS_SIGNAL + SIGINT;
    }
    if(!shell_interactive) jobs_forget_done();
    return STATUS_OK;
}

static Job* job_by_pid(pid_t pid, int* index) {
    for(int i = 0; i < jobs.count; i++) {
        for(int k = 0; k < jobs.vector[i].nprocs; k++) {
            if(jobs.vector[i].procs[k].pid == pid) {
                *index = k;
                return &jobs.vector[i];
            }
        }
    }
    return NULL;
}

static Job* wait_target(const char* arg, int* proc, int* status) {
    *proc = -1;
    if(arg[0] == '%') {
        const char* err;
        Job* j = jobs_find(arg, &err);
        if(j == NULL) {
            sh_error("wait", "%s: %s", arg, err ? err : "no such job");
            *status = STATUS_NOTFOUND;
        }
        return j;
    }
    long pid;
    if(!parse_number(arg, &pid)) {
        sh_error("wait", "`%s': not a pid or valid job spec", arg);
        *status = STATUS_SYNTAX;
        return NULL;
    }
    Job* j = job_by_pid((pid_t)pid, proc);
    if(j == NULL) {
        sh_error("wait", "pid %ld is not a child of this shell", pid);
        *status = STATUS_NOTFOUND;
    }
    return j;
}

int bi_wait(int argc, char** argv) {
    if(argc == 1) return wait_all();
    int status = STATUS_OK;
    for(int a = 1; a < argc; a++) {
        int proc;
        Job* j = wait_target(argv[a], &proc, &status);
        if(j == NULL) continue;
        if(!job_wait(j)) return STATUS_SIGNAL + SIGINT;
        if(proc >= 0 && j->procs[proc].state == P_DONE) status = status_to_code(j->procs[proc].wstatus);
        else status = job_exit_code(j);
        if(j->status == J_DONE) jobs_remove(j);
    }
    return status;
}

int bi_disown(int argc, char** argv) {
    if(argc == 1) {
        Job* j = job_from_arg("disown", NULL);
        if(j == NULL) return STATUS_FAIL;
        jobs_disown(j);
        return STATUS_OK;
    }
    int status = STATUS_OK;
    for(int a = 1; a < argc; a++) {
        Job* j = job_from_arg("disown", argv[a]);
        if(j == NULL) {
            status = STATUS_FAIL;
            continue;
        }
        jobs_disown(j);
    }
    return status;
}
