#ifndef EXPAND_H
#define EXPAND_H

#include "common.h"

bool expand_command(Node* node);

bool expand_redirs(Redir* list);

#endif
