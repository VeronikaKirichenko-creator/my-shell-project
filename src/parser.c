#include "common.h"
#include "parser.h"
#include "memory.h"
#include "word.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define DUMP_INDENT 2

typedef enum {
    LIST_TOP,
    LIST_SUBSHELL,
    LIST_GROUP
} ListKind;

typedef struct {
    Token* toks;
    int pos;
    bool at_eof;
    ParseResult result;
    char* error;
} Parser;

static Node* parse_list(Parser* p, ListKind kind);

static Token* peek(Parser* p) {
    return &p->toks[p->pos];
}

static TokenType peek_type(Parser* p) {
    return p->toks[p->pos].type;
}

static void advance(Parser* p) {
    if(p->toks[p->pos].type != T_END) p->pos++;
}

static void skip_newlines(Parser* p) {
    while(peek_type(p) == T_NEWLINE) advance(p);
}

static bool at_reserved(Parser* p, const char* w) {
    Token* t = peek(p);
    return t->type == T_WORD && !t->quoted && strcmp(t->value, w) == 0;
}

static Node* parse_fail(Parser* p, const char* fmt, ...) {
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

static Node* need_more(Parser* p) {
    if(!p->at_eof) {
        p->result = PARSE_MORE;
        return NULL;
    }
    return parse_fail(p, "syntax error: unexpected end of file");
}

static Node* unexpected(Parser* p) {
    if(peek_type(p) == T_END) return need_more(p);
    return parse_fail(p, "syntax error near unexpected token `%s'", token_text(peek(p)));
}

static Node* new_node(NodeType type) {
    Node* n = er_malloc(sizeof(Node));
    memset(n, 0, sizeof(*n));
    n->type = type;
    return n;
}

static Node* new_binary(NodeType type, Node* left, Node* right) {
    Node* n = new_node(type);
    n->left = left;
    n->right = right;
    return n;
}

static void free_redirs(Redir* r) {
    while(r) {
        Redir* next = r->next;
        word_free(&r->word);
        free(r->target);
        free(r);
        r = next;
    }
}

void free_argv(Node* node) {
    if(node->argv == NULL) return;
    for(int i = 0; node->argv[i]; i++) free(node->argv[i]);
    free(node->argv);
    node->argv = NULL;
}

void free_tree(Node* node) {
    if(node == NULL) return;
    for(int i = 0; i < node->nwords; i++) word_free(&node->words[i]);
    free(node->words);
    free_argv(node);
    free_redirs(node->redirs);
    free_tree(node->left);
    free_tree(node->right);
    free(node);
}

static bool is_redir_op(TokenType t) {
    return t == T_LESS || t == T_GREAT || t == T_DGREAT || t == T_LESSGREAT || t == T_ANDGREAT || t == T_ANDDGREAT || t == T_DLESS || t == T_TLESS || t == T_LESSAND || t == T_GREATAND;
}

static bool starts_redirection(Parser* p) {
    return peek_type(p) == T_IO_NUMBER || is_redir_op(peek_type(p));
}

static bool starts_command(TokenType t) {
    return t == T_WORD || t == T_LPAREN || t == T_IO_NUMBER || is_redir_op(t);
}

static bool parse_fd_number(const char* s, int* out) {
    if(s[0] < '0' || s[0] > '9' || s[1] != '\0') return false;
    *out = s[0] - '0';
    return true;
}

static RedirType redir_type(TokenType op) {
    switch(op) {
        case T_LESS: return R_IN;
        case T_GREAT: return R_OUT;
        case T_DGREAT: return R_APPEND;
        case T_LESSGREAT: return R_RDWR;
        case T_ANDGREAT: return R_ALL_TO_FILE;
        case T_ANDDGREAT: return R_ALL_APPEND;
        case T_DLESS: return R_HEREDOC;
        case T_TLESS: return R_HERESTR;
        case T_LESSAND: return R_DUP_IN;
        default: return R_DUP_OUT;
    }
}

static Redir* new_redir(RedirType type, int src) {
    Redir* r = er_malloc(sizeof(Redir));
    memset(r, 0, sizeof(*r));
    r->type = type;
    r->src = src;
    r->dup_target = -1;
    word_init(&r->word);
    return r;
}

static void append_redir(Redir** list, Redir* r) {
    while(*list) list = &(*list)->next;
    *list = r;
}

static bool parse_redirection(Parser* p, Redir** list) {
    int src = -1;
    if(peek_type(p) == T_IO_NUMBER) {
        src = peek(p)->value[0] - '0';
        advance(p);
    }
    TokenType op = peek_type(p);
    advance(p);

    Token* word = peek(p);
    if(word->type != T_WORD) {
        if(word->type == T_NEWLINE || word->type == T_END) {
            parse_fail(p, "syntax error near unexpected token `newline'");
        } else {
            unexpected(p);
        }
        return false;
    }

    Redir* r = new_redir(redir_type(op), src);
    if(r->type == R_DUP_IN || r->type == R_DUP_OUT) {
        if(!word_is_plain(&word->word) || !parse_fd_number(word->value, &r->dup_target)) {
            const char* what = strcmp(word->value, "-") == 0 ? "closing a file descriptor"
                                                             : "duplication to a non-numeric target";
            parse_fail(p, "unsupported construct `%s%s': %s is not supported",
                       op == T_LESSAND ? "<&" : ">&", word->raw, what);
            free(r);
            return false;
        }
    }
    r->word = word_copy(&word->word);
    r->quoted = word->quoted;
    advance(p);
    append_redir(list, r);
    return true;
}

static const char* unsupported_word(const char* w) {
    static const struct {
        const char* word;
        const char* feature;
    } table[] = {
        { "if", "compound command" },
        { "then", "compound command" },
        { "else", "compound command" },
        { "elif", "compound command" },
        { "fi", "compound command" },
        { "case", "compound command" },
        { "esac", "compound command" },
        { "for", "compound command" },
        { "select", "compound command" },
        { "while", "compound command" },
        { "until", "compound command" },
        { "do", "compound command" },
        { "done", "compound command" },
        { "function", "function definition" },
        { "[[", "conditional expression" },
        { "]]", "conditional expression" },
        { "coproc", "coprocess" },
    };
    for(size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        if(strcmp(table[i].word, w) == 0) return table[i].feature;
    }
    return NULL;
}

static bool check_command_name(Parser* p, Token* t) {
    if(t->quoted) return true;
    if(strcmp(t->value, "}") == 0 || strcmp(t->value, "!") == 0 || strcmp(t->value, "time") == 0) {
        unexpected(p);
        return false;
    }
    const char* feature = unsupported_word(t->value);
    if(feature) {
        parse_fail(p, "unsupported construct `%s': %s is not supported", t->raw, feature);
        return false;
    }
    if(t->assignment) {
        parse_fail(p, "unsupported construct `%s': variable assignment is not supported (use: set NAME value)", t->raw);
        return false;
    }
    return true;
}

static void add_word(Node* node, Token* t) {
    node->words = er_realloc(node->words, (size_t)(node->nwords + 1) * sizeof(Word));
    node->words[node->nwords++] = word_copy(&t->word);
}

static Node* parse_simple(Parser* p) {
    Node* node = new_node(NODE_CMD);
    for(;;) {
        if(starts_redirection(p)) {
            if(!parse_redirection(p, &node->redirs)) goto fail;
            continue;
        }
        Token* t = peek(p);
        if(t->type != T_WORD) break;
        if(node->nwords == 0 && !check_command_name(p, t)) goto fail;
        add_word(node, t);
        advance(p);
    }

    if(peek_type(p) == T_LPAREN) {
        if(node->nwords == 1 && node->redirs == NULL) {
            parse_fail(p, "unsupported construct `%s()': function definition is not supported", node->words[0].raw);
        } else {
            unexpected(p);
        }
        goto fail;
    }
    if(node->nwords == 0) {
        parse_fail(p, "syntax error: redirection without a command is not supported");
        goto fail;
    }
    return node;

fail:
    free_tree(node);
    return NULL;
}

static bool parse_trailing_redirs(Parser* p, Node* node) {
    while(starts_redirection(p)) {
        if(!parse_redirection(p, &node->redirs)) return false;
    }
    return true;
}

static Node* parse_subshell(Parser* p) {
    advance(p);
    skip_newlines(p);
    if(peek_type(p) == T_END) return need_more(p);
    if(peek_type(p) == T_RPAREN) return unexpected(p);

    Node* body = parse_list(p, LIST_SUBSHELL);
    if(body == NULL) return NULL;
    if(peek_type(p) != T_RPAREN) {
        free_tree(body);
        return unexpected(p);
    }
    advance(p);

    Node* node = new_node(NODE_MINISHELL);
    node->left = body;
    if(!parse_trailing_redirs(p, node)) {
        free_tree(node);
        return NULL;
    }
    return node;
}

static Node* parse_group(Parser* p) {
    advance(p);
    skip_newlines(p);
    if(peek_type(p) == T_END) return need_more(p);
    if(at_reserved(p, "}")) return unexpected(p);

    Node* body = parse_list(p, LIST_GROUP);
    if(body == NULL) return NULL;
    if(!at_reserved(p, "}")) {
        free_tree(body);
        return unexpected(p);
    }
    advance(p);

    Node* node = new_node(NODE_GROUP);
    node->left = body;
    if(!parse_trailing_redirs(p, node)) {
        free_tree(node);
        return NULL;
    }
    return node;
}

static Node* parse_command(Parser* p) {
    if(peek_type(p) == T_LPAREN) return parse_subshell(p);
    if(at_reserved(p, "{")) return parse_group(p);
    if(peek_type(p) == T_WORD || starts_redirection(p)) return parse_simple(p);
    return unexpected(p);
}

static void add_stderr_to_pipe(Node* cmd) {
    Redir* r = new_redir(R_DUP_OUT, 2);
    r->dup_target = 1;
    r->word.raw = er_strdup("1");
    append_redir(&cmd->redirs, r);
}

static Node* parse_pipeline(Parser* p) {
    bool timed = false;
    bool negated = false;
    if(at_reserved(p, "time")) {
        timed = true;
        advance(p);
    }
    if(at_reserved(p, "!")) {
        negated = true;
        advance(p);
    }

    Node* last = parse_command(p);
    Node* pipe = last;
    while(pipe && (peek_type(p) == T_PIPE || peek_type(p) == T_PIPEAND)) {
        if(peek_type(p) == T_PIPEAND) add_stderr_to_pipe(last);
        advance(p);
        skip_newlines(p);
        last = parse_command(p);
        if(last == NULL) {
            free_tree(pipe);
            return NULL;
        }
        pipe = new_binary(NODE_PIPE, pipe, last);
    }
    if(pipe == NULL) return NULL;
    if(negated) pipe = new_binary(NODE_NOT, pipe, NULL);
    if(timed) pipe = new_binary(NODE_TIME, pipe, NULL);
    return pipe;
}

static Node* parse_and_or(Parser* p) {
    Node* left = parse_pipeline(p);
    while(left && (peek_type(p) == T_AND || peek_type(p) == T_OR)) {
        NodeType type = peek_type(p) == T_AND ? NODE_AND : NODE_OR;
        advance(p);
        skip_newlines(p);
        Node* right = parse_pipeline(p);
        if(right == NULL) {
            free_tree(left);
            return NULL;
        }
        left = new_binary(type, left, right);
    }
    return left;
}

static bool at_list_end(Parser* p, ListKind kind) {
    switch(kind) {
        case LIST_SUBSHELL: return peek_type(p) == T_RPAREN;
        case LIST_GROUP: return at_reserved(p, "}");
        default: return peek_type(p) == T_NEWLINE || peek_type(p) == T_END;
    }
}

static Node* parse_list(Parser* p, ListKind kind) {
    Node* left = parse_and_or(p);
    if(left == NULL) return NULL;

    TokenType sep = peek_type(p);
    bool is_sep = sep == T_SEMI || sep == T_AMP || (kind != LIST_TOP && sep == T_NEWLINE);
    if(!is_sep) return left;

    advance(p);
    if(kind != LIST_TOP) skip_newlines(p);

    Node* right = NULL;
    if(!at_list_end(p, kind)) {
        if(!starts_command(peek_type(p))) {
            free_tree(left);
            return unexpected(p);
        }
        right = parse_list(p, kind);
        if(right == NULL) {
            free_tree(left);
            return NULL;
        }
    }

    if(sep == T_AMP) return new_binary(NODE_BG, left, right);
    if(right == NULL) return left;
    return new_binary(NODE_SEQ, left, right);
}

ParseResult parse_line(TokenList* tokens, bool at_eof, Node** out, char** error) {
    Parser p = { tokens->items, 0, at_eof, PARSE_OK, NULL };
    *out = NULL;
    *error = NULL;

    skip_newlines(&p);
    if(peek_type(&p) == T_END) return PARSE_OK;

    Node* tree = parse_list(&p, LIST_TOP);
    if(tree) {
        skip_newlines(&p);
        if(peek_type(&p) != T_END) {
            unexpected(&p);
            free_tree(tree);
            tree = NULL;
        }
    }
    if(tree == NULL) {
        *error = p.error;
        return p.result;
    }
    *out = tree;
    return PARSE_OK;
}

void fill_heredocs(Node* node, Word* bodies, int* next) {
    if(node == NULL) return;
    fill_heredocs(node->left, bodies, next);
    fill_heredocs(node->right, bodies, next);
    for(Redir* r = node->redirs; r; r = r->next) {
        if(r->type != R_HEREDOC) continue;
        word_free(&r->word);
        r->word = bodies[*next];
        word_init(&bodies[*next]);
        (*next)++;
    }
}

static const char* redir_name(RedirType t) {
    switch(t) {
        case R_IN: return "<";
        case R_OUT: return ">";
        case R_APPEND: return ">>";
        case R_RDWR: return "<>";
        case R_DUP_OUT: return ">&";
        case R_DUP_IN: return "<&";
        case R_HEREDOC: return "<<";
        case R_HERESTR: return "<<<";
        case R_ALL_TO_FILE: return "&>";
        case R_ALL_APPEND: return "&>>";
    }
    return "?";
}

static void redir_to_text(const Redir* r, Buf* out) {
    if(r->src >= 0) buf_printf(out, "%d", r->src);
    buf_add_str(out, redir_name(r->type));
    if(r->type == R_DUP_IN || r->type == R_DUP_OUT) buf_printf(out, "%d", r->dup_target);
    else if(r->type == R_HEREDOC) buf_add_str(out, " ...");
    else buf_printf(out, " %s", r->word.raw ? r->word.raw : "");
}

static void redirs_to_text(const Redir* r, Buf* out) {
    for(; r; r = r->next) {
        buf_add_char(out, ' ');
        redir_to_text(r, out);
    }
}

static const char* operator_text(NodeType type) {
    switch(type) {
        case NODE_PIPE: return " | ";
        case NODE_AND: return " && ";
        case NODE_OR: return " || ";
        default: return "; ";
    }
}

static void to_text(const Node* n, Buf* out) {
    if(n == NULL) return;
    switch(n->type) {
        case NODE_CMD:
            for(int i = 0; i < n->nwords; i++) {
                if(i > 0) buf_add_char(out, ' ');
                buf_add_str(out, n->words[i].raw);
            }
            redirs_to_text(n->redirs, out);
            break;
        case NODE_MINISHELL:
        case NODE_GROUP:
            buf_add_str(out, n->type == NODE_MINISHELL ? "( " : "{ ");
            to_text(n->left, out);
            buf_add_str(out, n->type == NODE_MINISHELL ? " )" : "; }");
            redirs_to_text(n->redirs, out);
            break;
        case NODE_NOT:
        case NODE_TIME:
            buf_add_str(out, n->type == NODE_NOT ? "! " : "time ");
            to_text(n->left, out);
            break;
        case NODE_PIPE:
        case NODE_AND:
        case NODE_OR:
        case NODE_SEQ:
            to_text(n->left, out);
            buf_add_str(out, operator_text(n->type));
            to_text(n->right, out);
            break;
        case NODE_BG:
            to_text(n->left, out);
            buf_add_str(out, " &");
            if(n->right) {
                buf_add_char(out, ' ');
                to_text(n->right, out);
            }
            break;
    }
}

char* tree_to_text(Node* node) {
    Buf out;
    buf_init(&out);
    to_text(node, &out);
    return buf_take(&out);
}

static const char* node_name(NodeType t) {
    switch(t) {
        case NODE_CMD: return "CMD";
        case NODE_PIPE: return "PIPE (|)";
        case NODE_AND: return "AND (&&)";
        case NODE_OR: return "OR (||)";
        case NODE_SEQ: return "SEQ (;)";
        case NODE_BG: return "BG (&)";
        case NODE_MINISHELL: return "SUBSHELL ( )";
        case NODE_NOT: return "NOT (!)";
        case NODE_GROUP: return "GROUP { }";
        case NODE_TIME: return "TIME";
    }
    return "?";
}

static void indent(Buf* out, int depth) {
    for(int i = 0; i < depth * DUMP_INDENT; i++) buf_add_char(out, ' ');
}

static void dump(const Node* n, Buf* out, int depth) {
    indent(out, depth);
    buf_add_str(out, node_name(n->type));
    for(int i = 0; i < n->nwords; i++) {
        buf_add_char(out, ' ');
        add_word_parts(out, &n->words[i]);
    }
    buf_add_char(out, '\n');

    for(const Redir* r = n->redirs; r; r = r->next) {
        indent(out, depth + 1);
        buf_add_str(out, "REDIR ");
        if(r->type == R_HEREDOC) {
            buf_add_str(out, "<< ");
            add_word_parts(out, &r->word);
        } else {
            redir_to_text(r, out);
        }
        buf_add_char(out, '\n');
    }
    if(n->left) dump(n->left, out, depth + 1);
    if(n->right) dump(n->right, out, depth + 1);
}

char* tree_dump(Node* node) {
    Buf out;
    buf_init(&out);
    dump(node, &out, 0);
    return buf_take(&out);
}
