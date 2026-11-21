// jobs.c - таблица заданий и управление заданиями (jobs, fg, bg, wait, kill).
//
// Как узнаём о смене состояния процессов: обработчик SIGCHLD сам waitpid
// не вызывает (иначе он «украл» бы статус у waitpid в exec.c). Статусы
// фоновых процессов собирает jobs_update() - опрос waitpid(pid, WNOHANG).
// Она вызывается перед каждым приглашением и всякий раз, когда при
// ожидании ввода приходит SIGCHLD (см. input.c), поэтому зомби не копятся.
#include "common.h"
#include "jobs.h"
#include "memory.h"
#include "signals.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define JOBS_START_SIZE   8           // начальный размер таблицы заданий
#define STATE_WIDTH       24          // ширина колонки состояния в jobs (как в bash)
#define MS_PER_SEC        1000L
#define NS_PER_MS         1000000L
#define NS_PER_SEC        1000000000L

JobTable jobs = { NULL, 0, 0 };
pid_t shell_pid = 0;
pid_t shell_pgid = 0;
bool shell_interactive = false;
struct termios shell_settings;
struct timespec bg_until = { 0, 0 };
int last_status = 0;
bool exit_warned = false;
bool exit_warned_now = false;

static bool job_control = false;     // удалось ли включить управление заданиями
static pid_t original_pgrp = 0;      // чья группа владела терминалом до запуска шелла
static long order_counter = 0;       // счётчик для поля order (кто текущее задание)

// ---------- время ----------

void add_ms(struct timespec base, long ms, struct timespec* out){
    out->tv_sec = base.tv_sec + ms / MS_PER_SEC;
    out->tv_nsec = base.tv_nsec + (ms % MS_PER_SEC) * NS_PER_MS;
    if(out->tv_nsec >= NS_PER_SEC){ // перенос из наносекунд в секунды
        out->tv_sec++;
        out->tv_nsec -= NS_PER_SEC;
    }
}

void jobs_wait_bg_block(void){
    if(bg_until.tv_sec == 0 && bg_until.tv_nsec == 0) return; // фоновых запусков не было
    // спим до момента bg_until; сон, прерванный сигналом, продолжаем
    while(clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &bg_until, NULL) == EINTR){
    }
    bg_until.tv_sec = 0;
    bg_until.tv_nsec = 0;
}

// ---------- запуск и завершение шелла ----------

void jobs_init_shell(bool interactive){
    shell_pid = getpid();
    shell_pgid = getpgrp();
    shell_interactive = interactive;
    if(!interactive){
        signals_init_shell(false);
        return; // без терминала управление заданиями не нужно
    }

    // если нас запустили в фоне, ждём, пока не выведут на передний план:
    // SIGTTIN ещё не игнорируется, поэтому он нас остановит
    for(;;){
        pid_t fg = tcgetpgrp(STDIN_FILENO);
        if(fg < 0){
            sh_perror("tcgetpgrp");
            signals_init_shell(true);
            sh_error(NULL, "no job control in this shell");
            return;
        }
        if(fg == getpgrp()) break;
        if(kill(-getpgrp(), SIGTTIN) < 0) sh_perror("kill");
    }
    original_pgrp = getpgrp();

    // теперь можно игнорировать SIGINT, SIGTSTP, SIGTTOU и остальные
    signals_init_shell(true);

    // своя группа процессов (лидер сеанса уже лидер своей группы)
    if(getpgrp() != shell_pid && setpgid(0, shell_pid) < 0){
        sh_perror("setpgid");
        sh_error(NULL, "no job control in this shell");
        return;
    }
    shell_pgid = shell_pid;

    // наша группа - группа переднего плана терминала
    if(tcsetpgrp(STDIN_FILENO, shell_pgid) < 0){
        sh_perror("tcsetpgrp");
        return;
    }
    // запоминаем режимы терминала: их возвращаем после каждой команды
    if(tcgetattr(STDIN_FILENO, &shell_settings) < 0){
        sh_perror("tcgetattr");
        return;
    }
    job_control = true;
}

bool job_control_active(void){
    // в потомке (подоболочка, этап конвейера) getpid() не равен shell_pid
    return job_control && getpid() == shell_pid;
}

void jobs_shutdown(void){
    if(job_control_active()){
        // остановленные задания иначе останутся висеть навсегда
        for(int i = 0; i < jobs.count; i++){
            Job* j = &jobs.vector[i];
            if(j->status != J_STOPPED) continue;
            if(job_send_signal(j, SIGHUP) < 0 || job_send_signal(j, SIGCONT) < 0) sh_perror("kill");
        }
        // вернуть терминал тому, кто владел им до нас
        if(original_pgrp != shell_pgid) (void)tcsetpgrp(STDIN_FILENO, original_pgrp);
    }
    jobs_free_all();
}

// ---------- таблица ----------

// убрать " &" в конце имени; true, если он там был
static bool strip_ampersand(char* name){
    size_t n = strlen(name);
    while(n > 0 && (name[n - 1] == ' ' || name[n - 1] == '\t')) n--;
    bool amp = n > 0 && name[n - 1] == '&';
    if(amp){
        n--;
        while(n > 0 && (name[n - 1] == ' ' || name[n - 1] == '\t')) n--;
    }
    name[n] = '\0';
    return amp;
}

Job* jobs_add(pid_t pgid, const char* name){
    // номер на 1 больше наибольшего занятого (как в bash): освободившиеся
    // номера в конце таблицы используются повторно, и новое задание всегда
    // оказывается последним в vector
    int id = 1;
    for(int i = 0; i < jobs.count; i++){
        if(jobs.vector[i].id >= id) id = jobs.vector[i].id + 1;
    }
    if(jobs.count == jobs.capacity){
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
    j->order = ++order_counter; // новое задание становится текущим
    return j;
}

void job_set_procs(Job* job, pid_t* pids, int count){
    free(job->procs);
    job->procs = er_malloc((size_t)count * sizeof(Proc));
    for(int i = 0; i < count; i++){
        job->procs[i].pid = pids[i];
        job->procs[i].state = P_RUNNING;
        job->procs[i].wstatus = 0;
    }
    job->nprocs = count;
}

// пересчитать общее состояние задания по его процессам
static void refresh_status(Job* job){
    JobStatus old = job->status;
    bool all_done = true;
    bool any_running = false;
    for(int i = 0; i < job->nprocs; i++){
        if(job->procs[i].state != P_DONE) all_done = false;
        if(job->procs[i].state == P_RUNNING) any_running = true;
    }
    if(all_done) job->status = J_DONE;
    else if(any_running) job->status = J_RUNNING;
    else job->status = J_STOPPED;

    if(job->status != old){
        job->notified = false;                                // будет что сообщить
        if(job->status == J_STOPPED) job->order = ++order_counter; // остановленное - текущее
    }
}

void job_set_proc_status(Job* job, int index, int wstatus){
    Proc* p = &job->procs[index];
    if(WIFSTOPPED(wstatus)){
        p->state = P_STOPPED;
        p->wstatus = wstatus;
    } else if(WIFCONTINUED(wstatus)){
        p->state = P_RUNNING;
    } else {
        p->state = P_DONE;
        p->wstatus = wstatus;
    }
    refresh_status(job);
}

void jobs_remove(Job* job){
    int index = (int)(job - jobs.vector);
    free(job->name);
    free(job->procs);
    // сдвигаем хвост таблицы на место удалённого
    memmove(&jobs.vector[index], &jobs.vector[index + 1],
            (size_t)(jobs.count - index - 1) * sizeof(Job));
    jobs.count--;
}

void jobs_free_all(void){
    for(int i = 0; i < jobs.count; i++){
        free(jobs.vector[i].name);
        free(jobs.vector[i].procs);
    }
    free(jobs.vector);
    jobs.vector = NULL;
    jobs.count = 0;
    jobs.capacity = 0;
}

int jobs_count_stopped(void){
    int n = 0;
    for(int i = 0; i < jobs.count; i++){
        if(jobs.vector[i].status == J_STOPPED) n++;
    }
    return n;
}

// ---------- опрос состояний ----------

void jobs_update(void){
    for(int i = 0; i < jobs.count; i++){
        Job* j = &jobs.vector[i];
        for(int k = 0; k < j->nprocs; k++){
            if(j->procs[k].state == P_DONE) continue;
            int st = 0;
            pid_t r;
            do{
                r = waitpid(j->procs[k].pid, &st, WNOHANG | WUNTRACED | WCONTINUED);
            } while(r < 0 && errno == EINTR);
            if(r == 0) continue; // с процессом ничего не произошло
            if(r < 0){
                // ECHILD: процесс не наш - таблицу унаследовала подоболочка
                j->procs[k].state = P_DONE;
                refresh_status(j);
                continue;
            }
            job_set_proc_status(j, k, st);
        }
    }
}

// ---------- текущее задание и вывод ----------

// какое задание «главнее» для маркеров + и -: остановленные важнее
// выполняющихся (как в bash), среди равных - более позднее
static bool ranks_higher(Job* a, Job* b){
    bool sa = a->status == J_STOPPED;
    bool sb = b->status == J_STOPPED;
    if(sa != sb) return sa;
    return a->order > b->order;
}

// найти номера текущего (+) и предыдущего (-) заданий; 0 - нет такого
static void find_current(int* cur_id, int* prev_id){
    Job* cur = NULL;
    Job* prev = NULL;
    for(int i = 0; i < jobs.count; i++){
        Job* j = &jobs.vector[i];
        if(cur == NULL || ranks_higher(j, cur)){
            prev = cur;
            cur = j;
        } else if(prev == NULL || ranks_higher(j, prev)){
            prev = j;
        }
    }
    *cur_id = cur ? cur->id : 0;
    *prev_id = prev ? prev->id : 0;
}

char job_marker(Job* job){
    int cur, prev;
    find_current(&cur, &prev);
    if(job->id == cur) return '+';
    if(job->id == prev) return '-';
    return ' ';
}

// сигнал, которым остановлено задание (по последнему остановленному процессу)
static int stop_signal(Job* job){
    for(int i = job->nprocs - 1; i >= 0; i--){
        if(job->procs[i].state == P_STOPPED && WIFSTOPPED(job->procs[i].wstatus)){
            return WSTOPSIG(job->procs[i].wstatus);
        }
    }
    return SIGTSTP; // статус не записан - значит, остановлено по Ctrl+Z
}

// текст состояния: Running, Stopped, Done, Exit 3, Terminated ...
static void state_text(Job* job, Buf* out){
    if(job->status == J_RUNNING){
        buf_add_str(out, "Running");
    } else if(job->status == J_STOPPED){
        switch(stop_signal(job)){
            case SIGSTOP: buf_add_str(out, "Stopped (signal)"); break;
            case SIGTTIN: buf_add_str(out, "Stopped (tty input)"); break;
            case SIGTTOU: buf_add_str(out, "Stopped (tty output)"); break;
            default:      buf_add_str(out, "Stopped"); break;
        }
    } else {
        int st = job->procs[job->nprocs - 1].wstatus;
        if(WIFSIGNALED(st)) buf_add_str(out, strsignal(WTERMSIG(st)));
        else if(WEXITSTATUS(st) != 0) buf_printf(out, "Exit %d", WEXITSTATUS(st));
        else buf_add_str(out, "Done");
    }
}

// строка задания с заранее известными маркерами
static char* format_line(Job* job, int cur, int prev){
    char mark = job->id == cur ? '+' : job->id == prev ? '-' : ' ';
    Buf state;
    buf_init(&state);
    state_text(job, &state);

    Buf line;
    buf_init(&line);
    buf_printf(&line, "[%d]%c  %-*s", job->id, mark, STATE_WIDTH, state.data);
    if(state.len >= STATE_WIDTH) buf_add_char(&line, ' '); // длинное состояние - хоть один пробел
    buf_add_str(&line, job->name);
    if(job->background && job->status != J_DONE) buf_add_str(&line, " &");
    buf_add_char(&line, '\n');
    buf_free(&state);
    return buf_take(&line);
}

char* job_line(Job* job){
    int cur, prev;
    find_current(&cur, &prev);
    return format_line(job, cur, prev);
}

void jobs_notify(void){
    int cur, prev;
    find_current(&cur, &prev); // маркеры считаем до удаления завершённых
    for(int i = 0; i < jobs.count; ){
        Job* j = &jobs.vector[i];
        if(j->status == J_DONE){
            if(!j->notified){
                char* line = format_line(j, cur, prev);
                fputs(line, stderr);
                free(line);
            }
            jobs_remove(j); // i не увеличиваем: на это место сдвинулось следующее
            continue;
        }
        if(j->status == J_STOPPED && !j->notified){
            // после ^Z курсор стоит в той же строке - начинаем с новой
            if(stop_signal(j) == SIGTSTP) fputc('\n', stderr);
            char* line = format_line(j, cur, prev);
            fputs(line, stderr);
            free(line);
            j->notified = true;
        }
        i++;
    }
}

void jobs_forget_done(void){
    for(int i = 0; i < jobs.count; ){
        if(jobs.vector[i].status == J_DONE) jobs_remove(&jobs.vector[i]);
        else i++;
    }
}

Job* jobs_find(const char* spec, const char** err){
    *err = NULL;
    const char* s = spec[0] == '%' ? spec + 1 : spec;
    int cur, prev;
    find_current(&cur, &prev);

    int id;
    if(s[0] == '\0' || strcmp(s, "%") == 0 || strcmp(s, "+") == 0){
        id = cur;  // %, %%, %+ - текущее задание
    } else if(strcmp(s, "-") == 0){
        id = prev; // %- - предыдущее
    } else {
        char* end;
        long n = strtol(s, &end, 10);
        if(*end != '\0' || end == s){
            *err = "job specification by command name is not supported";
            return NULL;
        }
        id = (int)n;
    }
    for(int i = 0; i < jobs.count; i++){
        if(id != 0 && jobs.vector[i].id == id) return &jobs.vector[i];
    }
    return NULL;
}

// ---------- коды возврата и ожидание ----------

int status_to_code(int wstatus){
    if(WIFEXITED(wstatus)) return WEXITSTATUS(wstatus);
    if(WIFSIGNALED(wstatus)) return STATUS_SIGNAL + WTERMSIG(wstatus);
    if(WIFSTOPPED(wstatus)) return STATUS_SIGNAL + WSTOPSIG(wstatus);
    return STATUS_OK;
}

int job_exit_code(Job* job){
    if(job->status == J_STOPPED) return STATUS_SIGNAL + stop_signal(job);
    return status_to_code(job->procs[job->nprocs - 1].wstatus);
}

void job_wait(Job* job){
    bool jc = job_control_active();
    for(int k = 0; k < job->nprocs; k++){
        Proc* p = &job->procs[k];
        // ждём, пока процесс не завершится (или не остановится, если есть управление заданиями)
        while(p->state != P_DONE && !(jc && p->state == P_STOPPED)){
            int st = 0;
            pid_t r = waitpid(p->pid, &st, jc ? WUNTRACED : 0);
            if(r < 0){
                if(errno == EINTR) continue;
                p->state = P_DONE; // ECHILD: процесс уже не наш
                refresh_status(job);
                break;
            }
            job_set_proc_status(job, k, st);
        }
    }
}

// вернуть терминал шеллу и восстановить его режимы
static void take_terminal_back(void){
    if(tcsetpgrp(STDIN_FILENO, shell_pgid) < 0) sh_perror("tcsetpgrp");
    if(tcsetattr(STDIN_FILENO, TCSADRAIN, &shell_settings) < 0) sh_perror("tcsetattr");
}

int job_foreground(Job* job){
    job->background = false;
    // терминал - группе задания, чтобы Ctrl+C и Ctrl+Z приходили ей
    if(tcsetpgrp(STDIN_FILENO, job->pgid) < 0) sh_perror("tcsetpgrp");
    // будим остановленные процессы
    for(int i = 0; i < job->nprocs; i++){
        if(job->procs[i].state == P_STOPPED) job->procs[i].state = P_RUNNING;
    }
    refresh_status(job);
    if(job_send_signal(job, SIGCONT) < 0) sh_perror("fg");

    job_wait(job);
    take_terminal_back();

    int code = job_exit_code(job);
    if(job->status == J_DONE) jobs_remove(job); // о завершении на переднем плане не сообщаем
    return code;
}

void job_continue_bg(Job* job){
    for(int i = 0; i < job->nprocs; i++){
        if(job->procs[i].state == P_STOPPED) job->procs[i].state = P_RUNNING;
    }
    refresh_status(job);
    job->background = true;
    job->order = ++order_counter; // bg делает задание текущим
    if(job_send_signal(job, SIGCONT) < 0) sh_perror("bg");
}

int job_send_signal(Job* job, int sig){
    if(job->has_group) return kill(-job->pgid, sig); // вся группа сразу
    // без управления заданиями групп нет - шлём каждому процессу
    int rc = 0;
    int err = 0;
    for(int i = 0; i < job->nprocs; i++){
        if(job->procs[i].state == P_DONE) continue;
        if(kill(job->procs[i].pid, sig) < 0){
            rc = -1;
            err = errno;
        }
    }
    errno = err;
    return rc;
}
