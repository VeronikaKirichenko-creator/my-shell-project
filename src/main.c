// main.c - точка входа mysh и главный цикл:
//   прочитать команду -> лексер -> парсер -> исполнитель (run_node из exec.c).
//
// Режимы запуска:
//   mysh                  интерактивный режим (stdin - терминал)
//   mysh -c 'команда'     выполнить одну строку
//   mysh < файл           читать команды со стандартного ввода
//   --dump-tokens         вывести лексемы вместо выполнения
//   --dump-ast            вывести дерево команд вместо выполнения
#include "common.h"
#include "exec.h"
#include "input.h"
#include "jobs.h"
#include "lexer.h"
#include "memory.h"
#include "parser.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PROMPT      "mysh$ " // основное приглашение
#define PROMPT_MORE "> "     // вторичное приглашение: команда продолжается

// параметры командной строки
typedef struct {
    bool dump_tokens;
    bool dump_ast;
    const char* command; // строка после -c или NULL
} Options;

// итог чтения одной команды
typedef enum {
    CMD_READY,        // дерево построено (или строка пустая)
    CMD_SHOWN,        // --dump-tokens: лексемы уже выведены
    CMD_SYNTAX_ERROR, // синтаксическая ошибка (сообщение уже выведено)
    CMD_INTERRUPTED,  // Ctrl+C во время ввода
    CMD_EOF,          // ввод закончился
    CMD_READ_ERROR    // ошибка чтения
} CmdResult;

// одна прочитанная команда
typedef struct {
    Buf text;        // строки команды (без текстов here-doc)
    char** bodies;   // тексты here-doc по порядку
    int nbodies;
    int cap_bodies;
    Node* tree;      // дерево команды
    bool at_eof;     // после этой команды ввод закончился
} Command;

// ---------- аргументы ----------

static void usage(void){
    fprintf(stderr, "usage: " SHELL_NAME " [--dump-tokens | --dump-ast] [-c command]\n");
}

// разобрать аргументы; -1 - всё хорошо, иначе код выхода
static int parse_options(int argc, char** argv, Options* opt){
    for(int i = 1; i < argc; i++){
        const char* a = argv[i];
        if(strcmp(a, "--dump-tokens") == 0){
            opt->dump_tokens = true;
        } else if(strcmp(a, "--dump-ast") == 0){
            opt->dump_ast = true;
        } else if(strcmp(a, "-c") == 0){
            if(i + 1 >= argc){
                sh_error("-c", "option requires an argument");
                return STATUS_SYNTAX;
            }
            opt->command = argv[++i];
            if(i + 1 < argc){
                sh_error(NULL, "arguments after -c command are not supported");
                return STATUS_SYNTAX;
            }
        } else if(a[0] == '-'){
            sh_error(a, "invalid option");
            usage();
            return STATUS_SYNTAX;
        } else {
            sh_error(a, "running a script file is not supported (use: " SHELL_NAME " < file)");
            return STATUS_SYNTAX;
        }
    }
    if(opt->dump_tokens && opt->dump_ast){
        sh_error(NULL, "--dump-tokens and --dump-ast cannot be used together");
        return STATUS_SYNTAX;
    }
    return -1;
}

// как bash: если $PWD не указывает на текущий каталог, исправляем его
static void init_pwd(void){
    char* cwd = getcwd(NULL, 0);
    if(cwd == NULL) return;
    const char* pwd = getenv("PWD");
    struct stat a, b;
    bool same = pwd && pwd[0] == '/' && stat(pwd, &a) == 0 && stat(cwd, &b) == 0
             && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
    if(!same && setenv("PWD", cwd, 1) < 0) sh_perror("setenv");
    free(cwd);
}

// ---------- одна команда ----------

static void command_init(Command* cmd){
    memset(cmd, 0, sizeof(*cmd));
    buf_init(&cmd->text);
}

static void command_free(Command* cmd){
    buf_free(&cmd->text);
    for(int i = 0; i < cmd->nbodies; i++) free(cmd->bodies[i]);
    free(cmd->bodies);
    free_tree(cmd->tree);
    command_init(cmd);
}

// строка команды для имени задания: без '\'+перевода строки, переводы строк -> пробелы
static char* command_line(Command* cmd){
    Buf out;
    buf_init(&out);
    const char* s = cmd->text.data ? cmd->text.data : "";
    for(size_t i = 0; s[i]; i++){
        if(s[i] == '\\' && s[i + 1] == '\n'){ i++; continue; }
        buf_add_char(&out, s[i] == '\n' ? ' ' : s[i]);
    }
    while(out.len > 0 && (out.data[out.len - 1] == ' ' || out.data[out.len - 1] == '\t')){
        out.data[--out.len] = '\0';
    }
    return buf_take(&out);
}

// прочитать текст одного here-doc до строки-ограничителя
static CmdResult read_heredoc(Reader* r, const char* delim, bool quoted, Command* cmd){
    Buf body;
    buf_init(&body);
    for(;;){
        if(shell_interactive) fputs(PROMPT_MORE, stderr);
        Buf line;
        buf_init(&line);
        LineResult lr = reader_getline(r, &line);
        if(lr == LINE_INTERRUPTED || lr == LINE_ERROR){
            if(lr == LINE_ERROR) sh_perror("read");
            buf_free(&line);
            buf_free(&body);
            return lr == LINE_ERROR ? CMD_READ_ERROR : CMD_INTERRUPTED;
        }
        if(lr == LINE_EOF){ // как bash: предупреждаем и берём то, что успели прочитать
            sh_error("warning", "here-document delimited by end-of-file (wanted `%s')", delim);
            cmd->at_eof = true;
            buf_free(&line);
            break;
        }
        // строка равна ограничителю (без '\n')?
        size_t n = line.len;
        if(n > 0 && line.data[n - 1] == '\n') n--;
        bool is_end = strlen(delim) == n && strncmp(line.data, delim, n) == 0;
        if(!is_end){
            buf_add_mem(&body, line.data, n);
            buf_add_char(&body, '\n');
        }
        buf_free(&line);
        if(is_end) break;
    }

    char* error = NULL;
    char* text = heredoc_text(body.data ? body.data : "", quoted, &error);
    buf_free(&body);
    if(text == NULL){
        sh_error(NULL, "%s", error);
        free(error);
        return CMD_SYNTAX_ERROR;
    }
    if(cmd->nbodies == cmd->cap_bodies){
        cmd->cap_bodies = cmd->cap_bodies ? cmd->cap_bodies * 2 : 4;
        cmd->bodies = er_realloc(cmd->bodies, (size_t)cmd->cap_bodies * sizeof(char*));
    }
    cmd->bodies[cmd->nbodies++] = text;
    return CMD_READY;
}

// прочитать тексты here-doc, которые открыты в уже прочитанных строках
static CmdResult read_new_heredocs(Reader* r, TokenList* tokens, Command* cmd){
    int seen = 0; // сколько << уже встретилось
    for(int i = 0; i + 1 < tokens->count; i++){
        if(tokens->items[i].type != T_DLESS || tokens->items[i + 1].type != T_WORD) continue;
        seen++;
        if(seen <= cmd->nbodies) continue; // этот уже прочитан
        Token* delim = &tokens->items[i + 1];
        CmdResult res = read_heredoc(r, delim->value, delim->quoted, cmd);
        if(res != CMD_READY) return res;
    }
    return CMD_READY;
}

// читать строки, пока они не сложатся в законченную команду:
// незакрытая кавычка, '\' в конце, | && || в конце или открытая скобка
// требуют продолжения (в интерактивном режиме - с приглашением "> ")
static CmdResult read_command(Reader* r, const Options* opt, Command* cmd){
    for(;;){
        LineResult lr = reader_getline(r, &cmd->text);
        if(lr == LINE_INTERRUPTED) return CMD_INTERRUPTED;
        if(lr == LINE_ERROR){
            sh_perror("read");
            return CMD_READ_ERROR;
        }
        if(lr == LINE_EOF){
            if(cmd->text.len == 0) return CMD_EOF;
            cmd->at_eof = true; // команда оборвалась на конце ввода
        }

        TokenList tokens = { NULL, 0, 0 };
        char* error = NULL;
        bool more = false;
        CmdResult res = CMD_READY;

        LexResult lres = lex_line(cmd->text.data, cmd->at_eof, &tokens, &error);
        if(lres == LEX_MORE){
            more = true;
        } else if(lres == LEX_ERROR){
            res = CMD_SYNTAX_ERROR;
        } else {
            res = read_new_heredocs(r, &tokens, cmd);
            if(res == CMD_READY && opt->dump_tokens){
                char* text = tokens_to_text(&tokens);
                fputs(text, stdout);
                free(text);
                for(int i = 0; i < cmd->nbodies; i++){
                    Buf b;
                    buf_init(&b);
                    buf_add_str(&b, "HEREDOC   ");
                    add_quoted(&b, cmd->bodies[i]);
                    printf("%s\n", b.data);
                    buf_free(&b);
                }
                res = CMD_SHOWN;
            } else if(res == CMD_READY){
                ParseResult pres = parse_line(&tokens, cmd->at_eof, &cmd->tree, &error);
                if(pres == PARSE_MORE) more = true;
                else if(pres == PARSE_ERROR) res = CMD_SYNTAX_ERROR;
                else if(cmd->tree){
                    int next = 0;
                    fill_heredocs(cmd->tree, cmd->bodies, &next);
                }
            }
        }
        tokens_free(&tokens);
        if(error){
            sh_error(NULL, "%s", error);
            free(error);
        }
        if(!more || res != CMD_READY) return res;
        if(shell_interactive) fputs(PROMPT_MORE, stderr);
    }
}

// ---------- главный цикл ----------

static void execute(Command* cmd, const Options* opt){
    if(opt->dump_ast){
        char* text = tree_dump(cmd->tree);
        fputs(text, stdout);
        free(text);
        return;
    }
    char* line = command_line(cmd);
    exit_warned_now = false;
    last_status = run_node(cmd->tree, line);
    exit_warned = exit_warned_now; // повторный exit сразу после предупреждения - выход
    free(line);
}

static int run_shell(Reader* r, const Options* opt){
    for(;;){
        fflush(stdout); // вывод --dump-* до приглашения
        if(shell_interactive){
            jobs_wait_bg_block(); // дать фоновому заданию вывести первые строки
            jobs_update();
            jobs_notify();        // ТЗ: уведомления - перед очередным приглашением
            fputs(PROMPT, stderr);
        } else {
            jobs_update();
            jobs_forget_done();
        }

        Command cmd;
        command_init(&cmd);
        CmdResult res = read_command(r, opt, &cmd);

        if(res == CMD_INTERRUPTED){ // Ctrl+C: набранное выбрасываем, новое приглашение
            fputc('\n', stderr);
            last_status = STATUS_SIGNAL + SIGINT;
            command_free(&cmd);
            continue;
        }
        if(res == CMD_EOF && shell_interactive){
            if(jobs_count_stopped() > 0 && !exit_warned){ // Ctrl+D при остановленных заданиях
                fprintf(stderr, "\nThere are stopped jobs.\n");
                exit_warned = true;
                command_free(&cmd);
                continue;
            }
            fprintf(stderr, "exit\n");
        }
        if(res == CMD_EOF || res == CMD_READ_ERROR){
            command_free(&cmd);
            break;
        }
        if(res == CMD_SYNTAX_ERROR){
            last_status = STATUS_SYNTAX;
            if(!shell_interactive){ // ТЗ: в неинтерактивном режиме - выход с кодом 2
                command_free(&cmd);
                break;
            }
        }
        if(res == CMD_READY && cmd.tree) execute(&cmd, opt);

        bool stop = cmd.at_eof;
        command_free(&cmd);
        if(stop) break;
    }
    return last_status;
}

int main(int argc, char** argv){
    Options opt = { false, false, NULL };
    int rc = parse_options(argc, argv, &opt);
    if(rc >= 0) return rc;

    bool interactive = opt.command == NULL && isatty(STDIN_FILENO);
    jobs_init_shell(interactive); // группа процессов, терминал, сигналы
    init_pwd();

    Reader reader;
    if(opt.command) reader_from_string(&reader, opt.command);
    else reader_from_fd(&reader, STDIN_FILENO, interactive);

    int status = run_shell(&reader, &opt);

    fflush(stdout);
    jobs_shutdown();
    reader_free(&reader);
    return status & EXIT_CODE_MASK;
}
