// input.h - чтение командных строк: с терминала, из файла или канала
// (mysh < файл) и из строки (mysh -c '...').
#ifndef INPUT_H
#define INPUT_H

#include "common.h"
#include "memory.h"

typedef enum {
    LINE_OK,          // в буфер дописана строка (с '\n', если он был)
    LINE_EOF,         // ввод закончился, ничего не дописано
    LINE_INTERRUPTED, // нажали Ctrl+C (интерактивный режим)
    LINE_ERROR        // ошибка чтения, errno установлен
} LineResult;

typedef struct {
    int fd;              // откуда читаем; -1 - из строки str
    const char* str;     // строка для режима -c
    size_t str_pos;      // сколько символов строки уже отдано
    bool interactive;    // терминал: Ctrl+C прерывает ввод
    bool seekable;       // обычный файл: читаем блоком и отматываем лишнее назад
    char* pending;       // прочитано с терминала, но ещё не отдано
    size_t pending_len;
    size_t pending_pos;
} Reader;

void reader_from_fd(Reader* r, int fd, bool interactive);
void reader_from_string(Reader* r, const char* s);
void reader_free(Reader* r);

// дописать в line следующую строку ввода
LineResult reader_getline(Reader* r, Buf* line);

#endif
