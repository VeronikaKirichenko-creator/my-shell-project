// signals.h - сигналы интерпретатора.
//
// Пока выполняются команды, интерактивный шелл игнорирует SIGINT, SIGQUIT,
// SIGTSTP, SIGTTIN, SIGTTOU (как требует ТЗ), а SIGCHLD обрабатывается
// по умолчанию. Обработчики ставятся только на время ожидания ввода
// (signals_wait_input) и лишь выставляют флаги.
#ifndef SIGNALS_H
#define SIGNALS_H

#include "common.h"

// результат ожидания ввода
typedef enum {
    WAIT_READY,     // в дескрипторе есть данные
    WAIT_INTERRUPT, // нажали Ctrl+C (только в интерактивном режиме)
    WAIT_CHILD      // пришёл SIGCHLD: пора опросить фоновые задания
} WaitResult;

// начальные диспозиции; interactive - игнорировать сигналы управления заданиями
void signals_init_shell(bool interactive);

// ждать данных в fd; на время ожидания ставятся обработчики SIGCHLD
// и (если interactive) SIGINT
WaitResult signals_wait_input(int fd, bool interactive);

// номер сигнала по имени (TERM, SIGTERM, term) или номеру ("9"); -1 - неверно
int signal_by_name(const char* s);

#endif
