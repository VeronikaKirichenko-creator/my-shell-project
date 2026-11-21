// builtins.h - встроенные команды: cd, pwd, echo, help, exit,
// jobs, fg, bg, kill, wait.
#ifndef BUILTINS_H
#define BUILTINS_H

#include "common.h"

// является ли команда узла встроенной
bool is_mybuilt(Node* node);

// выполнить встроенную команду узла в текущем процессе; возвращает код возврата
int run_mybuilt(Node* node);

#endif
