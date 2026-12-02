#include "state.h"

JobTable jobs = { NULL, 0, 0 };
pid_t shell_pid = 0;
pid_t shell_pgid = 0;
bool shell_interactive = false;
struct termios shell_settings;
bool job_control = false;
pid_t original_pgrp = 0;
long order_counter = 0;
pid_t* orphans = NULL;
int orphan_count = 0;
struct timespec bg_until = { 0, 0 };
int last_status = 0;
bool exit_warned = false;
bool exit_warned_now = false;

volatile sig_atomic_t got_sigint = 0;
volatile sig_atomic_t got_sigchld = 0;

VarTable shell_vars = { NULL, 0 };
