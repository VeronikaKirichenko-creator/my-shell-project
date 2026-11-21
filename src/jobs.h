// jobs.h - таблица заданий и состояние управления заданиями.
//
// Задание (Job) - процессы одной команды, конвейера или подоболочки,
// запущенные в фоне или остановленные по Ctrl+Z. Здесь же лежат данные
// самого интерпретатора, нужные exec.c и встроенным командам:
// его группа процессов, режимы терминала, код последней команды.
// Всё глобальное состояние шелла собрано в этом модуле.
#ifndef JOBS_H
#define JOBS_H

#include "common.h"
#include <termios.h>
#include <time.h>

// после запуска фонового задания приглашение выводится не раньше, чем
// через столько миллисекунд - чтобы первый вывод задания не налез на него
#define BG_BLOCK_MS 50

// состояние одного процесса задания
typedef enum { P_RUNNING, P_STOPPED, P_DONE } ProcState;

// состояние задания целиком
typedef enum { J_RUNNING, J_STOPPED, J_DONE } JobStatus;

typedef struct {
    pid_t pid;
    ProcState state;
    int wstatus;       // последний статус от waitpid (для кода возврата)
} Proc;

typedef struct {
    int id;            // номер задания: [1], [2], ...
    pid_t pgid;        // группа процессов задания (= pid первого процесса)
    bool has_group;    // группа действительно создана (только при управлении заданиями)
    char* name;        // текст команды для jobs ("sleep 10")
    bool background;   // задание в фоне: в jobs к имени добавляется " &"
    Proc* procs;       // процессы задания
    int nprocs;
    JobStatus status;  // Running / Stopped / Done
    bool notified;     // о текущем состоянии пользователю уже сообщили
    long order;        // когда задание последний раз стало текущим (для + и -)
} Job;

// таблица заданий: массив vector из count элементов
typedef struct {
    Job* vector;
    int count;
    int capacity;
} JobTable;

extern JobTable jobs;                  // все задания шелла
extern pid_t shell_pid;                // pid самого шелла (у потомков getpid() другой)
extern pid_t shell_pgid;               // группа процессов шелла
extern bool shell_interactive;         // интерактивный режим (приглашение, уведомления)
extern struct termios shell_settings;  // режимы терминала шелла
extern struct timespec bg_until;       // до какого момента не выводить приглашение
extern int last_status;                // код возврата последней команды
extern bool exit_warned;               // прошлая команда была exit с предупреждением
extern bool exit_warned_now;           // предупреждение выдано текущей командой

// out = base + ms миллисекунд
void add_ms(struct timespec base, long ms, struct timespec* out);

// подождать до bg_until (вызывается перед приглашением)
void jobs_wait_bg_block(void);

// подготовка шелла: группа процессов, терминал, сигналы
void jobs_init_shell(bool interactive);

// завершение: остановленным заданиям SIGHUP, терминал - исходной группе, память
void jobs_shutdown(void);

// включено ли управление заданиями в ЭТОМ процессе: только в интерактивном
// шелле верхнего уровня (не в подоболочке и не в этапе конвейера)
bool job_control_active(void);

// новое задание из одного процесса pgid; name копируется
Job* jobs_add(pid_t pgid, const char* name);

// заменить список процессов задания (для конвейера)
void job_set_procs(Job* job, pid_t* pids, int count);

// записать в задание статус index-го процесса, полученный от waitpid
void job_set_proc_status(Job* job, int index, int wstatus);

// удалить задание из таблицы (указатели на задания после этого недействительны)
void jobs_remove(Job* job);

// опросить все процессы заданий без ожидания (waitpid с WNOHANG)
void jobs_update(void);

// перед приглашением: сообщить о завершённых и остановленных заданиях
void jobs_notify(void);

// неинтерактивный режим: молча забыть завершённые задания
void jobs_forget_done(void);

// найти задание по спецификатору %n, %+, %-, %% или n;
// при неудаче NULL, а в *err - причина (или NULL - «нет такого задания»)
Job* jobs_find(const char* spec, const char** err);

// маркер задания: '+' текущее, '-' предыдущее, ' ' остальные
char job_marker(Job* job);

// строка для jobs: "[1]+  Running                 sleep 10 &\n" (освободить free)
char* job_line(Job* job);

// код возврата задания: по последнему процессу (как у конвейера)
int job_exit_code(Job* job);

// код возврата по статусу waitpid: WEXITSTATUS или 128 + номер сигнала
int status_to_code(int wstatus);

// дождаться завершения (или, при управлении заданиями, остановки) задания
void job_wait(Job* job);

// fg: отдать терминал, продолжить, ждать; возвращает код возврата
int job_foreground(Job* job);

// bg: продолжить остановленное задание в фоне
void job_continue_bg(Job* job);

// послать сигнал всем процессам задания; 0 или -1 (errno)
int job_send_signal(Job* job, int sig);

int jobs_count_stopped(void);

// освободить таблицу без отправки сигналов
void jobs_free_all(void);

#endif
