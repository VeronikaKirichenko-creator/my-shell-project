#ifndef LINEEDIT_H
#define LINEEDIT_H

#include "common.h"
#include "memory.h"

typedef enum {
    EDIT_LINE,
    EDIT_EOF,
    EDIT_INTERRUPTED,
    EDIT_ERROR
} EditResult;

EditResult lineedit_read(const char* prompt, Buf* out);

#endif
