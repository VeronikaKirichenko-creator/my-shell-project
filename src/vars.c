#include "common.h"
#include "vars.h"
#include "state.h"
#include "memory.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static int find(const char* name) {
    for(int i = 0; i < shell_vars.count; i++) {
        if(strcmp(shell_vars.items[i].name, name) == 0) return i;
    }
    return -1;
}

static void remove_at(int i) {
    free(shell_vars.items[i].name);
    free(shell_vars.items[i].value);
    shell_vars.items[i] = shell_vars.items[shell_vars.count - 1];
    shell_vars.count--;
}

static void add(const char* name, const char* value, bool exported) {
    shell_vars.items = er_realloc(shell_vars.items, (size_t)(shell_vars.count + 1) * sizeof(Var));
    shell_vars.items[shell_vars.count].name = er_strdup(name);
    shell_vars.items[shell_vars.count].value = value ? er_strdup(value) : NULL;
    shell_vars.items[shell_vars.count].exported = exported;
    shell_vars.count++;
}

bool var_valid_name(const char* name) {
    if(!isalpha((unsigned char)name[0]) && name[0] != '_') return false;
    for(const char* p = name + 1; *p; p++) {
        if(!isalnum((unsigned char)*p) && *p != '_') return false;
    }
    return true;
}

const char* var_get(const char* name) {
    int i = find(name);
    if(i >= 0) return shell_vars.items[i].value;
    return getenv(name);
}

int var_set(const char* name, const char* value) {
    int i = find(name);
    bool exported = getenv(name) != NULL || (i >= 0 && shell_vars.items[i].exported);
    if(exported) {
        if(i >= 0) remove_at(i);
        return setenv(name, value, 1);
    }
    if(i >= 0) {
        free(shell_vars.items[i].value);
        shell_vars.items[i].value = er_strdup(value);
    } else {
        add(name, value, false);
    }
    return 0;
}

int var_unset(const char* name) {
    int i = find(name);
    if(i >= 0) remove_at(i);
    return unsetenv(name);
}

int var_export(const char* name) {
    if(getenv(name) != NULL) return 0;
    int i = find(name);
    if(i < 0) {
        add(name, NULL, true);
        return 0;
    }
    if(shell_vars.items[i].value == NULL) return 0;
    int rc = setenv(name, shell_vars.items[i].value, 1);
    if(rc == 0) remove_at(i);
    return rc;
}

void vars_free(void) {
    while(shell_vars.count > 0) remove_at(shell_vars.count - 1);
    free(shell_vars.items);
    shell_vars.items = NULL;
}
