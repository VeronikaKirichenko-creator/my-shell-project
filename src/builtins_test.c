#include "common.h"
#include "builtins.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define TEST_TRUE  0
#define TEST_FALSE 1
#define TEST_ERROR 2

static int result(bool value) {
    return value ? TEST_TRUE : TEST_FALSE;
}

static int negate(int r) {
    return r == TEST_ERROR ? TEST_ERROR : result(r != TEST_TRUE);
}

static bool is_unary(const char* op) {
    static const char* const ops[] = { "-e", "-f", "-d", "-r", "-w", "-x", "-z", "-n" };
    for(size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        if(strcmp(op, ops[i]) == 0) return true;
    }
    return false;
}

static int unary(const char* op, const char* arg) {
    char kind = op[1];
    if(kind == 'z') return result(arg[0] == '\0');
    if(kind == 'n') return result(arg[0] != '\0');
    if(kind == 'r') return result(access(arg, R_OK) == 0);
    if(kind == 'w') return result(access(arg, W_OK) == 0);
    if(kind == 'x') return result(access(arg, X_OK) == 0);
    struct stat st;
    if(stat(arg, &st) < 0) return TEST_FALSE;
    if(kind == 'f') return result(S_ISREG(st.st_mode));
    if(kind == 'd') return result(S_ISDIR(st.st_mode));
    return TEST_TRUE;
}

static bool is_binary(const char* op) {
    static const char* const ops[] = { "=", "==", "!=", "-eq", "-ne", "-lt", "-le", "-gt", "-ge" };
    for(size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        if(strcmp(op, ops[i]) == 0) return true;
    }
    return false;
}

static bool test_number(const char* s, long* out) {
    while(*s == ' ' || *s == '\t') s++;
    char* end;
    errno = 0;
    long v = strtol(s, &end, DECIMAL_BASE);
    if(end == s || errno == ERANGE) return false;
    while(*end == ' ' || *end == '\t') end++;
    if(*end != '\0') return false;
    *out = v;
    return true;
}

static int binary(const char* cmd, const char* left, const char* op, const char* right) {
    if(strcmp(op, "=") == 0 || strcmp(op, "==") == 0) return result(strcmp(left, right) == 0);
    if(strcmp(op, "!=") == 0) return result(strcmp(left, right) != 0);
    long a;
    long b;
    if(!test_number(left, &a) || !test_number(right, &b)) {
        sh_error(cmd, "%s: integer expression expected", test_number(left, &a) ? right : left);
        return TEST_ERROR;
    }
    if(strcmp(op, "-eq") == 0) return result(a == b);
    if(strcmp(op, "-ne") == 0) return result(a != b);
    if(strcmp(op, "-lt") == 0) return result(a < b);
    if(strcmp(op, "-le") == 0) return result(a <= b);
    if(strcmp(op, "-gt") == 0) return result(a > b);
    return result(a >= b);
}

static int eval(const char* cmd, int n, char** a) {
    switch(n) {
        case 0:
            return TEST_FALSE;
        case 1:
            return result(a[0][0] != '\0');
        case 2:
            if(strcmp(a[0], "!") == 0) return negate(eval(cmd, 1, a + 1));
            if(is_unary(a[0])) return unary(a[0], a[1]);
            sh_error(cmd, "%s: unary operator expected", a[0]);
            return TEST_ERROR;
        case 3:
            if(is_binary(a[1])) return binary(cmd, a[0], a[1], a[2]);
            if(strcmp(a[0], "!") == 0) return negate(eval(cmd, 2, a + 1));
            sh_error(cmd, "%s: binary operator expected", a[1]);
            return TEST_ERROR;
        default:
            if(strcmp(a[0], "!") == 0) return negate(eval(cmd, n - 1, a + 1));
            sh_error(cmd, "too many arguments");
            return TEST_ERROR;
    }
}

int bi_test(int argc, char** argv) {
    return eval("test", argc - 1, argv + 1);
}

int bi_bracket(int argc, char** argv) {
    if(strcmp(argv[argc - 1], "]") != 0) {
        sh_error("[", "missing `]'");
        return TEST_ERROR;
    }
    return eval("[", argc - 2, argv + 1);
}
