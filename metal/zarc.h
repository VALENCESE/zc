/* zarc.h - shared declarations for the zc compiler
 *
 * Pipeline:  source --lex--> tokens --parse--> AST --check--> typed AST --codegen--> C11
 */
#ifndef ZARC_H
#define ZARC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define ZARC_VERSION "0.4.0"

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
    T_TRUE, T_FALSE, T_AND, T_OR, T_NOT, T_AS, T_CLASS,
    T_NIL, T_IS, T_ALT, T_MATCH, T_FAIL, T_DEFER, T_GRAB, T_PUB, T_SHIP, T_EXTERN, T_WITH, T_FROM,
    /* punctuation */
    T_LPAREN, T_RPAREN, T_LBRACE, T_RBRACE, T_LBRACK, T_RBRACK,
    T_COMMA, T_COLON, T_COLONCOLON, T_SEMI,
    T_ARROW, T_FATARROW, T_AT, T_BANG, T_QUESTION, T_COLON_GT, T_TILDEGT, T_AMP,
    /* operators */
    T_PLUS, T_MINUS, T_STAR, T_SLASH, T_PERCENT,
    T_EQ, T_EQEQ, T_NEQ, T_LT, T_LE, T_GT, T_GE,
    T_PLUSEQ, T_MINUSEQ, T_STAREQ, T_SLASHEQ, T_PERCENTEQ,
    T_DOTDOT, T_DOTDOTEQ, T_DOT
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
typedef enum { K_VOID, K_BOOL, K_INT, K_FLOAT, K_STR, K_CLASS, K_OPT, K_PTR, K_CCHAR } TypeKind;

typedef struct Class Class;

typedef struct Type {
    TypeKind kind;
    const char *name;
    Class *cls;    /* K_CLASS: set once the class is defined */
    const struct Type *inner; /* K_OPT/K_PTR element type */
    int line, col; /* K_CLASS: where the name first appeared (for "unknown type") */
} Type;

/* A type is a pointer to one shared Type object, so types compare with ==. */
typedef const Type *Ty;

extern const Type ty_void_obj, ty_bool_obj, ty_int_obj, ty_float_obj, ty_str_obj, ty_cchar_obj;
#define TY_VOID (&ty_void_obj)
#define TY_BOOL (&ty_bool_obj)
#define TY_INT (&ty_int_obj)
#define TY_FLOAT (&ty_float_obj)
#define TY_STR (&ty_str_obj)
#define TY_CCHAR (&ty_cchar_obj)

const char *ty_name(Ty t);
Ty class_type_get(const char *name, int line, int col); /* finds or creates a class type */
bool class_define(Class *c);                            /* false if the name is taken */
int class_type_count(void);
Ty class_type_at(int i);
Ty opt_type(Ty inner);
Ty ptr_type(Ty inner);
int is_numeric(Ty t);

/* --------------------------------------------------------------------- AST */
typedef struct Expr Expr;
typedef struct Stmt Stmt;
typedef struct Func Func;

typedef enum {
    E_INT, E_FLOAT, E_BOOL, E_STR, E_NIL, E_INTERP, E_IDENT,
    E_CALL, E_UNARY, E_BINARY, E_CAST, E_FIELD,
    E_INDEX, E_ARRAY, E_ADDR, E_DEREF
} ExprKind;

enum { BI_USER = 0, BI_PRINT = 1, BI_TAUT = 2, BI_CTOR = 3 };

struct Expr {
    ExprKind kind;
    int line, col;
    Ty ty;           /* filled in by the checker */
    bool is_lit;     /* literal (or arithmetic on literals): may adapt int -> float */
    int64_t ival;
    double fval;
    bool bval;
    char *name;      /* E_IDENT, E_CALL (function, method or class), E_FIELD (field name) */
    char *sval;      /* E_STR: contents with escapes resolved */
    size_t slen;
    TokKind op;      /* E_UNARY, E_BINARY */
    Expr *lhs, *rhs; /* E_UNARY, E_CAST and E_FIELD use lhs */
    Expr **args;     /* E_CALL arguments, E_INTERP parts */
    char **argnames; /* E_CALL: argument names (NULL entries for plain arguments) */
    int nargs;
    Expr *recv;      /* E_CALL: the receiver of a method call, as in recv.name(...) */
    Ty cast_to;
    bool cast_unchecked;
    char *src_text;  /* E_CALL: source text of the first argument (used by taut) */
    Func *fn;        /* E_CALL: resolved function or method */
    Class *cls;      /* E_CALL: the class being constructed (BI_CTOR) */
    int builtin;     /* E_CALL: BI_* */
    Expr *index;     /* E_INDEX */
    bool is_method;  /* call resolved as method */
};

typedef enum {
    S_SET,      /* "x = e": declaration or assignment, resolved by the checker */
    S_DECL,     /* new variable */
    S_ASSIGN,   /* assignment to an existing mutable variable or to a field */
    S_EXPR, S_IF, S_WHILE, S_LOOP, S_FOR, S_RETURN, S_BREAK, S_CONTINUE, S_BLOCK,
    S_DEFER, S_FAIL
} StmtKind;

struct Stmt {
    StmtKind kind;
    int line, col;
    char *name;      /* variable name (decl, assign, for) */
    Expr *target;    /* S_ASSIGN to a field: the place being assigned, like p.hp */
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
    char *c_name;    /* extern/c-abi name override */
    Param *params;   /* for a method, does not include self */
    int nparams;
    Ty ret;
    Stmt *body;
    int line, col;
    Class *owner;    /* non-NULL for a method */
    bool self_mut;   /* method declared with @self */
    bool is_extern;
    bool is_pub;
    char *ns;        /* C grab namespace */
};

typedef struct {
    char *name;
    Ty ty;
    Expr *def;       /* default value, or NULL */
    int line, col;
} Field;

struct Class {
    char *name;
    Type *type;
    Field *fields;
    int nfields;
    Func **methods;
    int nmethods;
    int line, col;
    int mark;        /* used while ordering classes */
};

typedef struct {
    Func **funcs;
    int nfuncs;
    Class **classes;
    int nclasses;
    const char *file;
    char **links; int nlinks; /* -l names / link hints */
    char **includes; int nincludes;
    char **c_sources; int ncsources;
    char **cheaders; int ncheaders;
} Program;

/* -------------------------------------------------------------- the stages */
Program parse(TokenList toks, const char *src, const char *file);
void check(Program *p);
void codegen(Program *p, FILE *out);

#endif
