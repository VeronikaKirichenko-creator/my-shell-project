// exec.h - исполнитель: выполняет дерево команд через fork, exec,
// pipe, dup2, waitpid.
#ifndef EXEC_H
#define EXEC_H

#include "common.h"

// обойти дерево и выполнить его; cmdline - строка команды (имя для фоновых заданий)
int run_node(Node* node, char* cmdline);

// простая команда (встроенная или внешняя)
int run_command(Node* node);

// конвейер; flag_bg - в фоне; в *out_pgid (если не NULL) - группа конвейера
int run_pipeline(Node* node, bool flag_bg, char* cmdline, pid_t* out_pgid);

// подоболочка ( ... )
int run_minishell(Node* node, bool flag_bg, char* cmdline, pid_t* out_pgid);

// перенаправления: в потомке ошибка завершает процесс с кодом 1,
// «безопасная» версия (для встроенных команд) только возвращает false
void do_one_redir(Redir* r);
bool do_one_redir_safe(Redir* r);
int do_redirs(Redir* redir_list);

#endif
