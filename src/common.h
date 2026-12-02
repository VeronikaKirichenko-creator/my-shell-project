#ifndef COMMON_H
#define COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

// имя интерпретатора 
#define SHELL_NAME "mysh"

#define STATUS_OK       0   // успех
#define STATUS_FAIL     1   // общая ошибка, в том числе ошибка перенаправления
#define STATUS_SYNTAX   2   // синтаксическая ошибка, неверные аргументы
#define STATUS_NOEXEC   126 // команда найдена, но запустить её нельзя
#define STATUS_NOTFOUND 127 // команда не найдена
#define STATUS_SIGNAL   128 // убит сигналом N -> код 128 + N

// код завершения процесса - младшие 8 бит (exit 256 -> 0)
#define EXIT_CODE_MASK 0xFF

// основания систем счисления для strtol
#define DECIMAL_BASE 10
#define OCTAL_BASE   8

typedef enum {
    PART_TEXT,
    PART_QUOTED,
    PART_VAR,
    PART_QVAR
} PartType;

typedef struct {
    PartType type;
    char* text;
} WordPart;

typedef struct {
    char* raw;
    WordPart* parts;
    int nparts;
} Word;

typedef enum {
    NODE_CMD,
    NODE_PIPE,
    NODE_AND,
    NODE_OR,
    NODE_SEQ,
    NODE_BG,
    NODE_MINISHELL,
    NODE_NOT,
    NODE_GROUP,
    NODE_TIME
} NodeType;

typedef enum {
    R_IN,
    R_OUT,
    R_APPEND,
    R_DUP_OUT,
    R_DUP_IN,
    R_HEREDOC,
    R_HERESTR,
    R_ALL_TO_FILE,
    R_ALL_APPEND,
    R_RDWR
} RedirType;

typedef struct Redir {
    RedirType type;
    int src;
    Word word;
    char* target;
    int dup_target;
    bool quoted;
    struct Redir* next;
} Redir;

typedef struct Node {
    NodeType type;
    Word* words;
    int nwords;
    char** argv;
    Redir* redirs;
    struct Node* left;
    struct Node* right;
} Node;

void sh_error(const char* who, const char* fmt, ...);

void sh_perror(const char* who);

void check_call(int rc, const char* who);

int write_all(int fd, const char* data, size_t len);

void put_stderr(const char* text);

#endif
