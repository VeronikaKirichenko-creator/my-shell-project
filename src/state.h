// state.h - глобальное состояние шелла.
#ifndef STATE_H
#define STATE_H

#include "common.h"
#include "jobs.h"
#include "vars.h"
#include <signal.h>
#include <termios.h>
#include <time.h>

extern JobTable jobs;
extern pid_t shell_pid;
extern pid_t shell_pgid;
extern bool shell_interactive;
extern struct termios shell_settings;
extern bool job_control;
extern pid_t original_pgrp;
extern long order_counter;
extern pid_t* orphans;
extern int orphan_count;
extern struct timespec bg_until;
extern int last_status;
extern bool exit_warned;
extern bool exit_warned_now;

extern volatile sig_atomic_t got_sigint;
extern volatile sig_atomic_t got_sigchld;

extern VarTable shell_vars;

#endif
