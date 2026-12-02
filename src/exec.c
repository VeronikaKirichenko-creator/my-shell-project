//  исполнитель: выполняет дерево команд через fork, exec, pipe, dup2, waitpid.
#include "common.h"
#include "exec.h"
#include "builtins.h"
#include "expand.h"
#include "jobs.h"
#include "memory.h"
#include "parser.h"
#include "signals.h"
#include "state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <time.h>
#include <sys/resource.h>
#include <sys/wait.h>

#define SAVED_FD_MIN   10 // копии fd для builtin кладём не ниже 10, чтобы 3>file их не затёр
#define NEW_FILE_MODE  0666 // права нового файла до учёта umask
#define SEC_PER_MIN    60          // для вывода time: 1m3.500s
#define MS_PER_SEC     1000
#define TIME_LINE_SIZE 64 // строка time: "sys\t9999999m59.999s\n" с запасом
#define NS_PER_MS      1000000L
#define US_PER_MS      1000L

static int exec_fail_status(const char* name) {
    int code = (errno == ENOENT || errno == ENOTDIR) ? STATUS_NOTFOUND : STATUS_NOEXEC;
    sh_error(name, "%s", strerror(errno));
    return code;
}

static void bg_stdin_devnull(void) {
    int fd = open("/dev/null", O_RDONLY);
    if(fd < 0) {
        sh_perror("/dev/null");
        _exit(1);
    }
    if(fd != STDIN_FILENO) {
        if(dup2(fd, STDIN_FILENO) < 0) {
            sh_perror("dup2");
            _exit(1);
        }
        check_call(close(fd), "close");
    }
}

static pid_t wait_child(pid_t pid, int* status, int flags) {
    pid_t r;
    do {
        r = waitpid(pid, status, flags);
    } while(r < 0 && errno == EINTR);
    return r;
}

static void parent_setpgid(pid_t pid, pid_t pg) {
    if(setpgid(pid, pg) < 0 && errno != EACCES && errno != ESRCH) sh_perror("setpgid");
}

static void give_terminal(pid_t pg) {
    check_call(tcsetpgrp(STDIN_FILENO, pg), "tcsetpgrp");
}

static void take_terminal_back(void) {
    check_call(tcsetpgrp(STDIN_FILENO, shell_pgid), "tcsetpgrp");
    check_call(tcsetattr(STDIN_FILENO, TCSADRAIN, &shell_settings), "tcsetattr");
}

static bool redir_fail(const char* what, bool fatal) {
    sh_perror(what);
    if(fatal) _exit(1);
    return false;
}

static bool open_onto(Redir* r, int flags, int dest, int dest2, bool fatal) {
    int fd = open(r->target, flags, NEW_FILE_MODE);
    if(fd < 0) return redir_fail(r->target, fatal);
    if(dup2(fd, dest) < 0 || (dest2 >= 0 && dup2(fd, dest2) < 0)) {
        int err = errno;
        if(fd != dest && fd != dest2) check_call(close(fd), "close");
        errno = err;
        return redir_fail("dup2", fatal);
    }
    if(fd != dest && fd != dest2) check_call(close(fd), "close");
    return true;
}

static int text_to_pipe(const char* text, size_t len, bool newline, const char** what) {
    int p[2];
    *what = "pipe";
    if(pipe(p) < 0) return -1;
    *what = "write";
    bool written = (len == 0 || write_all(p[1], text, len) == 0) && (!newline || write_all(p[1], "\n", 1) == 0);
    int err = errno;
    check_call(close(p[1]), "close");
    if(!written) {
        check_call(close(p[0]), "close");
        errno = err;
        return -1;
    }
    return p[0];
}

static int text_to_tempfile(const char* text, size_t len, bool newline, const char** what) {
    const char* dir = getenv("TMPDIR");
    Buf path;
    buf_init(&path);
    buf_printf(&path, "%s/" SHELL_NAME "-heredoc-XXXXXX", (dir && dir[0]) ? dir : "/tmp");
    *what = "mkstemp";
    int fd = mkstemp(path.data);
    if(fd >= 0 && unlink(path.data) < 0) sh_perror("unlink");
    buf_free(&path);
    if(fd < 0) return -1;
    *what = "write";
    if(write_all(fd, text, len) < 0 || (newline && write_all(fd, "\n", 1) < 0) || lseek(fd, 0, SEEK_SET) < 0) {
        int err = errno;
        check_call(close(fd), "close");
        errno = err;
        return -1;
    }
    return fd;
}

static bool apply_text_input(Redir* r, bool fatal) {
    if(r->src > 0) {
        sh_error(NULL, "ввод только в stdin");
        if(fatal) _exit(1);
        return false;
    }
    size_t len = strlen(r->target);
    bool newline = (r->type == R_HERESTR);
    const char* what = NULL;
    int fd = (len + 1 <= PIPE_BUF) ? text_to_pipe(r->target, len, newline, &what)
                                   : text_to_tempfile(r->target, len, newline, &what);
    if(fd < 0) return redir_fail(what, fatal);
    if(dup2(fd, STDIN_FILENO) < 0) {
        int err = errno;
        check_call(close(fd), "close");
        errno = err;
        return redir_fail("dup2", fatal);
    }
    check_call(close(fd), "close");
    return true;
}

static bool apply_redir(Redir* r, bool fatal) {
    if(r->type == R_IN) {
        int dest = (r->src <= 0) ? 0 : r->src;
        return open_onto(r, O_RDONLY, dest, -1, fatal);
    }
    if(r->type == R_RDWR) {
        int dest = (r->src <= 0) ? 0 : r->src;
        return open_onto(r, O_RDWR | O_CREAT, dest, -1, fatal);
    }
    if(r->type == R_OUT || r->type == R_APPEND) {
        int flags = O_WRONLY | O_CREAT | (r->type == R_APPEND ? O_APPEND : O_TRUNC);
        int dest = (r->src < 0) ? 1 : r->src;
        return open_onto(r, flags, dest, -1, fatal);
    }
    if(r->type == R_ALL_TO_FILE || r->type == R_ALL_APPEND) {
        int flags = O_WRONLY | O_CREAT | (r->type == R_ALL_APPEND ? O_APPEND : O_TRUNC);
        return open_onto(r, flags, STDOUT_FILENO, STDERR_FILENO, fatal);
    }
    if(r->type == R_DUP_OUT || r->type == R_DUP_IN) {
        int dest = r->src;
        if(dest < 0) dest = (r->type == R_DUP_OUT) ? 1 : 0;
        if(dup2(r->dup_target, dest) < 0) return redir_fail("dup2", fatal);
        return true;
    }
    if(r->type == R_HEREDOC || r->type == R_HERESTR) return apply_text_input(r, fatal);
    sh_error(NULL, "неизвестный тип перенаправления");
    if(fatal) _exit(1);
    return false;
}

void do_one_redir(Redir* r) {
    apply_redir(r, true);
}

bool do_one_redir_safe(Redir* r) {
    return apply_redir(r, false);
}

int do_redirs(Redir* redir_list) {
    for(Redir* r = redir_list; r != NULL; r = r->next) {
        do_one_redir(r);
    }
    return 0;
}

static int redir_target_fd(Redir* r) {
    switch(r->type) {
        case R_IN:
        case R_RDWR: return (r->src <= 0) ? 0 : r->src;
        case R_OUT:
        case R_APPEND:
        case R_DUP_OUT: return (r->src < 0) ? 1 : r->src;
        case R_DUP_IN: return (r->src <= 0) ? 0 : r->src;
        case R_HEREDOC:
        case R_HERESTR: return 0;
        case R_ALL_TO_FILE:
        case R_ALL_APPEND: return -1;
    }
    return -1;
}

typedef struct {
    int* saved;
    int* orig;
    int count;
} SavedFds;

static bool save_fds(Redir* list, SavedFds* sv) {
    int count = 0;
    for(Redir* r = list; r; r = r->next) {
        count += (redir_target_fd(r) < 0) ? 2 : 1;
    }
    sv->saved = er_malloc((size_t)count * sizeof(int));
    sv->orig = er_malloc((size_t)count * sizeof(int));
    sv->count = 0;
    bool ok = true;
    for(Redir* r = list; r; r = r->next) {
        int fds[2] = { redir_target_fd(r), -1 };
        if(fds[0] < 0) {
            fds[0] = STDOUT_FILENO;
            fds[1] = STDERR_FILENO;
        }
        for(int i = 0; i < 2 && fds[i] >= 0; i++) {
            int copy = fcntl(fds[i], F_DUPFD_CLOEXEC, SAVED_FD_MIN);
            if(copy < 0 && errno != EBADF) {
                sh_perror("fcntl");
                ok = false;
            }
            sv->orig[sv->count] = fds[i];
            sv->saved[sv->count] = copy;
            sv->count++;
        }
    }
    return ok;
}

static void restore_fds(SavedFds* sv) {
    for(int i = sv->count - 1; i >= 0; i--) {
        if(sv->saved[i] < 0) {
            if(close(sv->orig[i]) < 0 && errno != EBADF) sh_perror("close");
            continue;
        }
        check_call(dup2(sv->saved[i], sv->orig[i]), "dup2");
        check_call(close(sv->saved[i]), "close");
    }
    free(sv->saved);
    free(sv->orig);
}

static int run_builtin_with_redirs(Node* node, char* cmdline) {
    SavedFds sv;
    bool ok = save_fds(node->redirs, &sv);
    for(Redir* r = node->redirs; r && ok; r = r->next) {
        ok = do_one_redir_safe(r);
    }
    int status = 1;
    if(ok) status = (node->type == NODE_GROUP) ? run_node(node->left, cmdline) : run_mybuilt(node);
    if(fflush(NULL) == EOF) clearerr(stdout);
    restore_fds(&sv);
    return status;
}

static int redirect_shell(Node* node) {
    for(Redir* r = node->redirs; r; r = r->next) {
        if(!do_one_redir_safe(r)) return 1;
    }
    return 0;
}

static int exit_code(int status) {
    if(WIFEXITED(status)) return WEXITSTATUS(status);
    if(WIFSIGNALED(status)) return STATUS_SIGNAL + WTERMSIG(status);
    return 0;
}

[[noreturn]] static void exec_child(Node* node, bool jc) {
    if(jc) {
        check_call(setpgid(0, 0), "setpgid");
        if(isatty(STDIN_FILENO)) give_terminal(getpid());
    }
    signals_child_defaults();
    if(node->redirs) do_redirs(node->redirs);
    execvp(node->argv[0], node->argv);
    _exit(exec_fail_status(node->argv[0]));
}

static int register_stopped_command(Node* node, pid_t pid) {
    Buf name;
    buf_init(&name);
    for(int a = 0; node->argv[a]; a++) {
        if(a) buf_add_char(&name, ' ');
        buf_add_str(&name, node->argv[a]);
    }
    Job* j = jobs_add(pid, name.data);
    buf_free(&name);
    if(j) {
        j->procs[0].state = P_STOPPED;
        j->status = J_STOPPED;
    }
    return STATUS_SIGNAL + SIGTSTP;
}

int run_command(Node* node) {
    if(!expand_command(node)) return 1;
    if(node->argv == NULL || node->argv[0] == NULL) {
        return 0;
    }
    if(is_mybuilt(node)) {
        if(node->redirs == NULL) {
            return run_mybuilt(node);
        }
        if(is_exec_builtin(node) && node->argv[1] == NULL) return redirect_shell(node);
        return run_builtin_with_redirs(node, NULL);
    }
    bool jc = job_control_active();
    if(fflush(NULL) == EOF) clearerr(stdout);
    pid_t pid = fork();
    if(pid < 0) {
        sh_perror("fork");
        return 1;
    }
    if(pid == 0) exec_child(node, jc);
    if(jc) parent_setpgid(pid, pid);
    if(jc && isatty(STDIN_FILENO)) give_terminal(pid);
    int status = 0;
    int rc = wait_child(pid, &status, jc ? WUNTRACED : 0);
    if(rc < 0) sh_perror("waitpid");
    if(jc) take_terminal_back();
    if(rc < 0) return 1;
    if(WIFSTOPPED(status)) return register_stopped_command(node, pid);
    return exit_code(status);
}

[[noreturn]] static void run_stage(Node* n, char* cmdline) {
    if(n && n->type == NODE_CMD && !expand_command(n)) _exit(1);
    if(n && n->type == NODE_CMD && n->argv && n->argv[0] && !is_mybuilt(n)) {
        signals_child_defaults();
        if(n->redirs) do_redirs(n->redirs);
        execvp(n->argv[0], n->argv);
        _exit(exec_fail_status(n->argv[0]));
    }
    int st = run_node(n, cmdline);
    if(fflush(NULL) == EOF) clearerr(stdout);
    _exit(st);
}

static void close_pipes(int (*fds)[2], int npipes) {
    for(int k = 0; k < npipes; k++) {
        check_call(close(fds[k][0]), "close");
        check_call(close(fds[k][1]), "close");
    }
}

static void connect_stage(int (*fds)[2], int npipes, int i) {
    if(i > 0 && dup2(fds[i - 1][0], STDIN_FILENO) < 0) {
        sh_perror("dup2");
        _exit(1);
    }
    if(i < npipes && dup2(fds[i][1], STDOUT_FILENO) < 0) {
        sh_perror("dup2");
        _exit(1);
    }
    close_pipes(fds, npipes);
}

static void announce_background(pid_t pid) {
    Buf msg;
    buf_init(&msg);
    buf_printf(&msg, "[%d] %d\n", jobs.vector[jobs.count - 1].id, (int)pid);
    put_stderr(msg.data);
    buf_free(&msg);
}

static int wait_pipeline(Node* node, pid_t* pids, int count, bool jc) {
    int* statuses = er_malloc((size_t)count * sizeof(int));
    bool stopped = false;
    int result = 0;
    for(int i = 0; i < count; i++) {
        statuses[i] = 0;
        if(wait_child(pids[i], &statuses[i], jc ? WUNTRACED : 0) < 0) {
            sh_perror("waitpid");
            if(i == count - 1) result = 1;
            continue;
        }
        if(WIFSTOPPED(statuses[i])) stopped = true;
        if(i == count - 1) result = exit_code(statuses[i]);
    }
    if(jc) take_terminal_back();
    if(stopped) {
        char* name = tree_to_text(node);
        Job* j = jobs_add(pids[0], name);
        free(name);
        job_set_procs(j, pids, count);
        for(int i = 0; i < count; i++) job_set_proc_status(j, i, statuses[i]);
        result = STATUS_SIGNAL + SIGTSTP;
    }
    free(statuses);
    return result;
}

static bool make_pipes(int (*fds)[2], int npipes) {
    for(int i = 0; i < npipes; i++) {
        if(pipe(fds[i]) < 0) {
            sh_perror("pipe");
            close_pipes(fds, i);
            return false;
        }
    }
    return true;
}

typedef struct {
    Node** stages;
    int count;
    int (*fds)[2];
    int npipes;
    pid_t* pids;
    pid_t pg;
    bool jc;
    bool bg;
    char* cmdline;
} Pipeline;

static Node** flatten_pipeline(Node* node, int* count) {
    *count = 1;
    for(Node* t = node; t && t->type == NODE_PIPE; t = t->left) (*count)++;
    Node** stages = er_malloc((size_t)*count * sizeof(Node*));
    Node* t = node;
    for(int i = *count - 1; i >= 1; i--) {
        stages[i] = t->right;
        t = t->left;
    }
    stages[0] = t;
    return stages;
}

[[noreturn]] static void pipeline_child(Pipeline* p, int i) {
    pid_t group = (i == 0) ? getpid() : p->pg;
    if(p->jc) check_call(setpgid(0, group), "setpgid");
    if(p->jc && !p->bg) give_terminal(group);
    signals_child_defaults();
    if(p->bg && !p->jc && i == 0) bg_stdin_devnull();
    connect_stage(p->fds, p->npipes, i);
    Node* stage = p->stages[i];
    free(p->fds);
    free(p->stages);
    free(p->pids);
    run_stage(stage, p->cmdline);
}

static int start_stages(Pipeline* p) {
    for(int i = 0; i < p->count; i++) {
        if(fflush(NULL) == EOF) clearerr(stdout);
        pid_t pid = fork();
        if(pid < 0) {
            sh_perror("fork");
            return i;
        }
        if(pid == 0) pipeline_child(p, i);
        if(i == 0) p->pg = pid;
        if(p->jc) parent_setpgid(pid, p->pg);
        p->pids[i] = pid;
    }
    return p->count;
}

int run_pipeline(Node* node, bool flag_bg, char* cmdline, pid_t* out_pgid) {
    Pipeline p = { 0 };
    p.jc = job_control_active();
    p.bg = flag_bg;
    p.cmdline = cmdline;
    p.stages = flatten_pipeline(node, &p.count);
    p.npipes = p.count - 1;
    p.fds = er_malloc((size_t)p.npipes * sizeof(int[2]));
    if(!make_pipes(p.fds, p.npipes)) {
        free(p.fds);
        free(p.stages);
        return 1;
    }
    p.pids = er_malloc((size_t)p.count * sizeof(pid_t));
    int started = start_stages(&p);

    close_pipes(p.fds, p.npipes);
    free(p.fds);
    free(p.stages);
    if(out_pgid) *out_pgid = p.pg;

    int result = 0;
    if(started < p.count) {
        for(int i = 0; i < started; i++) {
            if(wait_child(p.pids[i], NULL, 0) < 0) sh_perror("waitpid");
        }
        result = 1;
    } else if(flag_bg) {
        Job* newjob = jobs_add(p.pg, cmdline);
        job_set_procs(newjob, p.pids, p.count);
        if(p.jc) announce_background(p.pg);
    } else {
        result = wait_pipeline(node, p.pids, p.count, p.jc);
    }
    free(p.pids);
    return result;
}

[[noreturn]] static void subshell_child(Node* node, bool flag_bg, bool jc, char* cmdline) {
    if(jc) check_call(setpgid(0, 0), "setpgid");
    if(jc && !flag_bg) give_terminal(getpid());
    signals_child_defaults();
    if(flag_bg && !jc) bg_stdin_devnull();
    if(!expand_redirs(node->redirs)) _exit(1);
    if(node->redirs) do_redirs(node->redirs);
    int st = run_node(node->left, cmdline);
    if(fflush(NULL) == EOF) clearerr(stdout);
    _exit(st);
}

int run_minishell(Node* node, bool flag_bg, char* cmdline, pid_t* out_pgid) {
    bool jc = job_control_active();
    if(fflush(NULL) == EOF) clearerr(stdout);
    pid_t pid = fork();
    if(pid < 0) {
        sh_perror("fork");
        return 1;
    }
    if(pid == 0) subshell_child(node, flag_bg, jc, cmdline);
    if(jc) parent_setpgid(pid, pid);
    if(out_pgid) *out_pgid = pid;
    if(flag_bg) {
        jobs_add(pid, cmdline);
        if(jc) announce_background(pid);
        return 0;
    }
    int status = 0;
    if(wait_child(pid, &status, jc ? WUNTRACED : 0) < 0) {
        sh_perror("waitpid");
        return 1;
    }
    if(jc) take_terminal_back();
    if(WIFSTOPPED(status)) {
        char* name = tree_to_text(node);
        Job* j = jobs_add(pid, name);
        free(name);
        job_set_proc_status(j, 0, status);
        return STATUS_SIGNAL + SIGTSTP;
    }
    return exit_code(status);
}

static int run_group(Node* node, char* cmdline) {
    if(!expand_redirs(node->redirs)) return 1;
    if(node->redirs == NULL) return run_node(node->left, cmdline);
    return run_builtin_with_redirs(node, cmdline);
}

static long elapsed_ms(struct timeval from, struct timeval to) {
    return (to.tv_sec - from.tv_sec) * MS_PER_SEC + (to.tv_usec - from.tv_usec) / US_PER_MS;
}

static void print_time_line(const char* what, long ms) {
    char line[TIME_LINE_SIZE];
    long ms_per_min = (long)SEC_PER_MIN * MS_PER_SEC;
    long minutes = ms / ms_per_min;
    long rest = ms % ms_per_min;
    (void)snprintf(line, sizeof(line), "%s\t%ldm%ld.%03lds\n", what, minutes, rest / MS_PER_SEC, rest % MS_PER_SEC);
    put_stderr(line);
}

static int run_timed(Node* node, char* cmdline) {
    struct timespec t0;
    struct timespec t1;
    struct rusage self0;
    struct rusage self1;
    struct rusage kids0;
    struct rusage kids1;
    check_call(clock_gettime(CLOCK_MONOTONIC, &t0), "clock_gettime");
    check_call(getrusage(RUSAGE_SELF, &self0), "getrusage");
    check_call(getrusage(RUSAGE_CHILDREN, &kids0), "getrusage");

    int status = run_node(node->left, cmdline);

    check_call(clock_gettime(CLOCK_MONOTONIC, &t1), "clock_gettime");
    check_call(getrusage(RUSAGE_SELF, &self1), "getrusage");
    check_call(getrusage(RUSAGE_CHILDREN, &kids1), "getrusage");
    long real = (t1.tv_sec - t0.tv_sec) * MS_PER_SEC + (t1.tv_nsec - t0.tv_nsec) / NS_PER_MS;
    long user = elapsed_ms(self0.ru_utime, self1.ru_utime) + elapsed_ms(kids0.ru_utime, kids1.ru_utime);
    long sys = elapsed_ms(self0.ru_stime, self1.ru_stime) + elapsed_ms(kids0.ru_stime, kids1.ru_stime);
    put_stderr("\n");
    print_time_line("real", real);
    print_time_line("user", user);
    print_time_line("sys", sys);
    return status;
}

static void block_prompt_briefly(void) {
    struct timespec now;
    check_call(clock_gettime(CLOCK_MONOTONIC, &now), "clock_gettime");
    add_ms(now, BG_BLOCK_MS, &bg_until);
}

static int run_background_command(Node* cmd, char* cmdline) {
    bool jc = job_control_active();
    if(fflush(NULL) == EOF) clearerr(stdout);
    pid_t pid = fork();
    if(pid < 0) {
        sh_perror("fork");
        return 1;
    }
    if(pid == 0) {
        if(jc) check_call(setpgid(0, 0), "setpgid");
        signals_child_defaults();
        if(!jc) bg_stdin_devnull();
        if(!expand_command(cmd)) _exit(1);
        if(cmd->argv[0] == NULL) _exit(0);
        if(cmd->redirs) do_redirs(cmd->redirs);
        if(is_mybuilt(cmd)) {
            int built_command = run_mybuilt(cmd);
            if(fflush(NULL) == EOF) clearerr(stdout);
            _exit(built_command);
        }
        execvp(cmd->argv[0], cmd->argv);
        _exit(exec_fail_status(cmd->argv[0]));
    }
    if(jc) parent_setpgid(pid, pid);
    jobs_add(pid, cmdline);
    if(jc) announce_background(pid);
    return 0;
}

static int run_background(Node* node, char* cmdline) {
    pid_t pgid = -1;
    Node* job = node->left;
    if(job->type == NODE_PIPE) {
        (void)run_pipeline(job, true, cmdline, &pgid);
    } else if(job->type == NODE_MINISHELL) {
        (void)run_minishell(job, true, cmdline, &pgid);
    } else if(job->type == NODE_CMD) {
        (void)run_background_command(job, cmdline);
    } else {
        Node wrapper;
        memset(&wrapper, 0, sizeof(wrapper));
        wrapper.type = NODE_MINISHELL;
        wrapper.left = job;
        (void)run_minishell(&wrapper, true, cmdline, &pgid);
    }
    block_prompt_briefly();
    last_status = 0;
    if(node->right) return run_node(node->right, cmdline);
    return 0;
}

int run_node(Node* node, char* cmdline) {
    if(!node) return 0;
    int status = 0;
    switch(node->type) {
        case NODE_CMD: return last_status = run_command(node);
        case NODE_PIPE: return last_status = run_pipeline(node, false, cmdline, NULL);
        case NODE_AND:
            status = run_node(node->left, cmdline);
            if(status == 0) status = run_node(node->right, cmdline);
            return status;
        case NODE_OR:
            status = run_node(node->left, cmdline);
            if(status != 0) status = run_node(node->right, cmdline);
            return status;
        case NODE_SEQ:
            (void)run_node(node->left, cmdline);
            return run_node(node->right, cmdline);
        case NODE_BG: return run_background(node, cmdline);
        case NODE_MINISHELL: return last_status = run_minishell(node, false, cmdline, NULL);
        case NODE_NOT:
            status = run_node(node->left, cmdline);
            return last_status = (status == 0) ? 1 : 0;
        case NODE_GROUP: return last_status = run_group(node, cmdline);
        case NODE_TIME: return last_status = run_timed(node, cmdline);
    }
    return 1;
}
