// parser.c - парсер (вторая фаза): рекурсивный спуск по грамматике ТЗ.
//
//   list        = and_or { (";" | "&") [and_or] }
//   and_or      = pipeline { ("&&" | "||") pipeline }
//   pipeline    = command { "|" command }
//   command     = simple | subshell
//   subshell    = "(" list ")" { redirection }
//   simple      = { redirection } word { word | redirection }
//   redirection = [n] ("<" | ">" | ">>" | "<<" | "<<<" | "<&" | ">&") word
//               | "&>" word
//
// Каждое правило - своя функция parse_...; она возвращает узел или NULL
// (тогда причина записана в Parser: ошибка или «нужна ещё строка»).
//
// Форма дерева, которую ожидает exec.c:
//   a | b | c    ->  PIPE(PIPE(a, b), c)       уклон влево
//   a && b || c  ->  OR(AND(a, b), c)           левая ассоциативность
//   a ; b ; c    ->  SEQ(a, SEQ(b, c))
//   a & b        ->  BG(a, b);   a &  ->  BG(a, NULL)
//   ( a ; b )    ->  MINISHELL(left = SEQ(a, b))
#include "common.h"
#include "parser.h"
#include "memory.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define DUMP_INDENT 2 // отступ одного уровня в --dump-ast

typedef struct {
    Token* toks;        // лексемы (последняя - T_END)
    int pos;            // номер текущей лексемы
    bool at_eof;        // продолжения ввода не будет
    ParseResult result; // PARSE_MORE или PARSE_ERROR, если разбор не удался
    char* error;        // текст синтаксической ошибки
} Parser;

static Node* parse_list(Parser* p, bool in_subshell);

// ---------- работа с лексемами ----------

static Token* peek(Parser* p){
    return &p->toks[p->pos];
}

static TokenType peek_type(Parser* p){
    return p->toks[p->pos].type;
}

static void advance(Parser* p){
    if(p->toks[p->pos].type != T_END) p->pos++; // за T_END не уходим
}

// пропустить переводы строки (там, где грамматика разрешает перенос)
static void skip_newlines(Parser* p){
    while(peek_type(p) == T_NEWLINE) advance(p);
}

// ---------- ошибки ----------

static Node* parse_fail(Parser* p, const char* fmt, ...){
    Buf msg;
    buf_init(&msg);
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(&msg, fmt, ap);
    va_end(ap);
    p->result = PARSE_ERROR;
    p->error = buf_take(&msg);
    return NULL;
}

// строка кончилась посреди команды: ждём продолжения или, если его не будет, - ошибка
static Node* need_more(Parser* p){
    if(!p->at_eof){
        p->result = PARSE_MORE;
        return NULL;
    }
    return parse_fail(p, "syntax error: unexpected end of file");
}

// на этом месте такая лексема стоять не может
static Node* unexpected(Parser* p){
    if(peek_type(p) == T_END) return need_more(p);
    return parse_fail(p, "syntax error near unexpected token `%s'", token_text(peek(p)));
}

// ---------- узлы ----------

static Node* new_node(NodeType type){
    Node* n = er_malloc(sizeof(Node));
    memset(n, 0, sizeof(*n));
    n->type = type;
    return n;
}

static Node* new_binary(NodeType type, Node* left, Node* right){
    Node* n = new_node(type);
    n->left = left;
    n->right = right;
    return n;
}

static void free_redirs(Redir* r){
    while(r){
        Redir* next = r->next;
        free(r->target);
        free(r);
        r = next;
    }
}

void free_tree(Node* node){
    if(node == NULL) return;
    if(node->argv){
        for(int i = 0; node->argv[i]; i++) free(node->argv[i]);
        free(node->argv);
    }
    free_redirs(node->redirs);
    free_tree(node->left);
    free_tree(node->right);
    free(node);
}

// ---------- перенаправления ----------

static bool is_redir_op(TokenType t){
    return t == T_LESS || t == T_GREAT || t == T_DGREAT || t == T_DLESS
        || t == T_TLESS || t == T_LESSAND || t == T_GREATAND || t == T_ANDGREAT;
}

// с текущей лексемы начинается перенаправление?
static bool starts_redirection(Parser* p){
    return peek_type(p) == T_IO_NUMBER || is_redir_op(peek_type(p));
}

// может ли с лексемы начинаться команда
static bool starts_command(TokenType t){
    return t == T_WORD || t == T_LPAREN || t == T_IO_NUMBER || is_redir_op(t);
}

// номер дескриптора в n>&m: одна цифра
static bool parse_fd_number(const char* s, int* out){
    if(s[0] < '0' || s[0] > '9' || s[1] != '\0') return false;
    *out = s[0] - '0';
    return true;
}

// redirection = [n] оператор слово; новое перенаправление добавляется в конец списка
static bool parse_redirection(Parser* p, Redir*** tail){
    int src = -1;
    if(peek_type(p) == T_IO_NUMBER){
        src = peek(p)->value[0] - '0'; // лексер пропускает только одну цифру
        advance(p);
    }
    TokenType op = peek_type(p);
    advance(p);

    Token* word = peek(p);
    if(word->type != T_WORD){
        if(word->type == T_NEWLINE || word->type == T_END){
            parse_fail(p, "syntax error near unexpected token `newline'");
        } else {
            unexpected(p);
        }
        return false;
    }

    Redir* r = er_malloc(sizeof(Redir));
    memset(r, 0, sizeof(*r));
    r->src = src;
    r->dup_target = -1;
    switch(op){
        case T_LESS:     r->type = R_IN; break;
        case T_GREAT:    r->type = R_OUT; break;
        case T_DGREAT:   r->type = R_APPEND; break;
        case T_DLESS:    r->type = R_HEREDOC; r->quoted = word->quoted; break; // пока target - ограничитель
        case T_TLESS:    r->type = R_HERESTR; break;
        case T_ANDGREAT: r->type = R_ALL_TO_FILE; break;
        default:         r->type = (op == T_LESSAND) ? R_DUP_IN : R_DUP_OUT; break;
    }
    if(r->type == R_DUP_IN || r->type == R_DUP_OUT){
        // после <& и >& должен стоять номер дескриптора
        if(!parse_fd_number(word->value, &r->dup_target)){
            const char* what = strcmp(word->value, "-") == 0 ? "closing a file descriptor"
                                                               : "duplication to a non-numeric target";
            parse_fail(p, "unsupported construct `%s%s': %s is not supported",
                       op == T_LESSAND ? "<&" : ">&", word->raw, what);
            free(r);
            return false;
        }
    }
    r->target = er_strdup(word->value);
    advance(p);

    **tail = r;        // прицепляем в конец списка
    *tail = &r->next;
    return true;
}

// ---------- простая команда ----------

// зарезервированные слова bash: составные команды, которых в mysh нет
static const char* reserved_word(const char* w){
    static const struct {
        const char* word;
        const char* feature;
    } table[] = {
        { "if", "compound command" },     { "then", "compound command" },
        { "else", "compound command" },   { "elif", "compound command" },
        { "fi", "compound command" },     { "case", "compound command" },
        { "esac", "compound command" },   { "for", "compound command" },
        { "select", "compound command" }, { "while", "compound command" },
        { "until", "compound command" },  { "do", "compound command" },
        { "done", "compound command" },   { "function", "function definition" },
        { "{", "command grouping" },      { "}", "command grouping" },
        { "!", "pipeline negation" },     { "[[", "conditional expression" },
        { "]]", "conditional expression" }, { "time", "pipeline timing" },
        { "coproc", "coprocess" },
    };
    for(size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++){
        if(strcmp(table[i].word, w) == 0) return table[i].feature;
    }
    return NULL;
}

// simple = { redirection } word { word | redirection }
static Node* parse_simple(Parser* p){
    Node* node = new_node(NODE_CMD);
    Redir** tail = &node->redirs;
    int argc = 0;
    int cap = 4;
    node->argv = er_malloc((size_t)cap * sizeof(char*));
    node->argv[0] = NULL; // argv всегда заканчивается NULL - так дерево можно освободить в любой момент

    for(;;){
        if(starts_redirection(p)){
            if(!parse_redirection(p, &tail)) goto fail;
            continue;
        }
        Token* t = peek(p);
        if(t->type != T_WORD) break;

        if(argc == 0){ // первое слово - имя команды
            const char* feature = t->quoted ? NULL : reserved_word(t->raw);
            if(feature){
                parse_fail(p, "unsupported construct `%s': %s is not supported", t->raw, feature);
                goto fail;
            }
            if(t->assignment){
                parse_fail(p, "unsupported construct `%s': variable assignment is not supported", t->raw);
                goto fail;
            }
        }
        if(argc + 1 >= cap){
            cap *= 2;
            node->argv = er_realloc(node->argv, (size_t)cap * sizeof(char*));
        }
        node->argv[argc++] = er_strdup(t->value);
        node->argv[argc] = NULL;
        advance(p);
    }

    if(peek_type(p) == T_LPAREN){
        // имя() - так в bash объявляют функцию
        if(argc == 1 && node->redirs == NULL){
            parse_fail(p, "unsupported construct `%s()': function definition is not supported", node->argv[0]);
        } else {
            unexpected(p);
        }
        goto fail;
    }
    if(argc == 0){
        parse_fail(p, "syntax error: redirection without a command is not supported");
        goto fail;
    }
    return node;

fail:
    free_tree(node);
    return NULL;
}

// ---------- подоболочка, команда, конвейер ----------

// subshell = "(" list ")" { redirection }
static Node* parse_subshell(Parser* p){
    advance(p); // "("
    skip_newlines(p);
    if(peek_type(p) == T_END) return need_more(p);
    if(peek_type(p) == T_RPAREN) return unexpected(p); // пустые скобки ()

    Node* body = parse_list(p, true);
    if(body == NULL) return NULL;
    if(peek_type(p) != T_RPAREN){
        free_tree(body);
        return unexpected(p);
    }
    advance(p); // ")"

    Node* node = new_node(NODE_MINISHELL);
    node->left = body;
    Redir** tail = &node->redirs;
    while(starts_redirection(p)){
        if(!parse_redirection(p, &tail)){
            free_tree(node);
            return NULL;
        }
    }
    return node;
}

// command = simple | subshell
static Node* parse_command(Parser* p){
    if(peek_type(p) == T_LPAREN) return parse_subshell(p);
    if(peek_type(p) == T_WORD || starts_redirection(p)) return parse_simple(p);
    return unexpected(p);
}

// pipeline = command { "|" command } -> PIPE(PIPE(a, b), c)
static Node* parse_pipeline(Parser* p){
    Node* left = parse_command(p);
    while(left && peek_type(p) == T_PIPE){
        advance(p);
        skip_newlines(p); // после | можно перенести строку
        Node* right = parse_command(p);
        if(right == NULL){
            free_tree(left);
            return NULL;
        }
        left = new_binary(NODE_PIPE, left, right);
    }
    return left;
}

// and_or = pipeline { ("&&" | "||") pipeline } -> левая ассоциативность
static Node* parse_and_or(Parser* p){
    Node* left = parse_pipeline(p);
    while(left && (peek_type(p) == T_AND || peek_type(p) == T_OR)){
        NodeType type = peek_type(p) == T_AND ? NODE_AND : NODE_OR;
        advance(p);
        skip_newlines(p);
        Node* right = parse_pipeline(p);
        if(right == NULL){
            free_tree(left);
            return NULL;
        }
        left = new_binary(type, left, right);
    }
    return left;
}

// list = and_or { (";" | "&") [and_or] }
// в скобках перевод строки работает как ";"
static Node* parse_list(Parser* p, bool in_subshell){
    Node* left = parse_and_or(p);
    if(left == NULL) return NULL;

    TokenType sep = peek_type(p);
    bool is_sep = sep == T_SEMI || sep == T_AMP || (in_subshell && sep == T_NEWLINE);
    if(!is_sep) return left; // список закончился

    advance(p);
    if(in_subshell) skip_newlines(p);

    // что стоит после разделителя: продолжение списка или его конец?
    Node* right = NULL;
    TokenType next = peek_type(p);
    if(starts_command(next)){
        right = parse_list(p, in_subshell);
        if(right == NULL){
            free_tree(left);
            return NULL;
        }
    } else {
        bool end_ok = in_subshell ? next == T_RPAREN : (next == T_NEWLINE || next == T_END);
        if(!end_ok){ // например "a ; ; b" или "a & ;"
            free_tree(left);
            return unexpected(p);
        }
    }

    if(sep == T_AMP) return new_binary(NODE_BG, left, right);
    if(right == NULL) return left; // "a ;" - то же, что "a"
    return new_binary(NODE_SEQ, left, right);
}

ParseResult parse_line(TokenList* tokens, bool at_eof, Node** out, char** error){
    Parser p = { tokens->items, 0, at_eof, PARSE_OK, NULL };
    *out = NULL;
    *error = NULL;

    skip_newlines(&p);
    if(peek_type(&p) == T_END) return PARSE_OK; // пустая строка или только комментарий

    Node* tree = parse_list(&p, false);
    if(tree){
        skip_newlines(&p);
        if(peek_type(&p) != T_END){ // лишнее после команды, например ")"
            unexpected(&p);
            free_tree(tree);
            tree = NULL;
        }
    }
    if(tree == NULL){
        *error = p.error;
        return p.result;
    }
    *out = tree;
    return PARSE_OK;
}

// ---------- here-doc ----------

void fill_heredocs(Node* node, char** bodies, int* next){
    if(node == NULL) return;
    // порядок обхода совпадает с порядком в строке: левая часть, правая, затем
    // перенаправления (у подоболочки они записаны после скобок)
    fill_heredocs(node->left, bodies, next);
    fill_heredocs(node->right, bodies, next);
    for(Redir* r = node->redirs; r; r = r->next){
        if(r->type != R_HEREDOC) continue;
        free(r->target);            // был ограничитель
        r->target = bodies[*next];  // стал текст документа
        bodies[*next] = NULL;
        (*next)++;
    }
}

// ---------- текст дерева ----------

static void redirs_to_text(Redir* r, Buf* out){
    for(; r; r = r->next){
        buf_add_char(out, ' ');
        if(r->src >= 0) buf_printf(out, "%d", r->src);
        switch(r->type){
            case R_IN:          buf_printf(out, "< %s", r->target); break;
            case R_OUT:         buf_printf(out, "> %s", r->target); break;
            case R_APPEND:      buf_printf(out, ">> %s", r->target); break;
            case R_DUP_OUT:     buf_printf(out, ">&%d", r->dup_target); break;
            case R_DUP_IN:      buf_printf(out, "<&%d", r->dup_target); break;
            case R_HEREDOC:     buf_add_str(out, "<< ..."); break;
            case R_HERESTR:     buf_printf(out, "<<< %s", r->target); break;
            case R_ALL_TO_FILE: buf_printf(out, "&> %s", r->target); break;
        }
    }
}

static void to_text(Node* n, Buf* out){
    if(n == NULL) return;
    switch(n->type){
        case NODE_CMD:
            for(int i = 0; n->argv[i]; i++){
                if(i > 0) buf_add_char(out, ' ');
                buf_add_str(out, n->argv[i]);
            }
            redirs_to_text(n->redirs, out);
            break;
        case NODE_MINISHELL:
            buf_add_str(out, "( ");
            to_text(n->left, out);
            buf_add_str(out, " )");
            redirs_to_text(n->redirs, out);
            break;
        case NODE_PIPE:
        case NODE_AND:
        case NODE_OR:
        case NODE_SEQ:
            to_text(n->left, out);
            buf_add_str(out, n->type == NODE_PIPE ? " | " : n->type == NODE_AND ? " && "
                           : n->type == NODE_OR ? " || " : "; ");
            to_text(n->right, out);
            break;
        case NODE_BG:
            to_text(n->left, out);
            buf_add_str(out, " &");
            if(n->right){
                buf_add_char(out, ' ');
                to_text(n->right, out);
            }
            break;
    }
}

char* tree_to_text(Node* node){
    Buf out;
    buf_init(&out);
    to_text(node, &out);
    return buf_take(&out);
}

// ---------- --dump-ast ----------

static const char* node_name(NodeType t){
    switch(t){
        case NODE_CMD:       return "CMD";
        case NODE_PIPE:      return "PIPE (|)";
        case NODE_AND:       return "AND (&&)";
        case NODE_OR:        return "OR (||)";
        case NODE_SEQ:       return "SEQ (;)";
        case NODE_BG:        return "BG (&)";
        case NODE_MINISHELL: return "SUBSHELL ( )";
    }
    return "?";
}

static const char* redir_name(RedirType t){
    switch(t){
        case R_IN:          return "<";
        case R_OUT:         return ">";
        case R_APPEND:      return ">>";
        case R_DUP_OUT:     return ">&";
        case R_DUP_IN:      return "<&";
        case R_HEREDOC:     return "<<";
        case R_HERESTR:     return "<<<";
        case R_ALL_TO_FILE: return "&>";
    }
    return "?";
}

static void indent(Buf* out, int depth){
    for(int i = 0; i < depth * DUMP_INDENT; i++) buf_add_char(out, ' ');
}

static void dump(Node* n, Buf* out, int depth){
    indent(out, depth);
    buf_add_str(out, node_name(n->type));
    if(n->type == NODE_CMD){
        for(int i = 0; n->argv[i]; i++){
            buf_add_char(out, ' ');
            add_quoted(out, n->argv[i]);
        }
    }
    buf_add_char(out, '\n');

    for(Redir* r = n->redirs; r; r = r->next){
        indent(out, depth + 1);
        buf_add_str(out, "REDIR ");
        if(r->src >= 0) buf_printf(out, "%d", r->src);
        buf_add_str(out, redir_name(r->type));
        buf_add_char(out, ' ');
        if(r->type == R_DUP_IN || r->type == R_DUP_OUT) buf_printf(out, "%d", r->dup_target);
        else add_quoted(out, r->target);
        buf_add_char(out, '\n');
    }
    if(n->left) dump(n->left, out, depth + 1);
    if(n->right) dump(n->right, out, depth + 1);
}

char* tree_dump(Node* node){
    Buf out;
    buf_init(&out);
    dump(node, &out, 0);
    return buf_take(&out);
}
