#ifndef SIGNALS_H
#define SIGNALS_H

#include "common.h"

typedef enum {
    WAIT_READY,
    WAIT_INTERRUPT,
    WAIT_CHILD
} WaitResult;

void signals_init_shell(bool interactive);

bool signals_take_sigint(void);
void signals_clear_sigint(void);

void signals_child_defaults(void);

WaitResult signals_wait_input(int fd, bool interactive);

int signal_by_name(const char* s);

#endif
