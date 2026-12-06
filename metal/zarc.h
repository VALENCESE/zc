/* zarc.h - shared declarations for the zc compiler (v0.1)
 *
 * Pipeline:  source --lex--> tokens --parse--> AST --check--> typed AST --codegen--> C11
 */
#ifndef ZARC_H
#define ZARC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define ZARC_VERSION "0.2.0"

/* ------------------------------------------------------------------ util.c */
void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
_Noreturn void zc_die(const char *file, int line, int col, const char *fmt, ...);

/* ---------------------------------------------------------------- lexer.c */
typedef enum {
    T_EOF, T_NEWLINE, T_IDENT, T_INT, T_FLOAT, T_STRING,
    /* keywords */
    T_IF, T_ELSE, T_WHILE, T_LOOP, T_FOR, T_IN, T_RETURN, T_BREAK, T_CONTINUE,
    T_TRUE, T_FALSE, T_AND, T_OR, T_NOT, T_AS,
    /* punctuation */
    T_LPAREN, T_RPAREN, T_LBRACE, T_RBRACE, T_COMMA, T_COLON, T_COLONCOLON,
    T_ARROW, T_AT, T_BANG,
    /* operators */
    T_PLUS, T_MINUS, T_STAR, T_SLASH, T_PERCENT,
    T_EQ, T_EQEQ, T_NEQ, T_LT, T_LE, T_GT, T_GE,
    T_PLUSEQ, T_MINUSEQ, T_STAREQ, T_SLASHEQ, T_PERCENTEQ,
    T_DOTDOT, T_DOTDOTEQ
} TokKind;

typedef struct {
    TokKind kind;
    int line, col;
    size_t start, end; /* byte offsets into the source text */
    char *text;        /* identifier name, or raw (unescaped) string contents */
    int64_t ival;
    double fval;
} Token;

typedef struct {
    Token *v;
    int n;
} TokenList;

/* line0/col0 give the position of the first character (used for interpolations). */
TokenList lex(const char *src, const char *file, int line0, int col0);
const char *tok_name(TokKind k);

/* ------------------------------------------------------------------- types */
typedef enum { TY_VOID, TY_BOOL, TY_INT, TY_FLOAT, TY_STR } Ty;
const char *ty_name(Ty t);

/* --------------------------------------------------------------------- AST */
typedef struct Expr Expr;
typedef struct Stmt Stmt;
typedef struct Func Func;

typedef enum {
    E_INT, E_FLOAT, E_BOOL, E_STR, E_INTERP, E_IDENT,
    E_CALL, E_UNARY, E_BINARY, E_CAST
} ExprKind;

enum { BI_USER = 0, BI_PRINT = 1, BI_TAUT = 2 };

struct Expr {
    ExprKind kind;
    int line, col;
    Ty ty;           /* filled in by the checker */
    bool is_lit;     /* literal (or arithmetic on literals): may adapt int -> float */
    int64_t ival;
    double fval;
    bool bval;
    char *name;      /* E_IDENT, E_CALL */
    char *sval;      /* E_STR: contents with escapes resolved */
    size_t slen;
    TokKind op;      /* E_UNARY, E_BINARY */
    Expr *lhs, *rhs; /* E_UNARY and E_CAST use lhs */
    Expr **args;     /* E_CALL arguments, E_INTERP parts */
    int nargs;
    Ty cast_to;
    bool cast_unchecked;
    char *src_text;  /* E_CALL: source text of the first argument (used by taut) */
    Func *fn;        /* E_CALL: resolved user function */
    int builtin;     /* E_CALL: BI_* */
};

typedef enum {
    S_SET,      /* "x = e": declaration or assignment, resolved by the checker */
    S_DECL,     /* new variable */
    S_ASSIGN,   /* assignment to an existing mutable variable */
    S_EXPR, S_IF, S_WHILE, S_LOOP, S_FOR, S_RETURN, S_BREAK, S_CONTINUE, S_BLOCK
} StmtKind;

struct Stmt {
    StmtKind kind;
    int line, col;
    char *name;      /* variable name (decl, assign, for) */
    bool has_ty;     /* declaration carried an explicit type */
    Ty ty;
    bool is_mut;
    TokKind op;      /* S_ASSIGN: T_EQ or a compound operator */
    Expr *expr;      /* init value / value / condition / return value / range start */
    Expr *to;        /* S_FOR range end */
    bool inclusive;
    Stmt *body;      /* S_BLOCK: first statement; loops and if: the S_BLOCK */
    Stmt *els;       /* S_IF: S_BLOCK or S_IF */
    Stmt *next;
};

typedef struct {
    char *name;
    Ty ty;
    int line, col;
} Param;

struct Func {
    char *name;
    Param *params;
    int nparams;
    Ty ret;
    Stmt *body;
    int line, col;
};

typedef struct {
    Func **funcs;
    int nfuncs;
    const char *file;
} Program;

/* -------------------------------------------------------------- the stages */
Program parse(TokenList toks, const char *src, const char *file);
void check(Program *p);
void codegen(Program *p, FILE *out);

#endif
