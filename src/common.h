// common.h - общие определения для всех модулей mysh:
// имя программы, коды возврата, дерево команд (Node, Redir)
// и функции для сообщений об ошибках.
#ifndef COMMON_H
#define COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

// имя интерпретатора - с него начинается каждое сообщение об ошибке
#define SHELL_NAME "mysh"

// коды возврата (ТЗ, раздел «Выполнение простой команды»)
#define STATUS_OK       0    // успех
#define STATUS_FAIL     1    // общая ошибка, в том числе ошибка перенаправления
#define STATUS_SYNTAX   2    // синтаксическая ошибка, неверные аргументы
#define STATUS_NOEXEC   126  // команда найдена, но запустить её нельзя
#define STATUS_NOTFOUND 127  // команда не найдена
#define STATUS_SIGNAL   128  // убит сигналом N -> код 128 + N

// код завершения процесса - младшие 8 бит (exit 256 -> 0)
#define EXIT_CODE_MASK 0xFF

// виды узлов дерева команд
typedef enum {
    NODE_CMD,       // простая команда: argv + redirs
    NODE_PIPE,      // left | right; a | b | c -> PIPE(PIPE(a, b), c)
    NODE_AND,       // left && right
    NODE_OR,        // left || right
    NODE_SEQ,       // left ; right
    NODE_BG,        // left & right; после & команды может не быть (right == NULL)
    NODE_MINISHELL  // ( left ) + redirs
} NodeType;

// виды перенаправлений
typedef enum {
    R_IN,          // [n]< файл
    R_OUT,         // [n]> файл
    R_APPEND,      // [n]>> файл
    R_DUP_OUT,     // [n]>&m
    R_DUP_IN,      // [n]<&m
    R_HEREDOC,     // << СЛОВО  (target - текст документа)
    R_HERESTR,     // <<< слово (target - само слово)
    R_ALL_TO_FILE  // &> файл   (stdout и stderr в один файл)
} RedirType;

// одно перенаправление; у команды их список в порядке записи
typedef struct Redir {
    RedirType type;
    int src;            // явный номер дескриптора (2 в 2>file); -1, если не указан
    char* target;       // имя файла, текст here-doc или слово here-string
    int dup_target;     // m в n>&m и n<&m
    bool quoted;        // here-doc: ограничитель был в кавычках (текст берётся как есть)
    struct Redir* next; // следующее перенаправление или NULL
} Redir;

// узел дерева команд
typedef struct Node {
    NodeType type;
    char** argv;        // NODE_CMD: слова команды, последний элемент NULL
    Redir* redirs;      // NODE_CMD и NODE_MINISHELL: список перенаправлений
    struct Node* left;  // левый операнд или содержимое скобок
    struct Node* right; // правый операнд
} Node;

// сообщение «mysh: who: текст»; если who == NULL - «mysh: текст»
void sh_error(const char* who, const char* fmt, ...);

// ошибка системного вызова: «mysh: who: strerror(errno)»
void sh_perror(const char* who);

// записать len байт в fd целиком (повтор при EINTR и неполной записи);
// 0 - успех, -1 - ошибка (errno сохранён)
int write_all(int fd, const char* data, size_t len);

#endif
