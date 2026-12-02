#ifndef BUILTINS_H
#define BUILTINS_H

#include "common.h"

bool is_mybuilt(Node* node);

int run_mybuilt(Node* node);

bool is_exec_builtin(Node* node);

int out_printf(const char* fmt, ...);

int write_error(const char* cmd);

bool is_option(const char* arg);

bool parse_number(const char* s, long* out);

int bi_jobs(int argc, char** argv);
int bi_fg(int argc, char** argv);
int bi_bg(int argc, char** argv);
int bi_kill(int argc, char** argv);
int bi_wait(int argc, char** argv);
int bi_disown(int argc, char** argv);

int bi_test(int argc, char** argv);
int bi_bracket(int argc, char** argv);

#endif
