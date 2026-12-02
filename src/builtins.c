#include "common.h"
#include "builtins.h"
#include "jobs.h"
#include "memory.h"
#include "signals.h"
#include "vars.h"
#include "state.h"
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#define HELP_USAGE_WIDTH 40     // ширина колонки с синтаксисом в help
#define UMASK_MAX        07777  // наибольшая маска, которую принимает umask
#define UMASK_BITS       0777   // какие биты маски действуют на права файлов
#define KIB              1024UL // ulimit -v задаётся в килобайтах

extern char** environ;

int out_printf(const char* fmt, ...) {
    Buf text;
    buf_init(&text);
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(&text, fmt, ap);
    va_end(ap);
    int rc = write_all(STDOUT_FILENO, text.data ? text.data : "", text.len);
    int saved = errno;
    buf_free(&text);
    errno = saved;
    return rc;
}

int write_error(const char* cmd) {
    sh_error(cmd, "write error: %s", strerror(errno));
    return STATUS_FAIL;
}

bool is_option(const char* arg) {
    return arg[0] == '-' && arg[1] != '\0';
}

bool parse_number(const char* s, long* out) {
    if(s[0] == '\0' || s[0] == ' ' || s[0] == '\t') return false;
    char* end;
    errno = 0;
    long v = strtol(s, &end, DECIMAL_BASE);
    if(errno == ERANGE || *end != '\0') return false;
    *out = v;
    return true;
}

static int update_pwd(void) {
    const char* old = getenv("PWD");
    if(old && setenv("OLDPWD", old, 1) < 0) sh_perror("cd");
    char* cwd = getcwd(NULL, 0);
    if(cwd == NULL) {
        sh_perror("cd");
        return STATUS_FAIL;
    }
    int status = STATUS_OK;
    if(setenv("PWD", cwd, 1) < 0) {
        sh_perror("cd");
        status = STATUS_FAIL;
    }
    free(cwd);
    return status;
}

static int bi_cd(int argc, char** argv) {
    int i = 1;
    if(i < argc && strcmp(argv[i], "--") == 0) {
        i++;
    } else if(i < argc && argv[i][0] == '-') {
        if(argv[i][1] == '\0') sh_error("cd", "-: going back to the previous directory is not supported");
        else sh_error("cd", "%s: invalid option", argv[i]);
        return STATUS_SYNTAX;
    }
    if(argc - i > 1) {
        sh_error("cd", "too many arguments");
        return STATUS_FAIL;
    }

    const char* dir;
    if(i == argc) {
        dir = getenv("HOME");
        if(dir == NULL) {
            sh_error("cd", "HOME not set");
            return STATUS_FAIL;
        }
    } else {
        dir = argv[i];
    }
    if(dir[0] == '\0') return STATUS_OK;

    if(chdir(dir) < 0) {
        sh_error("cd", "%s: %s", dir, strerror(errno));
        return STATUS_FAIL;
    }
    return update_pwd();
}

static int bi_pwd(int argc, char** argv) {
    if(argc > 1 && is_option(argv[1]) && strcmp(argv[1], "--") != 0) {
        sh_error("pwd", "%s: invalid option", argv[1]);
        return STATUS_SYNTAX;
    }
    char* cwd = getcwd(NULL, 0);
    if(cwd == NULL) {
        sh_error("pwd", "error retrieving current directory: %s", strerror(errno));
        return STATUS_FAIL;
    }
    int rc = out_printf("%s\n", cwd);
    free(cwd);
    return rc < 0 ? write_error("pwd") : STATUS_OK;
}

static bool is_echo_n(const char* arg) {
    if(arg[0] != '-' || arg[1] == '\0') return false;
    for(const char* p = arg + 1; *p; p++) {
        if(*p != 'n') return false;
    }
    return true;
}

static int bi_echo(int argc, char** argv) {
    int i = 1;
    bool newline = true;
    while(i < argc && is_echo_n(argv[i])) {
        newline = false;
        i++;
    }
    Buf line;
    buf_init(&line);
    for(int first = i; i < argc; i++) {
        if(i > first) buf_add_char(&line, ' ');
        buf_add_str(&line, argv[i]);
    }
    if(newline) buf_add_char(&line, '\n');
    int rc = write_all(STDOUT_FILENO, line.data ? line.data : "", line.len);
    buf_free(&line);
    return rc < 0 ? write_error("echo") : STATUS_OK;
}

static bool exit_code_arg(const char* arg, int* code) {
    long v;
    if(!parse_number(arg, &v)) return false;
    *code = (int)((unsigned long)v & EXIT_CODE_MASK);
    return true;
}

static int bi_exit(int argc, char** argv) {
    int code = last_status;
    bool main_shell = getpid() == shell_pid;
    bool talk = main_shell && shell_interactive;

    if(argc > 1 && !exit_code_arg(argv[1], &code)) {
        sh_error("exit", "%s: numeric argument required", argv[1]);
        code = STATUS_SYNTAX;
    } else if(argc > 2) {
        sh_error("exit", "too many arguments");
        return STATUS_FAIL;
    }

    if(talk && jobs_count_stopped() > 0 && !exit_warned) {
        put_stderr("There are stopped jobs.\n");
        exit_warned_now = true;
        return STATUS_FAIL;
    }
    if(talk) put_stderr("exit\n");

    if(main_shell) jobs_shutdown();
    else jobs_free_all();
    vars_free();
    exit(code);
}

static int bi_exec(int argc, char** argv) {
    int i = 1;
    if(i < argc && strcmp(argv[i], "--") == 0) i++;
    if(i >= argc) return STATUS_OK;

    signals_child_defaults();
    execvp(argv[i], argv + i);
    int err = errno;
    int code = (err == ENOENT || err == ENOTDIR) ? STATUS_NOTFOUND : STATUS_NOEXEC;
    sh_error("exec", "%s: %s", argv[i], strerror(err));

    if(!shell_interactive || getpid() != shell_pid) {
        jobs_free_all();
        vars_free();
        exit(code);
    }
    signals_init_shell(true);
    return code;
}

static int bi_umask(int argc, char** argv) {
    if(argc == 1) {
        mode_t mask = umask(0);
        (void)umask(mask);
        if(out_printf("%04o\n", (unsigned)mask) < 0) return write_error("umask");
        return STATUS_OK;
    }
    const char* s = argv[1];
    char* end;
    errno = 0;
    unsigned long v = strtoul(s, &end, OCTAL_BASE);
    if(s[0] == '\0' || s[0] == '-' || *end != '\0' || errno == ERANGE || v > UMASK_MAX) {
        sh_error("umask", "%s: octal number out of range", s);
        return STATUS_FAIL;
    }
    (void)umask((mode_t)(v & UMASK_BITS));
    return STATUS_OK;
}

static int bi_set(int argc, char** argv) {
    if(argc != 3) {
        sh_error("set", "usage: set name value");
        return STATUS_SYNTAX;
    }
    if(!var_valid_name(argv[1])) {
        sh_error("set", "`%s': not a valid identifier", argv[1]);
        return STATUS_FAIL;
    }
    if(var_set(argv[1], argv[2]) < 0) {
        sh_perror("set");
        return STATUS_FAIL;
    }
    return STATUS_OK;
}

static int bi_unset(int argc, char** argv) {
    int status = STATUS_OK;
    for(int i = 1; i < argc; i++) {
        if(!var_valid_name(argv[i])) {
            sh_error("unset", "`%s': not a valid identifier", argv[i]);
            status = STATUS_FAIL;
        } else if(var_unset(argv[i]) < 0) {
            sh_perror("unset");
            status = STATUS_FAIL;
        }
    }
    return status;
}

static int bi_export(int argc, char** argv) {
    if(argc == 1) {
        for(char** e = environ; *e; e++) {
            if(out_printf("export %s\n", *e) < 0) return write_error("export");
        }
        return STATUS_OK;
    }
    int status = STATUS_OK;
    for(int i = 1; i < argc; i++) {
        char* name = er_strdup(argv[i]);
        char* eq = strchr(name, '=');
        if(eq) *eq = '\0';
        if(!var_valid_name(name)) {
            sh_error("export", "`%s': not a valid identifier", argv[i]);
            status = STATUS_FAIL;
        } else if((eq && var_set(name, eq + 1) < 0) || var_export(name) < 0) {
            sh_perror("export");
            status = STATUS_FAIL;
        }
        free(name);
    }
    return status;
}

typedef struct {
    char option;
    int resource;
    unsigned long unit;
    const char* what;
} Limit;

static const Limit limits[] = {
    { 'n', RLIMIT_NOFILE, 1, "open files" },
    { 't', RLIMIT_CPU, 1, "cpu time" },
    { 'v', RLIMIT_AS, KIB, "virtual memory" },
};

static int bi_ulimit(int argc, char** argv) {
    if(argc < 2 || argc > 3 || argv[1][0] != '-' || argv[1][1] == '\0' || argv[1][2] != '\0') {
        sh_error("ulimit", "usage: ulimit -n|-t|-v [limit]");
        return STATUS_SYNTAX;
    }
    const Limit* lim = NULL;
    for(size_t i = 0; i < sizeof(limits) / sizeof(limits[0]); i++) {
        if(limits[i].option == argv[1][1]) lim = &limits[i];
    }
    if(lim == NULL) {
        sh_error("ulimit", "%s: invalid option", argv[1]);
        return STATUS_SYNTAX;
    }
    struct rlimit rl;
    if(getrlimit(lim->resource, &rl) < 0) {
        sh_perror("ulimit");
        return STATUS_FAIL;
    }
    if(argc == 2) {
        int rc = rl.rlim_cur == RLIM_INFINITY ? out_printf("unlimited\n")
                                              : out_printf("%llu\n", (unsigned long long)(rl.rlim_cur / lim->unit));
        return rc < 0 ? write_error("ulimit") : STATUS_OK;
    }

    rlim_t value = RLIM_INFINITY;
    if(strcmp(argv[2], "unlimited") != 0) {
        char* end;
        errno = 0;
        unsigned long long v = strtoull(argv[2], &end, DECIMAL_BASE);
        if(argv[2][0] == '\0' || argv[2][0] == '-' || *end != '\0' || errno == ERANGE || v > RLIM_INFINITY / lim->unit) {
            sh_error("ulimit", "%s: invalid number", argv[2]);
            return STATUS_FAIL;
        }
        value = (rlim_t)(v * lim->unit);
    }
    rl.rlim_cur = value;
    rl.rlim_max = value;
    if(setrlimit(lim->resource, &rl) < 0) {
        sh_error("ulimit", "%s: cannot modify limit: %s", lim->what, strerror(errno));
        return STATUS_FAIL;
    }
    return STATUS_OK;
}

static int bi_help(int argc, char** argv);

typedef struct {
    const char* name;
    int (*func)(int argc, char** argv);
    const char* usage;
    const char* about;
} Builtin;

static const Builtin builtins[] = {
    { "cd", bi_cd, "cd [dir]", "change the current directory (default: $HOME)" },
    { "pwd", bi_pwd, "pwd", "print the current directory" },
    { "echo", bi_echo, "echo [-n] [arg ...]", "write arguments to standard output" },
    { "help", bi_help, "help [command ...]", "show help for builtin commands" },
    { "exit", bi_exit, "exit [n]", "exit the shell with status n" },
    { "exec", bi_exec, "exec [command [arg ...]]", "replace the shell with a program" },
    { "umask", bi_umask, "umask [mode]", "show or set the file creation mask" },
    { "jobs", bi_jobs, "jobs [%job ...]", "list jobs" },
    { "fg", bi_fg, "fg [%job]", "move a job to the foreground" },
    { "bg", bi_bg, "bg [%job]", "resume a stopped job in the background" },
    { "kill", bi_kill, "kill [-s sig | -sig] pid|%job ...", "send a signal to processes or jobs" },
    { "wait", bi_wait, "wait [pid|%job]", "wait for background jobs to finish" },
    { "disown", bi_disown, "disown [%job ...]", "remove jobs from the job table" },
    { "set", bi_set, "set name value", "set a shell variable" },
    { "unset", bi_unset, "unset name ...", "remove shell variables" },
    { "export", bi_export, "export name ...", "pass variables to child processes" },
    { "test", bi_test, "test expr", "evaluate a condition (status 0, 1 or 2)" },
    { "[", bi_bracket, "[ expr ]", "same as test" },
    { "ulimit", bi_ulimit, "ulimit -n|-t|-v [limit]", "show or set a resource limit" },
};

#define BUILTIN_COUNT ((int)(sizeof(builtins) / sizeof(builtins[0])))

static const Builtin* find_builtin(const char* name) {
    for(int i = 0; i < BUILTIN_COUNT; i++) {
        if(strcmp(builtins[i].name, name) == 0) return &builtins[i];
    }
    return NULL;
}

static int bi_help(int argc, char** argv) {
    Buf out;
    buf_init(&out);
    int status = STATUS_OK;
    if(argc == 1) buf_add_str(&out, SHELL_NAME " - a teaching UNIX shell. Builtin commands:\n");
    for(int i = 0; i < BUILTIN_COUNT; i++) {
        bool wanted = argc == 1;
        for(int a = 1; a < argc; a++) {
            if(strcmp(argv[a], builtins[i].name) == 0) wanted = true;
        }
        if(wanted) buf_printf(&out, "  %-*s %s\n", HELP_USAGE_WIDTH, builtins[i].usage, builtins[i].about);
    }
    if(argc == 1) {
        buf_printf(&out, "  %-*s %s\n", HELP_USAGE_WIDTH, "! pipeline", "invert the exit status");
        buf_printf(&out, "  %-*s %s\n", HELP_USAGE_WIDTH, "{ list; }", "run a list in the current shell");
        buf_printf(&out, "  %-*s %s\n", HELP_USAGE_WIDTH, "time pipeline", "report the time a pipeline takes");
    }
    for(int a = 1; a < argc; a++) {
        if(find_builtin(argv[a]) == NULL) {
            sh_error("help", "no help topics match `%s'", argv[a]);
            status = STATUS_FAIL;
        }
    }
    if(out.len > 0 && write_all(STDOUT_FILENO, out.data, out.len) < 0) status = write_error("help");
    buf_free(&out);
    return status;
}

bool is_mybuilt(Node* node) {
    if(node == NULL || node->type != NODE_CMD || node->argv == NULL || node->argv[0] == NULL) return false;
    return find_builtin(node->argv[0]) != NULL;
}

bool is_exec_builtin(Node* node) {
    return is_mybuilt(node) && strcmp(node->argv[0], "exec") == 0;
}

int run_mybuilt(Node* node) {
    const Builtin* b = find_builtin(node->argv[0]);
    int argc = 0;
    while(node->argv[argc]) argc++;
    return b->func(argc, node->argv);
}
