// lexer.c - лексер (первая фаза): строка -> список лексем.
//
// Что делает:
//   - делит текст на слова и операторы | & ; && || ( ) < > >> << <<< <& >& &>;
//     из двух вариантов оператора берётся более длинный (&& вместо & &);
//   - удаляет кавычки и '\' из слов: 'a b' -> a b, "x\"y" -> x"y;
//   - '#' в начале слова - комментарий до конца строки;
//   - находит конструкции bash, которых в mysh нет ($HOME, *, ~, {a,b} ...),
//     и сообщает об ошибке, чтобы они не выполнились «как обычный текст».
// Системных вызовов лексер не делает.
#include "common.h"
#include "lexer.h"
#include "memory.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define TOKENS_START_SIZE 16 // начальный размер списка лексем

// состояние лексера на время разбора одного текста
typedef struct {
    const char* s;   // разбираемый текст
    size_t pos;      // текущая позиция
    bool at_eof;     // продолжения ввода не будет
    TokenList* out;  // сюда складываем лексемы
    char* error;     // текст ошибки, если была
} Lexer;

// ---------- маленькие проверки символов ----------

// метасимволы: вне кавычек разделяют лексемы
static bool is_meta(char c){
    return c == ' ' || c == '\t' || c == '\n' || c == '|' || c == '&'
        || c == ';' || c == '(' || c == ')' || c == '<' || c == '>';
}

// первая буква имени переменной: буква или _
static bool is_name_start(char c){
    return isalpha((unsigned char)c) || c == '_';
}

// остальные буквы имени: ещё и цифры
static bool is_name_char(char c){
    return isalnum((unsigned char)c) || c == '_';
}

// ---------- лексемы и ошибки ----------

static Token* add_token(Lexer* lx, TokenType type){
    TokenList* list = lx->out;
    if(list->count == list->cap){
        list->cap = list->cap ? list->cap * 2 : TOKENS_START_SIZE;
        list->items = er_realloc(list->items, (size_t)list->cap * sizeof(Token));
    }
    Token* t = &list->items[list->count++];
    memset(t, 0, sizeof(*t));
    t->type = type;
    return t;
}

// запомнить текст ошибки и вернуть LEX_ERROR
static LexResult lex_fail(Lexer* lx, const char* fmt, ...){
    Buf msg;
    buf_init(&msg);
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(&msg, fmt, ap);
    va_end(ap);
    lx->error = buf_take(&msg);
    return LEX_ERROR;
}

// конструкция bash, которой нет в mysh
static LexResult unsupported(Lexer* lx, const char* what, const char* feature){
    return lex_fail(lx, "unsupported construct `%s': %s is not supported", what, feature);
}

// незакрытая кавычка: в конце ввода - ошибка, иначе просим ещё строку
static LexResult unterminated(Lexer* lx, char quote){
    if(!lx->at_eof) return LEX_MORE;
    return lex_fail(lx, "unexpected EOF while looking for matching `%c'", quote);
}

// ---------- подстановки $... (в mysh их нет) ----------

// начинает ли символ c после '$' подстановку bash;
// в двойных кавычках $'...' и $"..." не действуют
static bool is_expansion_start(char c, bool in_dquote){
    if(is_name_char(c)) return true;                     // $HOME, $1
    if(c != '\0' && strchr("{(?*@#$!-", c)) return true; // ${..} $(..) $? $$ ...
    return !in_dquote && (c == '\'' || c == '"');        // $'..' $".."
}

// сообщение о подстановке, которая начинается с '$' в позиции p
static LexResult dollar_error(Lexer* lx, const char* p){
    if(p[1] == '(' && p[2] == '(') return unsupported(lx, "$((", "arithmetic expansion");
    if(p[1] == '(') return unsupported(lx, "$(", "command substitution");
    if(p[1] == '{') return unsupported(lx, "${", "parameter expansion");
    if(p[1] == '\'') return unsupported(lx, "$'", "ANSI-C quoting");
    if(p[1] == '"') return unsupported(lx, "$\"", "locale translation");
    // $ИМЯ целиком или $ и один специальный символ ($?, $1)
    size_t n = 2;
    if(is_name_start(p[1])){
        n = 1;
        while(is_name_char(p[n])) n++;
    }
    char* what = er_strndup(p, n);
    LexResult r = unsupported(lx, what, "parameter expansion");
    free(what);
    return r;
}

// ---------- проверки по всему слову ----------

// то, что видно только по нескольким символам слова: [..] и {a,b}
typedef struct {
    bool bracket_open; // была '[' без кавычек
    int brace_depth;   // глубина '{' без кавычек
    bool brace_list;   // внутри {..} были ',' или '..'
} WordChecks;

// символ слова вне кавычек: не начинает ли он конструкцию, которой нет в mysh
static LexResult check_unquoted(Lexer* lx, size_t i, size_t word_start, WordChecks* wc){
    const char* s = lx->s;
    switch(s[i]){
        case '$':
            if(is_expansion_start(s[i + 1], false)) return dollar_error(lx, s + i);
            break;
        case '`':
            return unsupported(lx, "`", "command substitution");
        case '*':
            return unsupported(lx, "*", "pathname expansion");
        case '?':
            return unsupported(lx, "?", "pathname expansion");
        case '[':
            wc->bracket_open = true;
            break;
        case ']':
            if(wc->bracket_open) return unsupported(lx, "[...]", "pathname expansion");
            break;
        case '~':
            if(i == word_start) return unsupported(lx, "~", "tilde expansion");
            break;
        case '{':
            wc->brace_depth++;
            break;
        case ',':
            if(wc->brace_depth > 0) wc->brace_list = true;
            break;
        case '.':
            if(wc->brace_depth > 0 && s[i + 1] == '.') wc->brace_list = true;
            break;
        case '}':
            if(wc->brace_depth > 0){
                if(wc->brace_list) return unsupported(lx, "{...}", "brace expansion");
                wc->brace_depth--;
            }
            break;
        default:
            break;
    }
    return LEX_OK;
}

// ---------- слова ----------

// содержимое двойных кавычек; *pos стоит после открывающей '"'
static LexResult lex_dquote(Lexer* lx, size_t* pos, Buf* value){
    const char* s = lx->s;
    size_t j = *pos;
    for(;;){
        char c = s[j];
        if(c == '\0') return unterminated(lx, '"');
        if(c == '"') break;
        if(c == '\\'){
            char e = s[j + 1];
            if(e == '\n'){            // \ + перевод строки - продолжение строки
                j += 2;
                continue;
            }
            if(e == '"' || e == '\\' || e == '$' || e == '`'){
                buf_add_char(value, e); // экранированный символ
                j += 2;
                continue;
            }
            buf_add_char(value, '\\');  // перед другими символами '\' обычная: "a\tb" -> a\tb
            j++;
            continue;
        }
        if(c == '$' && is_expansion_start(s[j + 1], true)) return dollar_error(lx, s + j);
        if(c == '`') return unsupported(lx, "`", "command substitution");
        buf_add_char(value, c);
        j++;
    }
    *pos = j + 1; // пропускаем закрывающую '"'
    return LEX_OK;
}

// похоже ли слово на присваивание ИМЯ=... или ИМЯ+=...
static bool looks_like_assignment(const char* raw){
    if(!is_name_start(raw[0])) return false;
    size_t i = 1;
    while(is_name_char(raw[i])) i++;
    return raw[i] == '=' || (raw[i] == '+' && raw[i + 1] == '=');
}

// {имя} перед < или > - перенаправление в дескриптор-переменную (bash)
static bool is_fd_variable(const char* raw, size_t len){
    if(len < 3 || raw[0] != '{' || raw[len - 1] != '}' || !is_name_start(raw[1])) return false;
    for(size_t k = 1; k + 1 < len; k++){
        if(!is_name_char(raw[k])) return false;
    }
    return true;
}

static LexResult lex_word(Lexer* lx){
    const char* s = lx->s;
    size_t start = lx->pos;
    size_t i = start;
    Buf value;
    buf_init(&value);
    bool quoted = false;
    WordChecks wc = { false, 0, false };
    LexResult r = LEX_OK;

    // слово идёт до метасимвола вне кавычек
    while(r == LEX_OK && s[i] != '\0' && !is_meta(s[i])){
        char c = s[i];
        if(c == '\\'){
            if(s[i + 1] == '\n'){             // \ + перевод строки внутри слова
                if(s[i + 2] == '\0' && !lx->at_eof) r = LEX_MORE;
                i += 2;
            } else if(s[i + 1] == '\0'){       // '\' в самом конце текста
                if(lx->at_eof){
                    buf_add_char(&value, '\\');
                    i++;
                } else {
                    r = LEX_MORE;
                }
            } else {                           // \x -> x
                buf_add_char(&value, s[i + 1]);
                quoted = true;
                i += 2;
            }
        } else if(c == '\''){
            // одинарные кавычки: всё до следующей ' как есть
            quoted = true;
            const char* close = strchr(s + i + 1, '\'');
            if(close == NULL){
                r = unterminated(lx, '\'');
            } else {
                buf_add_mem(&value, s + i + 1, (size_t)(close - (s + i + 1)));
                i = (size_t)(close - s) + 1;
            }
        } else if(c == '"'){
            quoted = true;
            i++;
            r = lex_dquote(lx, &i, &value);
        } else {
            r = check_unquoted(lx, i, start, &wc);
            if(r == LEX_OK){
                buf_add_char(&value, c);
                i++;
            }
        }
    }
    if(r != LEX_OK){
        buf_free(&value);
        return r;
    }

    size_t len = i - start;
    char next = s[i];
    TokenType type = T_WORD;
    if(next == '<' || next == '>'){
        // цифры прямо перед < или > - номер дескриптора: 2>file
        bool digits = !quoted && len > 0;
        for(size_t k = start; k < i; k++){
            if(!isdigit((unsigned char)s[k])) digits = false;
        }
        const char* problem = NULL;
        if(digits && len > 1) problem = "file descriptor number above 9";
        if(!quoted && is_fd_variable(s + start, len)) problem = "redirection to a variable file descriptor";
        if(problem){
            buf_free(&value);
            char* what = er_strndup(s + start, len);
            LexResult res = unsupported(lx, what, problem);
            free(what);
            return res;
        }
        if(digits) type = T_IO_NUMBER;
    }

    Token* t = add_token(lx, type);
    t->value = buf_take(&value);
    t->raw = er_strndup(s + start, len);
    t->quoted = quoted;
    t->assignment = !quoted && looks_like_assignment(t->raw);
    lx->pos = i;
    return LEX_OK;
}

// ---------- операторы ----------

static LexResult lex_operator(Lexer* lx){
    const char* p = lx->s + lx->pos;
    TokenType type;
    size_t len = 1;
    switch(p[0]){
        case '|':
            if(p[1] == '|'){ type = T_OR; len = 2; }
            else if(p[1] == '&') return unsupported(lx, "|&", "piping of standard error");
            else type = T_PIPE;
            break;
        case '&':
            if(p[1] == '&'){ type = T_AND; len = 2; }
            else if(p[1] == '>' && p[2] == '>') return unsupported(lx, "&>>", "appending both outputs");
            else if(p[1] == '>'){ type = T_ANDGREAT; len = 2; }
            else type = T_AMP;
            break;
        case ';':
            if(p[1] == ';' || p[1] == '&'){
                char op[3] = { p[0], p[1], '\0' };
                return lex_fail(lx, "syntax error near unexpected token `%s'", op);
            }
            type = T_SEMI;
            break;
        case '(':
            if(p[1] == '(') return unsupported(lx, "((", "arithmetic evaluation");
            type = T_LPAREN;
            break;
        case ')':
            type = T_RPAREN;
            break;
        case '<':
            if(p[1] == '<' && p[2] == '<'){ type = T_TLESS; len = 3; }
            else if(p[1] == '<' && p[2] == '-') return unsupported(lx, "<<-", "here-document with tab stripping");
            else if(p[1] == '<'){ type = T_DLESS; len = 2; }
            else if(p[1] == '>') return unsupported(lx, "<>", "read-write redirection");
            else if(p[1] == '&'){ type = T_LESSAND; len = 2; }
            else if(p[1] == '(') return unsupported(lx, "<(", "process substitution");
            else type = T_LESS;
            break;
        default: // '>'
            if(p[1] == '>'){ type = T_DGREAT; len = 2; }
            else if(p[1] == '|') return unsupported(lx, ">|", "noclobber override");
            else if(p[1] == '&'){ type = T_GREATAND; len = 2; }
            else if(p[1] == '(') return unsupported(lx, ">(", "process substitution");
            else type = T_GREAT;
            break;
    }
    add_token(lx, type);
    lx->pos += len;
    return LEX_OK;
}

// ---------- главный цикл ----------

LexResult lex_line(const char* text, bool at_eof, TokenList* out, char** error){
    Lexer lx = { text, 0, at_eof, out, NULL };
    *error = NULL;
    for(;;){
        const char* p = text + lx.pos;
        LexResult r;
        switch(p[0]){
            case '\0':
                add_token(&lx, T_END);
                return LEX_OK;
            case ' ':
            case '\t':
                lx.pos++;
                continue;
            case '\n':
                add_token(&lx, T_NEWLINE);
                lx.pos++;
                continue;
            case '#': // комментарий: мы в начале слова - пропускаем до конца строки
                while(text[lx.pos] != '\0' && text[lx.pos] != '\n') lx.pos++;
                continue;
            case '\\':
                if(p[1] == '\n'){ // продолжение строки между словами
                    if(p[2] == '\0' && !at_eof) return LEX_MORE;
                    lx.pos += 2;
                    continue;
                }
                r = lex_word(&lx);
                break;
            case '|': case '&': case ';': case '(': case ')': case '<': case '>':
                r = lex_operator(&lx);
                break;
            default:
                r = lex_word(&lx);
                break;
        }
        if(r != LEX_OK){
            *error = lx.error;
            return r;
        }
    }
}

void tokens_free(TokenList* list){
    for(int i = 0; i < list->count; i++){
        free(list->items[i].value);
        free(list->items[i].raw);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

// как выглядит каждый оператор
static const char* op_text(TokenType type){
    switch(type){
        case T_PIPE:     return "|";
        case T_AMP:      return "&";
        case T_SEMI:     return ";";
        case T_AND:      return "&&";
        case T_OR:       return "||";
        case T_LPAREN:   return "(";
        case T_RPAREN:   return ")";
        case T_LESS:     return "<";
        case T_GREAT:    return ">";
        case T_DGREAT:   return ">>";
        case T_DLESS:    return "<<";
        case T_TLESS:    return "<<<";
        case T_LESSAND:  return "<&";
        case T_GREATAND: return ">&";
        case T_ANDGREAT: return "&>";
        default:         return "newline";
    }
}

const char* token_text(const Token* t){
    if(t->type == T_WORD || t->type == T_IO_NUMBER) return t->raw;
    return op_text(t->type);
}

void add_quoted(Buf* out, const char* s){
    buf_add_char(out, '"');
    for(; *s; s++){
        unsigned char c = (unsigned char)*s;
        if(c == '"') buf_add_str(out, "\\\"");
        else if(c == '\\') buf_add_str(out, "\\\\");
        else if(c == '\n') buf_add_str(out, "\\n");
        else if(c == '\t') buf_add_str(out, "\\t");
        else if(c < ' ' || c == 0x7f) buf_printf(out, "\\x%02x", c); // прочие управляющие символы
        else buf_add_char(out, (char)c);
    }
    buf_add_char(out, '"');
}

char* tokens_to_text(const TokenList* list){
    Buf out;
    buf_init(&out);
    for(int i = 0; i < list->count; i++){
        const Token* t = &list->items[i];
        if(t->type == T_WORD || t->type == T_IO_NUMBER){
            buf_add_str(&out, t->type == T_WORD ? "WORD      " : "IO_NUMBER ");
            add_quoted(&out, t->value);
            if(strcmp(t->value, t->raw) != 0){ // покажем и исходную запись
                buf_add_str(&out, "  raw=");
                add_quoted(&out, t->raw);
            }
        } else if(t->type == T_NEWLINE){
            buf_add_str(&out, "NEWLINE");
        } else if(t->type == T_END){
            buf_add_str(&out, "END");
        } else {
            buf_printf(&out, "OPERATOR  %s", op_text(t->type));
        }
        buf_add_char(&out, '\n');
    }
    return buf_take(&out);
}

char* heredoc_text(const char* body, bool quoted, char** error){
    *error = NULL;
    if(quoted) return er_strdup(body); // <<'EOF' - текст как есть

    // <<EOF - как в двойных кавычках: \ снимается перед $ ` \ и переводом строки
    Lexer lx = { body, 0, true, NULL, NULL };
    Buf out;
    buf_init(&out);
    for(size_t i = 0; body[i] != '\0'; ){
        char c = body[i];
        if(c == '\\' && body[i + 1] == '\n'){
            i += 2;
            continue;
        }
        if(c == '\\' && (body[i + 1] == '$' || body[i + 1] == '`' || body[i + 1] == '\\')){
            buf_add_char(&out, body[i + 1]);
            i += 2;
            continue;
        }
        if((c == '$' && is_expansion_start(body[i + 1], true)) || c == '`'){
            if(c == '$') dollar_error(&lx, body + i);
            else unsupported(&lx, "`", "command substitution");
            buf_free(&out);
            *error = lx.error;
            return NULL;
        }
        buf_add_char(&out, c);
        i++;
    }
    return buf_take(&out);
}
