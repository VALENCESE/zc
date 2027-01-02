/* lexer.c - turns source text into tokens
 *
 * Newlines end statements, except after a token that cannot end one
 * (a binary operator, a comma, an opening parenthesis, ...).
 */
#include "zarc.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *word;
    TokKind kind;
} Keyword;

static const Keyword keywords[] = {
    {"if", T_IF},       {"else", T_ELSE},     {"while", T_WHILE},
    {"loop", T_LOOP},   {"for", T_FOR},       {"in", T_IN},
    {"return", T_RETURN}, {"break", T_BREAK}, {"continue", T_CONTINUE},
    {"true", T_TRUE},   {"false", T_FALSE},   {"and", T_AND},
    {"or", T_OR},       {"not", T_NOT},       {"as", T_AS},
    {"class", T_CLASS}, {"nil", T_NIL},       {"is", T_IS},
    {"alt", T_ALT},     {"match", T_MATCH},   {"fail", T_FAIL},
    {"defer", T_DEFER}, {"grab", T_GRAB},     {"pub", T_PUB},
    {"ship", T_SHIP},   {"extern", T_EXTERN}, {"with", T_WITH},
    {"from", T_FROM},
    {NULL, T_EOF}};

const char *tok_name(TokKind k)
{
    switch (k) {
    case T_EOF: return "end of file";
    case T_NEWLINE: return "end of line";
    case T_IDENT: return "a name";
    case T_INT: return "an integer";
    case T_FLOAT: return "a float";
    case T_STRING: return "a string";
    case T_IF: return "'if'";
    case T_ELSE: return "'else'";
    case T_WHILE: return "'while'";
    case T_LOOP: return "'loop'";
    case T_FOR: return "'for'";
    case T_IN: return "'in'";
    case T_RETURN: return "'return'";
    case T_BREAK: return "'break'";
    case T_CONTINUE: return "'continue'";
    case T_TRUE: return "'true'";
    case T_FALSE: return "'false'";
    case T_AND: return "'and'";
    case T_OR: return "'or'";
    case T_NOT: return "'not'";
    case T_AS: return "'as'";
    case T_CLASS: return "'class'";
    case T_NIL: return "'nil'";
    case T_IS: return "'is'";
    case T_ALT: return "'alt'";
    case T_MATCH: return "'match'";
    case T_FAIL: return "'fail'";
    case T_DEFER: return "'defer'";
    case T_GRAB: return "'grab'";
    case T_PUB: return "'pub'";
    case T_SHIP: return "'ship'";
    case T_EXTERN: return "'extern'";
    case T_WITH: return "'with'";
    case T_FROM: return "'from'";
    case T_DOT: return "'.'";
    case T_LPAREN: return "'('";
    case T_RPAREN: return "')'";
    case T_LBRACE: return "'{'";
    case T_RBRACE: return "'}'";
    case T_LBRACK: return "'['";
    case T_RBRACK: return "']'";
    case T_COMMA: return "','";
    case T_COLON: return "':'";
    case T_COLONCOLON: return "'::'";
    case T_SEMI: return "';'";
    case T_ARROW: return "'->'";
    case T_FATARROW: return "'=>'";
    case T_AT: return "'@'";
    case T_BANG: return "'!'";
    case T_QUESTION: return "'?'";
    case T_COLON_GT: return "':>'";
    case T_TILDEGT: return "'~>'";
    case T_AMP: return "'&'";
    case T_PLUS: return "'+'";
    case T_MINUS: return "'-'";
    case T_STAR: return "'*'";
    case T_SLASH: return "'/'";
    case T_PERCENT: return "'%'";
    case T_EQ: return "'='";
    case T_EQEQ: return "'=='";
    case T_NEQ: return "'!='";
    case T_LT: return "'<'";
    case T_LE: return "'<='";
    case T_GT: return "'>'";
    case T_GE: return "'>='";
    case T_PLUSEQ: return "'+='";
    case T_MINUSEQ: return "'-='";
    case T_STAREQ: return "'*='";
    case T_SLASHEQ: return "'/='";
    case T_PERCENTEQ: return "'%='";
    case T_DOTDOT: return "'..'";
    case T_DOTDOTEQ: return "'..='";
    }
    return "?";
}

/* A newline directly after one of these tokens does not end the statement. */
static bool continues_line(TokKind k)
{
    switch (k) {
    case T_COMMA: case T_LPAREN: case T_LBRACK:
    case T_PLUS: case T_MINUS: case T_STAR: case T_SLASH: case T_PERCENT:
    case T_EQ: case T_EQEQ: case T_NEQ: case T_LT: case T_LE: case T_GT: case T_GE:
    case T_PLUSEQ: case T_MINUSEQ: case T_STAREQ: case T_SLASHEQ: case T_PERCENTEQ:
    case T_AND: case T_OR: case T_NOT: case T_AS: case T_IS:
    case T_DOTDOT: case T_DOTDOTEQ: case T_ARROW: case T_FATARROW: case T_DOT:
    case T_COLON_GT: case T_TILDEGT: case T_AMP:
        return true;
    default:
        return false;
    }
}

typedef struct {
    Token *v;
    int n, cap;
} TokVec;

static Token *push(TokVec *tv, TokKind kind, int line, int col, size_t start, size_t end)
{
    if (tv->n == tv->cap) {
        tv->cap = tv->cap ? tv->cap * 2 : 64;
        tv->v = xrealloc(tv->v, (size_t)tv->cap * sizeof(Token));
    }
    Token *t = &tv->v[tv->n++];
    memset(t, 0, sizeof *t);
    t->kind = kind;
    t->line = line;
    t->col = col;
    t->start = start;
    t->end = end;
    return t;
}

TokenList lex(const char *src, const char *file, int line0, int col0)
{
    size_t n = strlen(src), i = 0, line_start = 0;
    int line = line0;
    TokVec tv = {0};

#define COL(pos) (((line == line0) ? col0 - 1 : 0) + (int)((pos) - line_start) + 1)

    if (line0 == 1 && col0 == 1 && n >= 2 && src[0] == '#' && src[1] == '!') /* shebang */
        while (i < n && src[i] != '\n') i++;

    while (i < n) {
        char c = src[i];
        char c1 = i + 1 < n ? src[i + 1] : '\0';
        char c2 = i + 2 < n ? src[i + 2] : '\0';

        if (c == ' ' || c == '\t' || c == '\r') {
            i++;
            continue;
        }
        if (c == '\n') {
            size_t j = i + 1;
            while (j < n && (src[j] == ' ' || src[j] == '\t' || src[j] == '\r' || src[j] == '\n')) j++;
            bool next_is_dot = j + 1 < n && src[j] == '.' && src[j + 1] != '.';
            if (tv.n > 0 && tv.v[tv.n - 1].kind != T_NEWLINE &&
                !continues_line(tv.v[tv.n - 1].kind) && !next_is_dot)
                push(&tv, T_NEWLINE, line, COL(i), i, i + 1);
            i++;
            line++;
            line_start = i;
            continue;
        }
        if (c == '-' && c1 == '-') { /* comment */
            while (i < n && src[i] != '\n') i++;
            continue;
        }

        int col = COL(i);

        if (c == ':' && c1 == '>') { push(&tv, T_COLON_GT, line, col, i, i+2); i+=2; continue; }
        if (c == '~' && c1 == '>') { push(&tv, T_TILDEGT, line, col, i, i+2); i+=2; continue; }
        if (c == '=' && c1 == '>') { push(&tv, T_FATARROW, line, col, i, i+2); i+=2; continue; }

        /* identifiers and keywords */
        if (isalpha((unsigned char)c) || c == '_') {
            size_t s = i;
            while (i < n && (isalnum((unsigned char)src[i]) || src[i] == '_')) i++;
            char *word = xstrndup(src + s, i - s);
            TokKind k = T_IDENT;
            for (const Keyword *kw = keywords; kw->word; kw++)
                if (!strcmp(kw->word, word)) { k = kw->kind; break; }
            Token *t = push(&tv, k, line, col, s, i);
            t->text = word;
            continue;
        }

        /* numbers */
        if (isdigit((unsigned char)c)) {
            size_t s = i;
            bool is_float = false;
            char buf[128];
            size_t bl = 0;
            if (c == '0' && (c1 == 'x' || c1 == 'X')) {
                i += 2;
                while (i < n && (isxdigit((unsigned char)src[i]) || src[i] == '_')) {
                    if (src[i] != '_' && bl < sizeof buf - 1) buf[bl++] = src[i];
                    i++;
                }
                buf[bl] = '\0';
                if (bl == 0) zc_die(file, line, col, "hex literal has no digits");
                errno = 0;
                unsigned long long v = strtoull(buf, NULL, 16);
                if (errno == ERANGE || v > (unsigned long long)INT64_MAX)
                    zc_die(file, line, col, "integer literal is too large");
                Token *t = push(&tv, T_INT, line, col, s, i);
                t->ival = (int64_t)v;
                continue;
            }
            while (i < n && (isdigit((unsigned char)src[i]) || src[i] == '_')) {
                if (src[i] != '_' && bl < sizeof buf - 1) buf[bl++] = src[i];
                i++;
            }
            if (i < n && src[i] == '.' && i + 1 < n && isdigit((unsigned char)src[i + 1])) {
                is_float = true;
                buf[bl++] = src[i++];
                while (i < n && (isdigit((unsigned char)src[i]) || src[i] == '_')) {
                    if (src[i] != '_' && bl < sizeof buf - 1) buf[bl++] = src[i];
                    i++;
                }
            }
            if (i < n && (src[i] == 'e' || src[i] == 'E')) {
                size_t j = i + 1;
                if (j < n && (src[j] == '+' || src[j] == '-')) j++;
                if (j < n && isdigit((unsigned char)src[j])) {
                    is_float = true;
                    while (i < j && bl < sizeof buf - 1) buf[bl++] = src[i++];
                    while (i < n && isdigit((unsigned char)src[i]) && bl < sizeof buf - 1)
                        buf[bl++] = src[i++];
                }
            }
            buf[bl] = '\0';
            if (is_float) {
                Token *t = push(&tv, T_FLOAT, line, col, s, i);
                t->fval = strtod(buf, NULL);
            } else {
                errno = 0;
                unsigned long long v = strtoull(buf, NULL, 10);
                if (errno == ERANGE || v > (unsigned long long)INT64_MAX)
                    zc_die(file, line, col, "integer literal is too large");
                Token *t = push(&tv, T_INT, line, col, s, i);
                t->ival = (int64_t)v;
            }
            continue;
        }

        /* strings (kept raw: escapes and {interpolations} are handled by the parser) */
        if (c == '"') {
            size_t s = ++i;
            while (i < n && src[i] != '"') {
                if (src[i] == '\n') zc_die(file, line, col, "unterminated string");
                i += (src[i] == '\\' && i + 1 < n) ? 2 : 1;
            }
            if (i >= n) zc_die(file, line, col, "unterminated string");
            Token *t = push(&tv, T_STRING, line, col, s - 1, i + 1);
            t->text = xstrndup(src + s, i - s);
            i++;
            continue;
        }

        /* symbols */
        TokKind k = T_EOF;
        int len = 1;
        switch (c) {
        case '(': k = T_LPAREN; break;
        case ')': k = T_RPAREN; break;
        case '{': k = T_LBRACE; break;
        case '}': k = T_RBRACE; break;
        case '[': k = T_LBRACK; break;
        case ']': k = T_RBRACK; break;
        case ',': k = T_COMMA; break;
        case ';': k = T_SEMI; break;
        case '@': k = T_AT; break;
        case '?': k = T_QUESTION; break;
        case '&': k = T_AMP; break;
        case ':':
            if (c1 == ':') { k = T_COLONCOLON; len = 2; }
            else if (c1 == '>') { k = T_COLON_GT; len = 2; }
            else k = T_COLON;
            break;
        case '~':
            if (c1 == '>') { k = T_TILDEGT; len = 2; }
            else zc_die(file, line, col, "unexpected character '~'");
            break;
        case '-':
            if (c1 == '>') { k = T_ARROW; len = 2; }
            else if (c1 == '=') { k = T_MINUSEQ; len = 2; }
            else k = T_MINUS;
            break;
        case '+': if (c1 == '=') { k = T_PLUSEQ; len = 2; } else k = T_PLUS; break;
        case '*': if (c1 == '=') { k = T_STAREQ; len = 2; } else k = T_STAR; break;
        case '/': if (c1 == '=') { k = T_SLASHEQ; len = 2; } else k = T_SLASH; break;
        case '%': if (c1 == '=') { k = T_PERCENTEQ; len = 2; } else k = T_PERCENT; break;
        case '=':
            if (c1 == '=') { k = T_EQEQ; len = 2; }
            else if (c1 == '>') { k = T_FATARROW; len = 2; }
            else { k = T_EQ; }
            break;
        case '!': if (c1 == '=') { k = T_NEQ; len = 2; } else k = T_BANG; break;
        case '<': if (c1 == '=') { k = T_LE; len = 2; } else k = T_LT; break;
        case '>': if (c1 == '=') { k = T_GE; len = 2; } else k = T_GT; break;
        case '.':
            if (c1 == '.' && c2 == '=') { k = T_DOTDOTEQ; len = 3; }
            else if (c1 == '.') { k = T_DOTDOT; len = 2; }
            else k = T_DOT;
            break;
        default:
            zc_die(file, line, col, "unexpected character '%c' (not supported yet in zc %s)",
                   c, ZARC_VERSION);
        }
        push(&tv, k, line, col, i, i + (size_t)len);
        i += (size_t)len;
    }

    if (tv.n > 0 && tv.v[tv.n - 1].kind != T_NEWLINE && !continues_line(tv.v[tv.n - 1].kind))
        push(&tv, T_NEWLINE, line, COL(i), i, i);
    push(&tv, T_EOF, line, COL(i), n, n);

#undef COL
    return (TokenList){tv.v, tv.n};
}
