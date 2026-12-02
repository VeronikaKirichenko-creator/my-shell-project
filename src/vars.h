#ifndef VARS_H
#define VARS_H

#include "common.h"

typedef struct {
    char* name;
    char* value;
    bool exported;
} Var;

typedef struct {
    Var* items;
    int count;
} VarTable;

const char* var_get(const char* name);

bool var_valid_name(const char* name);

int var_set(const char* name, const char* value);

int var_unset(const char* name);

int var_export(const char* name);

void vars_free(void);

#endif
