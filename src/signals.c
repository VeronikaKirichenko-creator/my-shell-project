#include "common.h"
#include "signals.h"
#include "state.h"
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>

static void on_sigint(int sig) {
    (void)sig;
    int saved = errno;
    got_sigint = 1;
    errno = saved;
}

static void on_sigchld(int sig) {
    (void)sig;
    int saved = errno;
    got_sigchld = 1;
    errno = saved;
}

static void set_handler(int sig, void (*handler)(int), struct sigaction* old) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if(sigaction(sig, &sa, old) < 0) sh_perror("sigaction");
}

static void restore_handler(int sig, struct sigaction* old) {
    if(sigaction(sig, old, NULL) < 0) sh_perror("sigaction");
}

void signals_init_shell(bool interactive) {
    if(!interactive) return;
    int sigs[] = { SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU };
    for(size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++) {
        set_handler(sigs[i], SIG_IGN, NULL);
    }
    set_handler(SIGINT, on_sigint, NULL);
}

bool signals_take_sigint(void) {
    if(!got_sigint) return false;
    got_sigint = 0;
    return true;
}

void signals_clear_sigint(void) {
    got_sigint = 0;
}

void signals_child_defaults(void) {
    int sigs[] = { SIGINT, SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU, SIGCHLD };
    for(size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++) {
        if(signal(sigs[i], SIG_DFL) == SIG_ERR) sh_perror("signal");
    }
}

WaitResult signals_wait_input(int fd, bool interactive) {
    sigset_t block;
    sigset_t old_mask;
    sigemptyset(&block);
    sigaddset(&block, SIGCHLD);
    if(interactive) sigaddset(&block, SIGINT);
    if(sigprocmask(SIG_BLOCK, &block, &old_mask) < 0) {
        sh_perror("sigprocmask");
        return WAIT_READY;
    }

    struct sigaction old_chld;
    got_sigchld = 0;
    set_handler(SIGCHLD, on_sigchld, &old_chld);

    int n = -1;
    int err = EINTR;
    if(!got_sigint) {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(fd, &set);
        n = pselect(fd + 1, &set, NULL, NULL, NULL, &old_mask);
        err = errno;
    }

    restore_handler(SIGCHLD, &old_chld);
    if(sigprocmask(SIG_SETMASK, &old_mask, NULL) < 0) sh_perror("sigprocmask");

    if(n > 0) return WAIT_READY;
    if(n < 0 && err == EINTR) {
        if(interactive && signals_take_sigint()) return WAIT_INTERRUPT;
        return WAIT_CHILD;
    }
    return WAIT_READY;
}

static const struct {
    const char* name;
    int number;
} signal_names[] = {
    { "HUP", SIGHUP },
    { "INT", SIGINT },
    { "QUIT", SIGQUIT },
    { "ILL", SIGILL },
    { "TRAP", SIGTRAP },
    { "ABRT", SIGABRT },
    { "BUS", SIGBUS },
    { "FPE", SIGFPE },
    { "KILL", SIGKILL },
    { "USR1", SIGUSR1 },
    { "SEGV", SIGSEGV },
    { "USR2", SIGUSR2 },
    { "PIPE", SIGPIPE },
    { "ALRM", SIGALRM },
    { "TERM", SIGTERM },
    { "CHLD", SIGCHLD },
    { "CONT", SIGCONT },
    { "STOP", SIGSTOP },
    { "TSTP", SIGTSTP },
    { "TTIN", SIGTTIN },
    { "TTOU", SIGTTOU },
    { "URG", SIGURG },
    { "XCPU", SIGXCPU },
    { "XFSZ", SIGXFSZ },
    { "VTALRM", SIGVTALRM },
    { "PROF", SIGPROF },
    { "SYS", SIGSYS },
};

#define SIGNAL_COUNT (sizeof(signal_names) / sizeof(signal_names[0]))

int signal_by_name(const char* s) {
    if(isdigit((unsigned char)s[0])) {
        char* end;
        long n = strtol(s, &end, DECIMAL_BASE);
        if(*end != '\0') return -1;
        if(n == 0 || (n >= SIGRTMIN && n <= SIGRTMAX)) return (int)n;
        for(size_t i = 0; i < SIGNAL_COUNT; i++) {
            if(signal_names[i].number == n) return (int)n;
        }
        return -1;
    }
    if(strncasecmp(s, "SIG", 3) == 0) s += 3;
    for(size_t i = 0; i < SIGNAL_COUNT; i++) {
        if(strcasecmp(signal_names[i].name, s) == 0) return signal_names[i].number;
    }
    return -1;
}
