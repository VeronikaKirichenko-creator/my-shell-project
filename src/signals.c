// signals.c - диспозиции сигналов шелла и ожидание ввода.
//
// Почему обработчики стоят только во время ожидания ввода:
//   - exec.c ждёт свои процессы через waitpid; если бы обработчик SIGCHLD
//     тоже вызывал waitpid, он мог бы забрать чужой статус;
//   - потомки наследуют маску сигналов, а exec.c её не сбрасывает,
//     поэтому во время выполнения команд ничего не блокируем;
//   - пока шелл ждёт ввода, своих команд на переднем плане нет: SIGCHLD
//     будит шелл, чтобы забрать фоновые процессы (без зомби), а Ctrl+C
//     сбрасывает набранную строку и даёт новое приглашение.
#include "common.h"
#include "signals.h"
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>

// флаги, которые выставляют обработчики (единственные данные, меняемые в обработчике)
static volatile sig_atomic_t got_sigint = 0;
static volatile sig_atomic_t got_sigchld = 0;

static void on_sigint(int sig){
    (void)sig;
    int saved = errno; // обработчик не должен портить errno прерванного кода
    got_sigint = 1;
    errno = saved;
}

static void on_sigchld(int sig){
    (void)sig;
    int saved = errno;
    got_sigchld = 1;
    errno = saved;
}

// поставить обработчик handler для сигнала sig; старый - в old (если не NULL)
static void set_handler(int sig, void (*handler)(int), struct sigaction* old){
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; // без SA_RESTART: pselect должен прерваться
    if(sigaction(sig, &sa, old) < 0) sh_perror("sigaction");
}

// вернуть диспозицию, сохранённую в old
static void restore_handler(int sig, struct sigaction* old){
    if(sigaction(sig, old, NULL) < 0) sh_perror("sigaction");
}

void signals_init_shell(bool interactive){
    if(!interactive) return; // неинтерактивный шелл сигналы не трогает (как bash)
    // ТЗ: шелл игнорирует сигналы с клавиатуры и управления заданиями;
    // SIGTTOU обязательно - иначе tcsetpgrp из фона остановил бы сам шелл
    int sigs[] = { SIGINT, SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU };
    for(size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++){
        set_handler(sigs[i], SIG_IGN, NULL);
    }
}

WaitResult signals_wait_input(int fd, bool interactive){
    // 1. блокируем сигналы, чтобы ни один не проскочил между проверкой флагов и pselect
    sigset_t block, old_mask;
    sigemptyset(&block);
    sigaddset(&block, SIGCHLD);
    if(interactive) sigaddset(&block, SIGINT);
    if(sigprocmask(SIG_BLOCK, &block, &old_mask) < 0){
        sh_perror("sigprocmask");
        return WAIT_READY; // без маски просто читаем (read заблокируется сам)
    }

    // 2. ставим обработчики-флажки
    struct sigaction old_chld, old_int;
    got_sigint = 0;
    got_sigchld = 0;
    set_handler(SIGCHLD, on_sigchld, &old_chld);
    if(interactive) set_handler(SIGINT, on_sigint, &old_int);

    // 3. ждём данных; pselect атомарно снимает блокировку на время ожидания
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    int n = pselect(fd + 1, &set, NULL, NULL, NULL, &old_mask);
    int err = errno;

    // 4. всё возвращаем как было (ожидающий SIGINT при SIG_IGN просто пропадёт)
    if(interactive) restore_handler(SIGINT, &old_int);
    restore_handler(SIGCHLD, &old_chld);
    if(sigprocmask(SIG_SETMASK, &old_mask, NULL) < 0) sh_perror("sigprocmask");

    if(n > 0) return WAIT_READY;
    if(n < 0 && err == EINTR){
        if(got_sigint) return WAIT_INTERRUPT;
        return WAIT_CHILD;
    }
    return WAIT_READY; // другая ошибка pselect - пусть её покажет read
}

// имена сигналов без приставки SIG
static const struct {
    const char* name;
    int number;
} signal_names[] = {
    { "HUP", SIGHUP },   { "INT", SIGINT },   { "QUIT", SIGQUIT }, { "ILL", SIGILL },
    { "TRAP", SIGTRAP }, { "ABRT", SIGABRT }, { "BUS", SIGBUS },   { "FPE", SIGFPE },
    { "KILL", SIGKILL }, { "USR1", SIGUSR1 }, { "SEGV", SIGSEGV }, { "USR2", SIGUSR2 },
    { "PIPE", SIGPIPE }, { "ALRM", SIGALRM }, { "TERM", SIGTERM }, { "CHLD", SIGCHLD },
    { "CONT", SIGCONT }, { "STOP", SIGSTOP }, { "TSTP", SIGTSTP }, { "TTIN", SIGTTIN },
    { "TTOU", SIGTTOU }, { "URG", SIGURG },   { "XCPU", SIGXCPU }, { "XFSZ", SIGXFSZ },
    { "VTALRM", SIGVTALRM }, { "PROF", SIGPROF }, { "SYS", SIGSYS },
};

#define SIGNAL_COUNT (sizeof(signal_names) / sizeof(signal_names[0]))

int signal_by_name(const char* s){
    // номер: 0 (проверка существования процесса), известный сигнал или real-time
    if(isdigit((unsigned char)s[0])){
        char* end;
        long n = strtol(s, &end, 10);
        if(*end != '\0') return -1;
        if(n == 0 || (n >= SIGRTMIN && n <= SIGRTMAX)) return (int)n;
        for(size_t i = 0; i < SIGNAL_COUNT; i++){
            if(signal_names[i].number == n) return (int)n;
        }
        return -1;
    }
    // имя: TERM, SIGTERM, term
    if(strncasecmp(s, "SIG", 3) == 0) s += 3;
    for(size_t i = 0; i < SIGNAL_COUNT; i++){
        if(strcasecmp(signal_names[i].name, s) == 0) return signal_names[i].number;
    }
    return -1;
}
