#ifndef EXEC_H
#define EXEC_H

#include "common.h"

int run_node(Node* node, char* cmdline);

int run_command(Node* node);

int run_pipeline(Node* node, bool flag_bg, char* cmdline, pid_t* out_pgid);

int run_minishell(Node* node, bool flag_bg, char* cmdline, pid_t* out_pgid);

void do_one_redir(Redir* r);
bool do_one_redir_safe(Redir* r);
int do_redirs(Redir* redir_list);

#endif
