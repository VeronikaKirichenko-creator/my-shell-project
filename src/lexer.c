// лексер: строка команды -> список лексем.
#include "common.h"
#include "lexer.h"
#include "memory.h"
#include "word.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define TOKENS_START_SIZE 16   // начальный размер списка лексем
#define ASCII_DEL         0x7f // управляющий символ DEL

typedef struct {
    const char* s;
    size_t pos;
    bool at_eof;
    TokenList* out;
    char* error;
} Lexer;

typedef struct {
    Word word;
    Buf value;
    bool quoted;
} WordState;

static bool is_meta(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '|' || c == '&' || c == ';' || c == '(' || c == ')' || c == '<' || c == '>';
}

static bool is_name_start(char c) {
    return isalpha((unsigned char)c) || c == '_';
}

static bool is_name_char(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

static Token* add_token(Lexer* lx, TokenType type) {
    TokenList* list = lx->out;
    if(list->count == list->cap) {
        list->cap = list->cap ? list->cap * 2 : TOKENS_START_SIZE;
        list->items = er_realloc(list->items, (size_t)list->cap * sizeof(Token));
    }
    Token* t = &list->items[list->count++];
    memset(t, 0, sizeof(*t));
    t->type = type;
    word_init(&t->word);
    return t;
}

static LexResult lex_fail(Lexer* lx, const char* fmt, ...) {
    Buf msg;
    buf_init(&msg);
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(&msg, fmt, ap);
    va_end(ap);
    lx->error = buf_take(&msg);
    return LEX_ERROR;
}

static LexResult unsupported(Lexer* lx, const char* what, const char* feature) {
    return lex_fail(lx, "unsupported construct `%s': %s is not supported", what, feature);
}

static LexResult unterminated(Lexer* lx, char quote) {
    if(!lx->at_eof) return LEX_MORE;
    return lex_fail(lx, "unexpected EOF while looking for matching `%c'", quote);
}

static void ws_init(WordState* ws) {
    word_init(&ws->word);
    buf_init(&ws->value);
    ws->quoted = false;
}

static void ws_free(WordState* ws) {
    word_free(&ws->word);
    buf_free(&ws->value);
}

static void ws_char(WordState* ws, PartType type, char c) {
    word_add_text(&ws->word, type, &c, 1);
    buf_add_char(&ws->value, c);
}

static void ws_open_quote(WordState* ws) {
    word_add_text(&ws->word, PART_QUOTED, "", 0);
    ws->quoted = true;
}

static LexResult lex_dollar(Lexer* lx, size_t* pos, WordState* ws, bool in_dquote) {
    const char* p = lx->s + *pos;
    if(p[1] == '(' && p[2] == '(') return unsupported(lx, "$((", "arithmetic expansion");
    if(p[1] == '(') return unsupported(lx, "$(", "command substitution");
    if(p[1] == '{') return unsupported(lx, "${", "parameter expansion");

    PartType var_type = in_dquote ? PART_QVAR : PART_VAR;
    size_t n = 0;
    if(p[1] == '?') {
        n = 1;
    } else if(is_name_start(p[1])) {
        while(is_name_char(p[1 + n])) n++;
    }
    if(n == 0) {
        ws_char(ws, in_dquote ? PART_QUOTED : PART_TEXT, '$');
        (*pos)++;
        return LEX_OK;
    }
    word_add_var(&ws->word, var_type, p + 1, n);
    buf_add_mem(&ws->value, p, n + 1);
    *pos += n + 1;
    return LEX_OK;
}

typedef struct {
    int brace_depth;
    bool brace_list;
} WordChecks;

static LexResult check_unquoted(Lexer* lx, size_t i, size_t word_start, WordChecks* wc) {
    const char* s = lx->s;
    switch(s[i]) {
        case '`':
            return unsupported(lx, "`", "command substitution");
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
            if(wc->brace_depth > 0) {
                if(wc->brace_list) return unsupported(lx, "{...}", "brace expansion");
                wc->brace_depth--;
            }
            break;
        default:
            break;
    }
    return LEX_OK;
}

static LexResult lex_dquote(Lexer* lx, size_t* pos, WordState* ws) {
    const char* s = lx->s;
    ws_open_quote(ws);
    for(;;) {
        char c = s[*pos];
        if(c == '\0') return unterminated(lx, '"');
        if(c == '"') break;
        if(c == '\\') {
            char e = s[*pos + 1];
            if(e == '\n') {
                *pos += 2;
                continue;
            }
            if(e == '"' || e == '\\' || e == '$' || e == '`') {
                ws_char(ws, PART_QUOTED, e);
                *pos += 2;
                continue;
            }
            ws_char(ws, PART_QUOTED, '\\');
            (*pos)++;
            continue;
        }
        if(c == '$') {
            LexResult r = lex_dollar(lx, pos, ws, true);
            if(r != LEX_OK) return r;
            continue;
        }
        if(c == '`') return unsupported(lx, "`", "command substitution");
        ws_char(ws, PART_QUOTED, c);
        (*pos)++;
    }
    (*pos)++;
    return LEX_OK;
}

static bool looks_like_assignment(const char* raw) {
    if(!is_name_start(raw[0])) return false;
    size_t i = 1;
    while(is_name_char(raw[i])) i++;
    return raw[i] == '=' || (raw[i] == '+' && raw[i + 1] == '=');
}

static bool is_fd_variable(const char* raw, size_t len) {
    if(len < 3 || raw[0] != '{' || raw[len - 1] != '}' || !is_name_start(raw[1])) return false;
    for(size_t k = 1; k + 1 < len; k++) {
        if(!is_name_char(raw[k])) return false;
    }
    return true;
}

static LexResult lex_word_step(Lexer* lx, size_t* i, size_t start, WordState* ws, WordChecks* wc) {
    const char* s = lx->s;
    char c = s[*i];
    if(c == '\\') {
        if(s[*i + 1] == '\n') {
            if(s[*i + 2] == '\0' && !lx->at_eof) return LEX_MORE;
            *i += 2;
        } else if(s[*i + 1] == '\0') {
            if(!lx->at_eof) return LEX_MORE;
            ws_char(ws, PART_TEXT, '\\');
            (*i)++;
        } else {
            ws_char(ws, PART_QUOTED, s[*i + 1]);
            ws->quoted = true;
            *i += 2;
        }
        return LEX_OK;
    }
    if(c == '\'') {
        const char* close = strchr(s + *i + 1, '\'');
        if(close == NULL) return unterminated(lx, '\'');
        ws_open_quote(ws);
        size_t n = (size_t)(close - (s + *i + 1));
        word_add_text(&ws->word, PART_QUOTED, s + *i + 1, n);
        buf_add_mem(&ws->value, s + *i + 1, n);
        *i = (size_t)(close - s) + 1;
        return LEX_OK;
    }
    if(c == '"') {
        (*i)++;
        return lex_dquote(lx, i, ws);
    }
    if(c == '$') return lex_dollar(lx, i, ws, false);

    LexResult r = check_unquoted(lx, *i, start, wc);
    if(r != LEX_OK) return r;
    ws_char(ws, PART_TEXT, c);
    (*i)++;
    return LEX_OK;
}

static LexResult lex_word(Lexer* lx) {
    const char* s = lx->s;
    size_t start = lx->pos;
    size_t i = start;
    WordState ws;
    ws_init(&ws);
    WordChecks wc = { 0, false };

    while(s[i] != '\0' && !is_meta(s[i])) {
        LexResult r = lex_word_step(lx, &i, start, &ws, &wc);
        if(r != LEX_OK) {
            ws_free(&ws);
            return r;
        }
    }

    size_t len = i - start;
    TokenType type = T_WORD;
    if(s[i] == '<' || s[i] == '>') {
        bool digits = word_is_plain(&ws.word);
        for(size_t k = start; k < i && digits; k++) {
            if(!isdigit((unsigned char)s[k])) digits = false;
        }
        const char* problem = NULL;
        if(digits && len > 1) problem = "file descriptor number above 9";
        if(!ws.quoted && is_fd_variable(s + start, len)) problem = "redirection to a variable file descriptor";
        if(problem) {
            ws_free(&ws);
            char* what = er_strndup(s + start, len);
            LexResult res = unsupported(lx, what, problem);
            free(what);
            return res;
        }
        if(digits) type = T_IO_NUMBER;
    }

    Token* t = add_token(lx, type);
    t->word = ws.word;
    t->word.raw = er_strndup(s + start, len);
    t->value = buf_take(&ws.value);
    t->raw = er_strndup(s + start, len);
    t->quoted = ws.quoted;
    t->assignment = !ws.quoted && looks_like_assignment(t->raw);
    lx->pos = i;
    return LEX_OK;
}

static LexResult lex_less(Lexer* lx, const char* p, TokenType* type, size_t* len) {
    if(p[1] == '<' && p[2] == '<') {
        *type = T_TLESS;
        *len = 3;
    } else if(p[1] == '<' && p[2] == '-') return unsupported(lx, "<<-", "here-document with tab stripping");
    else if(p[1] == '<') {
        *type = T_DLESS;
        *len = 2;
    } else if(p[1] == '>') {
        *type = T_LESSGREAT;
        *len = 2;
    } else if(p[1] == '&') {
        *type = T_LESSAND;
        *len = 2;
    } else if(p[1] == '(') return unsupported(lx, "<(", "process substitution");
    else *type = T_LESS;
    return LEX_OK;
}

static LexResult lex_great(Lexer* lx, const char* p, TokenType* type, size_t* len) {
    if(p[1] == '>') {
        *type = T_DGREAT;
        *len = 2;
    } else if(p[1] == '|') return unsupported(lx, ">|", "noclobber override");
    else if(p[1] == '&') {
        *type = T_GREATAND;
        *len = 2;
    } else if(p[1] == '(') return unsupported(lx, ">(", "process substitution");
    else *type = T_GREAT;
    return LEX_OK;
}

static LexResult lex_operator(Lexer* lx) {
    const char* p = lx->s + lx->pos;
    TokenType type = T_END;
    size_t len = 1;
    LexResult r = LEX_OK;
    switch(p[0]) {
        case '|':
            if(p[1] == '|') {
                type = T_OR;
                len = 2;
            } else if(p[1] == '&') {
                type = T_PIPEAND;
                len = 2;
            } else type = T_PIPE;
            break;
        case '&':
            if(p[1] == '&') {
                type = T_AND;
                len = 2;
            } else if(p[1] == '>' && p[2] == '>') {
                type = T_ANDDGREAT;
                len = 3;
            } else if(p[1] == '>') {
                type = T_ANDGREAT;
                len = 2;
            } else type = T_AMP;
            break;
        case ';':
            if(p[1] == ';' || p[1] == '&') {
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
            r = lex_less(lx, p, &type, &len);
            break;
        default:
            r = lex_great(lx, p, &type, &len);
            break;
    }
    if(r != LEX_OK) return r;
    add_token(lx, type);
    lx->pos += len;
    return LEX_OK;
}

LexResult lex_line(const char* text, bool at_eof, TokenList* out, char** error) {
    Lexer lx = { text, 0, at_eof, out, NULL };
    *error = NULL;
    for(;;) {
        const char* p = text + lx.pos;
        LexResult r;
        switch(p[0]) {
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
            case '#':
                while(text[lx.pos] != '\0' && text[lx.pos] != '\n') lx.pos++;
                continue;
            case '\\':
                if(p[1] == '\n') {
                    if(p[2] == '\0' && !at_eof) return LEX_MORE;
                    lx.pos += 2;
                    continue;
                }
                r = lex_word(&lx);
                break;
            case '|':
            case '&':
            case ';':
            case '(':
            case ')':
            case '<':
            case '>':
                r = lex_operator(&lx);
                break;
            default:
                r = lex_word(&lx);
                break;
        }
        if(r != LEX_OK) {
            *error = lx.error;
            return r;
        }
    }
}

void tokens_free(TokenList* list) {
    for(int i = 0; i < list->count; i++) {
        word_free(&list->items[i].word);
        free(list->items[i].value);
        free(list->items[i].raw);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

static const char* op_text(TokenType type) {
    switch(type) {
        case T_PIPE: return "|";
        case T_PIPEAND: return "|&";
        case T_AMP: return "&";
        case T_SEMI: return ";";
        case T_AND: return "&&";
        case T_OR: return "||";
        case T_LPAREN: return "(";
        case T_RPAREN: return ")";
        case T_LESS: return "<";
        case T_GREAT: return ">";
        case T_DGREAT: return ">>";
        case T_LESSGREAT: return "<>";
        case T_ANDGREAT: return "&>";
        case T_ANDDGREAT: return "&>>";
        case T_DLESS: return "<<";
        case T_TLESS: return "<<<";
        case T_LESSAND: return "<&";
        case T_GREATAND: return ">&";
        default: return "newline";
    }
}

const char* token_text(const Token* t) {
    if(t->type == T_WORD || t->type == T_IO_NUMBER) return t->raw;
    return op_text(t->type);
}

void add_quoted(Buf* out, const char* s) {
    buf_add_char(out, '"');
    for(; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if(c == '"') buf_add_str(out, "\\\"");
        else if(c == '\\') buf_add_str(out, "\\\\");
        else if(c == '\n') buf_add_str(out, "\\n");
        else if(c == '\t') buf_add_str(out, "\\t");
        else if(c < ' ' || c == ASCII_DEL) buf_printf(out, "\\x%02x", c);
        else buf_add_char(out, (char)c);
    }
    buf_add_char(out, '"');
}

void add_word_parts(Buf* out, const Word* w) {
    for(int i = 0; i < w->nparts; i++) {
        const WordPart* p = &w->parts[i];
        switch(p->type) {
            case PART_TEXT: buf_printf(out, "[%s]", p->text); break;
            case PART_QUOTED: buf_printf(out, "['%s']", p->text); break;
            case PART_VAR: buf_printf(out, "[$%s]", p->text); break;
            case PART_QVAR: buf_printf(out, "[\"$%s\"]", p->text); break;
        }
    }
}

char* tokens_to_text(const TokenList* list) {
    Buf out;
    buf_init(&out);
    for(int i = 0; i < list->count; i++) {
        const Token* t = &list->items[i];
        if(t->type == T_WORD || t->type == T_IO_NUMBER) {
            buf_add_str(&out, t->type == T_WORD ? "WORD      " : "IO_NUMBER ");
            add_quoted(&out, t->raw);
            if(!word_is_plain(&t->word)) {
                buf_add_str(&out, "  parts=");
                add_word_parts(&out, &t->word);
            }
        } else if(t->type == T_NEWLINE) {
            buf_add_str(&out, "NEWLINE");
        } else if(t->type == T_END) {
            buf_add_str(&out, "END");
        } else {
            buf_printf(&out, "OPERATOR  %s", op_text(t->type));
        }
        buf_add_char(&out, '\n');
    }
    return buf_take(&out);
}

bool heredoc_word(const char* body, bool quoted, Word* out, char** error) {
    *error = NULL;
    word_init(out);
    if(quoted) {
        word_add_text(out, PART_QUOTED, body, strlen(body));
        return true;
    }
    Lexer lx = { body, 0, true, NULL, NULL };
    WordState ws;
    ws_init(&ws);
    ws_open_quote(&ws);
    size_t i = 0;
    while(body[i] != '\0') {
        char c = body[i];
        if(c == '\\' && body[i + 1] == '\n') {
            i += 2;
            continue;
        }
        if(c == '\\' && (body[i + 1] == '$' || body[i + 1] == '`' || body[i + 1] == '\\')) {
            ws_char(&ws, PART_QUOTED, body[i + 1]);
            i += 2;
            continue;
        }
        LexResult r = LEX_OK;
        if(c == '$') r = lex_dollar(&lx, &i, &ws, true);
        else if(c == '`') r = unsupported(&lx, "`", "command substitution");
        else {
            ws_char(&ws, PART_QUOTED, c);
            i++;
        }
        if(r != LEX_OK) {
            ws_free(&ws);
            *error = lx.error;
            return false;
        }
    }
    buf_free(&ws.value);
    *out = ws.word;
    return true;
}
