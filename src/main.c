#include "common.h"
#include "exec.h"
#include "input.h"
#include "jobs.h"
#include "lexer.h"
#include "memory.h"
#include "parser.h"
#include "signals.h"
#include "vars.h"
#include "word.h"
#include "state.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PROMPT_END  "$ " // основное приглашение
#define PROMPT_MORE "> " // вторичное приглашение

typedef struct {
    bool dump_tokens;
    bool dump_ast;
    const char* command;
} Options;

typedef enum {
    CMD_READY,
    CMD_SHOWN,
    CMD_SYNTAX_ERROR,
    CMD_INTERRUPTED,
    CMD_EOF,
    CMD_READ_ERROR
} CmdResult;

typedef struct {
    Buf text;
    Word* bodies;
    int nbodies;
    Node* tree;
    bool at_eof;
} Command;

static void usage(void) {
    put_stderr("usage: " SHELL_NAME " [--dump-tokens | --dump-ast] [-c command]\n");
}

static int parse_options(int argc, char** argv, Options* opt) {
    for(int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if(strcmp(a, "--dump-tokens") == 0) {
            opt->dump_tokens = true;
        } else if(strcmp(a, "--dump-ast") == 0) {
            opt->dump_ast = true;
        } else if(strcmp(a, "-c") == 0) {
            if(i + 1 >= argc) {
                sh_error("-c", "option requires an argument");
                return STATUS_SYNTAX;
            }
            opt->command = argv[++i];
            if(i + 1 < argc) {
                sh_error(NULL, "arguments after -c command are not supported");
                return STATUS_SYNTAX;
            }
        } else if(a[0] == '-') {
            sh_error(a, "invalid option");
            usage();
            return STATUS_SYNTAX;
        } else {
            sh_error(a, "running a script file is not supported (use: " SHELL_NAME " < file)");
            return STATUS_SYNTAX;
        }
    }
    if(opt->dump_tokens && opt->dump_ast) {
        sh_error(NULL, "--dump-tokens and --dump-ast cannot be used together");
        return STATUS_SYNTAX;
    }
    return -1;
}

static void init_pwd(void) {
    char* cwd = getcwd(NULL, 0);
    if(cwd == NULL) return;
    const char* pwd = getenv("PWD");
    struct stat a;
    struct stat b;
    bool same = pwd && pwd[0] == '/' && stat(pwd, &a) == 0 && stat(cwd, &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
    if(!same) check_call(setenv("PWD", cwd, 1), "setenv");
    free(cwd);
}

static char* make_prompt(void) {
    Buf b;
    buf_init(&b);
    char* cwd = getcwd(NULL, 0);
    if(cwd) {
        buf_add_str(&b, cwd);
        free(cwd);
    } else {
        const char* pwd = getenv("PWD");
        buf_add_str(&b, pwd ? pwd : "?");
    }
    buf_add_str(&b, PROMPT_END);
    return buf_take(&b);
}

static void command_init(Command* cmd) {
    memset(cmd, 0, sizeof(*cmd));
    buf_init(&cmd->text);
}

static void command_free(Command* cmd) {
    buf_free(&cmd->text);
    for(int i = 0; i < cmd->nbodies; i++) word_free(&cmd->bodies[i]);
    free(cmd->bodies);
    free_tree(cmd->tree);
    command_init(cmd);
}

static char* command_line(Command* cmd) {
    Buf out;
    buf_init(&out);
    const char* s = cmd->text.data ? cmd->text.data : "";
    for(size_t i = 0; s[i]; i++) {
        if(s[i] == '\\' && s[i + 1] == '\n') {
            i++;
            continue;
        }
        char c = s[i];
        if(c == '\n') c = ' ';
        buf_add_char(&out, c);
    }
    while(out.len > 0 && (out.data[out.len - 1] == ' ' || out.data[out.len - 1] == '\t')) {
        out.data[--out.len] = '\0';
    }
    return buf_take(&out);
}

static CmdResult read_heredoc(Reader* r, const char* delim, bool quoted, Command* cmd) {
    Buf body;
    buf_init(&body);
    for(;;) {
        Buf line;
        buf_init(&line);
        LineResult lr = reader_getline(r, &line, PROMPT_MORE);
        if(lr == LINE_INTERRUPTED || lr == LINE_ERROR) {
            if(lr == LINE_ERROR) sh_perror("read");
            buf_free(&line);
            buf_free(&body);
            return lr == LINE_ERROR ? CMD_READ_ERROR : CMD_INTERRUPTED;
        }
        if(lr == LINE_EOF) {
            sh_error("warning", "here-document delimited by end-of-file (wanted `%s')", delim);
            if(!shell_interactive) cmd->at_eof = true;
            buf_free(&line);
            break;
        }
        size_t n = line.len;
        if(n > 0 && line.data[n - 1] == '\n') n--;
        bool is_end = strlen(delim) == n && strncmp(line.data, delim, n) == 0;
        if(!is_end) {
            buf_add_mem(&body, line.data, n);
            buf_add_char(&body, '\n');
        }
        buf_free(&line);
        if(is_end) break;
    }

    char* error = NULL;
    Word text;
    bool ok = heredoc_word(body.data ? body.data : "", quoted, &text, &error);
    buf_free(&body);
    if(!ok) {
        sh_error(NULL, "%s", error);
        free(error);
        return CMD_SYNTAX_ERROR;
    }
    cmd->bodies = er_realloc(cmd->bodies, (size_t)(cmd->nbodies + 1) * sizeof(Word));
    cmd->bodies[cmd->nbodies++] = text;
    return CMD_READY;
}

static CmdResult read_new_heredocs(Reader* r, TokenList* tokens, Command* cmd) {
    int seen = 0;
    for(int i = 0; i + 1 < tokens->count; i++) {
        if(tokens->items[i].type != T_DLESS || tokens->items[i + 1].type != T_WORD) continue;
        seen++;
        if(seen <= cmd->nbodies) continue;
        Token* delim = &tokens->items[i + 1];
        CmdResult res = read_heredoc(r, delim->value, delim->quoted, cmd);
        if(res != CMD_READY) return res;
    }
    return CMD_READY;
}

static void show_tokens(TokenList* tokens, Command* cmd) {
    char* text = tokens_to_text(tokens);
    Buf b;
    buf_init(&b);
    buf_add_str(&b, text);
    free(text);
    for(int i = 0; i < cmd->nbodies; i++) {
        buf_add_str(&b, "HEREDOC   ");
        add_word_parts(&b, &cmd->bodies[i]);
        buf_add_char(&b, '\n');
    }
    if(write_all(STDOUT_FILENO, b.data ? b.data : "", b.len) < 0) sh_perror("write");
    buf_free(&b);
}

static CmdResult analyze(Reader* r, const Options* opt, Command* cmd, bool* more) {
    TokenList tokens = { NULL, 0, 0 };
    char* error = NULL;
    CmdResult res = CMD_READY;
    *more = false;

    LexResult lres = lex_line(cmd->text.data, cmd->at_eof, &tokens, &error);
    if(lres == LEX_MORE) {
        *more = true;
    } else if(lres == LEX_ERROR) {
        res = CMD_SYNTAX_ERROR;
    } else {
        res = read_new_heredocs(r, &tokens, cmd);
        if(res == CMD_READY && opt->dump_tokens) {
            show_tokens(&tokens, cmd);
            res = CMD_SHOWN;
        } else if(res == CMD_READY) {
            ParseResult pres = parse_line(&tokens, cmd->at_eof, &cmd->tree, &error);
            if(pres == PARSE_MORE) *more = true;
            else if(pres == PARSE_ERROR) res = CMD_SYNTAX_ERROR;
            else if(cmd->tree) {
                int next = 0;
                fill_heredocs(cmd->tree, cmd->bodies, &next);
            }
        }
    }
    tokens_free(&tokens);
    if(error) {
        sh_error(NULL, "%s", error);
        free(error);
    }
    return res;
}

static CmdResult read_command(Reader* r, const Options* opt, Command* cmd) {
    char* prompt = shell_interactive ? make_prompt() : NULL;
    const char* current = prompt ? prompt : "";
    CmdResult res;
    for(;;) {
        LineResult lr = reader_getline(r, &cmd->text, current);
        current = PROMPT_MORE;
        if(lr == LINE_INTERRUPTED) {
            res = CMD_INTERRUPTED;
            break;
        }
        if(lr == LINE_ERROR) {
            sh_perror("read");
            res = CMD_READ_ERROR;
            break;
        }
        if(lr == LINE_EOF) {
            if(cmd->text.len == 0) {
                res = CMD_EOF;
                break;
            }
            cmd->at_eof = true;
        }
        bool more = false;
        res = analyze(r, opt, cmd, &more);
        if(!more || res != CMD_READY) break;
    }
    free(prompt);
    return res;
}

static void execute(Command* cmd, const Options* opt) {
    if(opt->dump_ast) {
        char* text = tree_dump(cmd->tree);
        if(write_all(STDOUT_FILENO, text, strlen(text)) < 0) sh_perror("write");
        free(text);
        return;
    }
    char* line = command_line(cmd);
    exit_warned_now = false;
    last_status = run_node(cmd->tree, line);
    exit_warned = exit_warned_now;
    free(line);
}

static bool interactive_eof(void) {
    if(jobs_count_stopped() > 0 && !exit_warned) {
        put_stderr("There are stopped jobs.\n");
        exit_warned = true;
        return false;
    }
    put_stderr("exit\n");
    return true;
}

static int run_shell(Reader* r, const Options* opt) {
    for(;;) {
        if(fflush(stdout) == EOF) clearerr(stdout);
        if(shell_interactive) {
            jobs_wait_bg_block();
            jobs_update();
            jobs_notify();
            signals_clear_sigint();
        } else {
            jobs_update();
            jobs_forget_done();
        }

        Command cmd;
        command_init(&cmd);
        CmdResult res = read_command(r, opt, &cmd);

        if(res == CMD_INTERRUPTED) {
            last_status = STATUS_SIGNAL + SIGINT;
            command_free(&cmd);
            continue;
        }
        if(res == CMD_EOF && shell_interactive && !interactive_eof()) {
            command_free(&cmd);
            continue;
        }
        if(res == CMD_EOF || res == CMD_READ_ERROR) {
            command_free(&cmd);
            break;
        }
        if(res == CMD_SYNTAX_ERROR) {
            last_status = STATUS_SYNTAX;
            if(!shell_interactive) {
                command_free(&cmd);
                break;
            }
        }
        if(res == CMD_READY && cmd.tree) execute(&cmd, opt);

        bool stop = cmd.at_eof && !shell_interactive;
        command_free(&cmd);
        if(stop) break;
    }
    return last_status;
}

int main(int argc, char** argv) {
    Options opt = { false, false, NULL };
    int rc = parse_options(argc, argv, &opt);
    if(rc >= 0) return rc;

    bool interactive = opt.command == NULL && isatty(STDIN_FILENO);
    jobs_init_shell(interactive);
    init_pwd();

    Reader reader;
    if(opt.command) reader_from_string(&reader, opt.command);
    else reader_from_fd(&reader, STDIN_FILENO, interactive);

    int status = run_shell(&reader, &opt);

    jobs_shutdown();
    vars_free();
    reader_free(&reader);
    return status & EXIT_CODE_MASK;
}
