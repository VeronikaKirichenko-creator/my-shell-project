// builtins.c - встроенные команды: cd, pwd, echo, help, exit,
// jobs, fg, bg, kill, wait.
//
// Встроенная команда выполняется в самом шелле (или в потомке, если стоит
// в конвейере или в фоне). Вывод пишется сразу в дескриптор 1 через write
// (функция out_printf), без буфера stdio: так он не теряется и не уходит
// не туда при перенаправлениях, а ошибка записи видна сразу.
#include "common.h"
#include "builtins.h"
#include "jobs.h"
#include "memory.h"
#include "signals.h"
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define HELP_USAGE_WIDTH 36 // ширина колонки с синтаксисом в help

// ---------- общие помощники ----------

// printf прямо в стандартный вывод; 0 - успех, -1 - ошибка записи
static int out_printf(const char* fmt, ...){
    Buf text;
    buf_init(&text);
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(&text, fmt, ap);
    va_end(ap);
    int rc = write_all(STDOUT_FILENO, text.data ? text.data : "", text.len);
    int saved = errno;
    buf_free(&text);
    errno = saved;
    return rc;
}

// ошибка записи в stdout (например, echo hi > /dev/full) - код 1, как в bash
static int write_error(const char* cmd){
    sh_error(cmd, "write error: %s", strerror(errno));
    return STATUS_FAIL;
}

// аргумент похож на опцию: начинается с '-' и не равен "-"
static bool is_option(const char* arg){
    return arg[0] == '-' && arg[1] != '\0';
}

// разобрать целое число; true - если вся строка число без переполнения
static bool parse_number(const char* s, long* out){
    if(s[0] == '\0' || s[0] == ' ' || s[0] == '\t') return false;
    char* end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if(errno == ERANGE || *end != '\0') return false;
    *out = v;
    return true;
}

// найти задание по аргументу (или текущее, если аргумента нет); иначе сообщение
static Job* job_from_arg(const char* cmd, const char* arg){
    const char* err;
    Job* j = jobs_find(arg ? arg : "%+", &err);
    if(j) return j;
    if(arg == NULL) sh_error(cmd, "current: no such job");
    else sh_error(cmd, "%s: %s", arg, err ? err : "no such job");
    return NULL;
}

// ---------- cd ----------

static int bi_cd(int argc, char** argv){
    int i = 1;
    if(i < argc && strcmp(argv[i], "--") == 0){
        i++;
    } else if(i < argc && argv[i][0] == '-'){
        if(argv[i][1] == '\0') sh_error("cd", "-: going back to the previous directory is not supported");
        else sh_error("cd", "%s: invalid option", argv[i]);
        return STATUS_SYNTAX;
    }
    if(argc - i > 1){
        sh_error("cd", "too many arguments");
        return STATUS_FAIL;
    }

    // без аргумента - домашний каталог из $HOME
    const char* dir;
    if(i == argc){
        dir = getenv("HOME");
        if(dir == NULL){
            sh_error("cd", "HOME not set");
            return STATUS_FAIL;
        }
    } else {
        dir = argv[i];
    }
    if(dir[0] == '\0') return STATUS_OK; // как в bash: cd "" ничего не делает

    if(chdir(dir) < 0){
        sh_error("cd", "%s: %s", dir, strerror(errno));
        return STATUS_FAIL;
    }

    // обновляем PWD и OLDPWD: их видят запускаемые программы
    const char* old = getenv("PWD");
    if(old && setenv("OLDPWD", old, 1) < 0) sh_perror("cd");
    char* cwd = getcwd(NULL, 0); // glibc сам выделяет буфер нужного размера
    if(cwd == NULL){
        sh_perror("cd");
        return STATUS_FAIL;
    }
    int status = STATUS_OK;
    if(setenv("PWD", cwd, 1) < 0){
        sh_perror("cd");
        status = STATUS_FAIL;
    }
    free(cwd);
    return status;
}

// ---------- pwd ----------

static int bi_pwd(int argc, char** argv){
    if(argc > 1 && is_option(argv[1]) && strcmp(argv[1], "--") != 0){
        sh_error("pwd", "%s: invalid option", argv[1]);
        return STATUS_SYNTAX;
    }
    char* cwd = getcwd(NULL, 0);
    if(cwd == NULL){
        sh_error("pwd", "error retrieving current directory: %s", strerror(errno));
        return STATUS_FAIL;
    }
    int rc = out_printf("%s\n", cwd);
    free(cwd);
    return rc < 0 ? write_error("pwd") : STATUS_OK;
}

// ---------- echo ----------

// опция -n: "-n", а также "-nn" (bash принимает и так)
static bool is_echo_n(const char* arg){
    if(arg[0] != '-' || arg[1] == '\0') return false;
    for(const char* p = arg + 1; *p; p++){
        if(*p != 'n') return false;
    }
    return true;
}

static int bi_echo(int argc, char** argv){
    int i = 1;
    bool newline = true;
    while(i < argc && is_echo_n(argv[i])){
        newline = false;
        i++;
    }
    // собираем всю строку и пишем одним write
    Buf line;
    buf_init(&line);
    for(int first = i; i < argc; i++){
        if(i > first) buf_add_char(&line, ' ');
        buf_add_str(&line, argv[i]);
    }
    if(newline) buf_add_char(&line, '\n');
    int rc = write_all(STDOUT_FILENO, line.data ? line.data : "", line.len);
    buf_free(&line);
    return rc < 0 ? write_error("echo") : STATUS_OK;
}

// ---------- exit ----------

static int bi_exit(int argc, char** argv){
    int code = last_status; // без аргумента - код последней команды
    bool main_shell = getpid() == shell_pid;
    bool talk = main_shell && shell_interactive; // сообщения - только в интерактивном шелле

    if(argc > 1){
        long v;
        if(!parse_number(argv[1], &v)){
            sh_error("exit", "%s: numeric argument required", argv[1]);
            code = STATUS_SYNTAX; // как bash: сообщение и выход с кодом 2
        } else if(argc > 2){
            sh_error("exit", "too many arguments");
            return STATUS_FAIL;   // как bash: не выходим
        } else {
            code = (int)((unsigned long)v & EXIT_CODE_MASK); // exit 256 -> 0, exit -1 -> 255
        }
    }

    // ТЗ: при остановленных заданиях первый exit только предупреждает
    if(talk && jobs_count_stopped() > 0 && !exit_warned){
        fprintf(stderr, "There are stopped jobs.\n");
        exit_warned_now = true;
        return STATUS_FAIL;
    }
    if(talk) fprintf(stderr, "exit\n");

    if(main_shell) jobs_shutdown(); // SIGHUP остановленным, вернуть терминал
    else jobs_free_all();
    exit(code);
}

// ---------- jobs ----------

static int bi_jobs(int argc, char** argv){
    if(argc > 1 && is_option(argv[1])){
        sh_error("jobs", "%s: invalid option", argv[1]);
        return STATUS_SYNTAX;
    }
    jobs_update(); // показываем свежие состояния
    int status = STATUS_OK;
    Buf out;
    buf_init(&out);
    for(int i = 0; i < jobs.count; i++){
        Job* j = &jobs.vector[i];
        bool wanted = argc == 1;
        for(int a = 1; a < argc && !wanted; a++){
            const char* err;
            wanted = jobs_find(argv[a], &err) == j;
        }
        if(!wanted) continue;
        char* line = job_line(j);
        buf_add_str(&out, line);
        free(line);
        j->notified = true; // показали - второй раз не сообщаем
    }
    // про несуществующие задания из аргументов - ошибка
    for(int a = 1; a < argc; a++){
        const char* err;
        if(jobs_find(argv[a], &err) == NULL){
            sh_error("jobs", "%s: %s", argv[a], err ? err : "no such job");
            status = STATUS_FAIL;
        }
    }
    if(out.len > 0 && write_all(STDOUT_FILENO, out.data, out.len) < 0) status = write_error("jobs");
    buf_free(&out);

    // показанные завершённые задания больше не нужны
    for(int i = 0; i < jobs.count; ){
        if(jobs.vector[i].status == J_DONE && jobs.vector[i].notified) jobs_remove(&jobs.vector[i]);
        else i++;
    }
    return status;
}

// ---------- fg и bg ----------

static int bi_fg(int argc, char** argv){
    if(!job_control_active()){
        sh_error("fg", "no job control");
        return STATUS_FAIL;
    }
    Job* j = job_from_arg("fg", argc > 1 ? argv[1] : NULL);
    if(j == NULL) return STATUS_FAIL;
    // ТЗ: перед ожиданием выводится командная строка задания
    if(out_printf("%s\n", j->name) < 0) write_error("fg");
    return job_foreground(j);
}

static int bi_bg(int argc, char** argv){
    if(!job_control_active()){
        sh_error("bg", "no job control");
        return STATUS_FAIL;
    }
    Job* j = job_from_arg("bg", argc > 1 ? argv[1] : NULL);
    if(j == NULL) return STATUS_FAIL;
    if(j->status != J_STOPPED){
        sh_error("bg", "job %d already in background", j->id);
        return STATUS_OK;
    }
    job_continue_bg(j);
    if(out_printf("[%d]%c %s &\n", j->id, job_marker(j), j->name) < 0) return write_error("bg");
    return STATUS_OK;
}

// ---------- kill ----------

static int kill_usage(void){
    sh_error("kill", "usage: kill [-s sigspec | -sigspec] pid | jobspec ...");
    return STATUS_SYNTAX;
}

// сигнал заданию %n
static int kill_job(const char* spec, int sig){
    const char* err;
    Job* j = jobs_find(spec, &err);
    if(j == NULL){
        sh_error("kill", "%s: %s", spec, err ? err : "no such job");
        return STATUS_FAIL;
    }
    if(job_send_signal(j, sig) < 0){
        sh_error("kill", "%s: %s", spec, strerror(errno));
        return STATUS_FAIL;
    }
    // остановленный процесс получит TERM/HUP, только когда продолжится (так делает bash)
    if(j->status == J_STOPPED && (sig == SIGTERM || sig == SIGHUP) && job_send_signal(j, SIGCONT) < 0){
        sh_error("kill", "%s: %s", spec, strerror(errno));
        return STATUS_FAIL;
    }
    return STATUS_OK;
}

// kill [-s СИГНАЛ | -СИГНАЛ] цель ...
static int bi_kill(int argc, char** argv){
    int sig = SIGTERM; // по умолчанию
    int i = 1;
    if(i < argc && strcmp(argv[i], "-s") == 0){
        if(i + 1 >= argc){
            sh_error("kill", "-s: option requires an argument");
            return STATUS_FAIL;
        }
        sig = signal_by_name(argv[i + 1]);
        if(sig < 0){
            sh_error("kill", "%s: invalid signal specification", argv[i + 1]);
            return STATUS_FAIL;
        }
        i += 2;
    } else if(i < argc && is_option(argv[i]) && strcmp(argv[i], "--") != 0){
        sig = signal_by_name(argv[i] + 1);
        if(sig < 0){
            sh_error("kill", "%s: invalid signal specification", argv[i] + 1);
            return STATUS_FAIL;
        }
        i++;
    }
    if(i < argc && strcmp(argv[i], "--") == 0) i++;
    if(i >= argc) return kill_usage();

    int status = STATUS_OK;
    for(; i < argc; i++){
        if(argv[i][0] == '%'){
            if(kill_job(argv[i], sig) != STATUS_OK) status = STATUS_FAIL;
            continue;
        }
        long pid;
        if(!parse_number(argv[i], &pid) || (pid_t)pid != pid){
            sh_error("kill", "%s: arguments must be process or job IDs", argv[i]);
            status = STATUS_FAIL;
            continue;
        }
        if(kill((pid_t)pid, sig) < 0){
            sh_error("kill", "(%ld) - %s", pid, strerror(errno));
            status = STATUS_FAIL;
        }
    }
    return status;
}

// ---------- wait ----------

// wait без аргументов: дождаться всех фоновых заданий, код 0
static int wait_all(void){
    bool jc = job_control_active();
    for(int i = 0; i < jobs.count; i++){
        Job* j = &jobs.vector[i];
        if(j->status == J_RUNNING || (!jc && j->status == J_STOPPED)) job_wait(j);
    }
    if(!shell_interactive) jobs_forget_done(); // в интерактивном о них сообщит jobs_notify
    return STATUS_OK;
}

// процесс с данным pid среди заданий; *index - его номер в задании
static Job* job_by_pid(pid_t pid, int* index){
    for(int i = 0; i < jobs.count; i++){
        for(int k = 0; k < jobs.vector[i].nprocs; k++){
            if(jobs.vector[i].procs[k].pid == pid){
                *index = k;
                return &jobs.vector[i];
            }
        }
    }
    return NULL;
}

// wait [pid|%n]
static int bi_wait(int argc, char** argv){
    if(argc == 1) return wait_all();
    int status = STATUS_OK;
    for(int a = 1; a < argc; a++){
        Job* j;
        int proc = -1; // если ждём конкретный pid - его номер в задании
        if(argv[a][0] == '%'){
            const char* err;
            j = jobs_find(argv[a], &err);
            if(j == NULL){
                sh_error("wait", "%s: %s", argv[a], err ? err : "no such job");
                status = STATUS_NOTFOUND;
                continue;
            }
        } else {
            long pid;
            if(!parse_number(argv[a], &pid)){
                sh_error("wait", "`%s': not a pid or valid job spec", argv[a]);
                status = STATUS_SYNTAX;
                continue;
            }
            j = job_by_pid((pid_t)pid, &proc);
            if(j == NULL){
                sh_error("wait", "pid %ld is not a child of this shell", pid);
                status = STATUS_NOTFOUND;
                continue;
            }
        }
        job_wait(j);
        if(proc >= 0 && j->procs[proc].state == P_DONE) status = status_to_code(j->procs[proc].wstatus);
        else status = job_exit_code(j);
        if(j->status == J_DONE) jobs_remove(j); // результат забрали - задание больше не нужно
    }
    return status;
}

// ---------- help и таблица команд ----------

static int bi_help(int argc, char** argv);

typedef struct {
    const char* name;                 // имя команды
    int (*func)(int argc, char** argv);
    const char* usage;                // синтаксис для help
    const char* about;                // что делает
} Builtin;

static const Builtin builtins[] = {
    { "cd",   bi_cd,   "cd [dir]",                          "change the current directory (default: $HOME)" },
    { "pwd",  bi_pwd,  "pwd",                               "print the current directory" },
    { "echo", bi_echo, "echo [-n] [arg ...]",               "write arguments to standard output" },
    { "help", bi_help, "help [command ...]",                "show help for builtin commands" },
    { "exit", bi_exit, "exit [n]",                          "exit the shell with status n" },
    { "jobs", bi_jobs, "jobs [%job ...]",                   "list jobs" },
    { "fg",   bi_fg,   "fg [%job]",                         "move a job to the foreground" },
    { "bg",   bi_bg,   "bg [%job]",                         "resume a stopped job in the background" },
    { "kill", bi_kill, "kill [-s sig | -sig] pid|%job ...", "send a signal to processes or jobs" },
    { "wait", bi_wait, "wait [pid|%job]",                   "wait for background jobs to finish" },
};

#define BUILTIN_COUNT ((int)(sizeof(builtins) / sizeof(builtins[0])))

static int bi_help(int argc, char** argv){
    Buf out;
    buf_init(&out);
    int status = STATUS_OK;
    if(argc == 1) buf_add_str(&out, SHELL_NAME " - a teaching UNIX shell. Builtin commands:\n");
    for(int i = 0; i < BUILTIN_COUNT; i++){
        bool wanted = argc == 1;
        for(int a = 1; a < argc; a++){
            if(strcmp(argv[a], builtins[i].name) == 0) wanted = true;
        }
        if(wanted) buf_printf(&out, "  %-*s %s\n", HELP_USAGE_WIDTH, builtins[i].usage, builtins[i].about);
    }
    // темы, которых нет
    for(int a = 1; a < argc; a++){
        bool found = false;
        for(int i = 0; i < BUILTIN_COUNT; i++){
            if(strcmp(argv[a], builtins[i].name) == 0) found = true;
        }
        if(!found){
            sh_error("help", "no help topics match `%s'", argv[a]);
            status = STATUS_FAIL;
        }
    }
    if(out.len > 0 && write_all(STDOUT_FILENO, out.data, out.len) < 0) status = write_error("help");
    buf_free(&out);
    return status;
}

// найти команду в таблице по имени
static const Builtin* find_builtin(const char* name){
    for(int i = 0; i < BUILTIN_COUNT; i++){
        if(strcmp(builtins[i].name, name) == 0) return &builtins[i];
    }
    return NULL;
}

bool is_mybuilt(Node* node){
    if(node == NULL || node->type != NODE_CMD || node->argv == NULL || node->argv[0] == NULL) return false;
    return find_builtin(node->argv[0]) != NULL;
}

int run_mybuilt(Node* node){
    const Builtin* b = find_builtin(node->argv[0]);
    int argc = 0;
    while(node->argv[argc]) argc++;
    return b->func(argc, node->argv);
}
