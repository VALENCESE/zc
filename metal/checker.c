/* checker.c - name resolution, type checking, immutability checking
 *
 * Rules enforced here:
 *   - variables are immutable unless declared with '@'
 *   - "x = e" assigns if x already exists, otherwise declares an immutable x
 *   - no implicit conversions; integer literals may adapt to float
 *   - the last expression of a non-void function is its return value
 *   - a class is built with named fields, and changing a field (or calling an @self method)
 *     needs a mutable variable
 */
#include "zarc.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

const Type ty_void_obj = {K_VOID, "void", NULL, NULL, 0, 0};
const Type ty_bool_obj = {K_BOOL, "bool", NULL, NULL, 0, 0};
const Type ty_int_obj = {K_INT, "int", NULL, NULL, 0, 0};
const Type ty_float_obj = {K_FLOAT, "float", NULL, NULL, 0, 0};
const Type ty_str_obj = {K_STR, "str", NULL, NULL, 0, 0};
const Type ty_cchar_obj = {K_CCHAR, "c_char", NULL, NULL, 0, 0};

typedef struct {
    const char *name;
    Ty ty;
    bool is_mut;
} Sym;

static const char *g_file;
static Program *g_prog;
static Func *g_fn;
static int g_loop;

static Sym *syms;
static int nsyms, capsyms;
static int *marks;
static int nmarks, capmarks;

static _Noreturn void err(int line, int col, const char *fmt, ...)
{
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    zc_die(g_file, line, col, "%s", msg);
}

const char *ty_name(Ty t)
{
    static char bufs[8][128];
    static int bi;
    if (!t) return "?";
    if (t->kind == K_OPT) {
        char *b = bufs[bi++ & 7];
        snprintf(b, 128, "?%s", ty_name(t->inner));
        return b;
    }
    if (t->kind == K_PTR) {
        char *b = bufs[bi++ & 7];
        snprintf(b, 128, "*%s", ty_name(t->inner));
        return b;
    }
    return t->name;
}

int is_numeric(Ty t) { return t == TY_INT || t == TY_FLOAT; }

/* ----------------------------------------------------- class type registry */

static Type **types;
static int ntypes, captypes;

Ty opt_type(Ty inner)
{
    /* linear scan is fine for now */
    for (int i = 0; i < ntypes; i++)
        if (types[i]->kind == K_OPT && types[i]->inner == inner) return types[i];
    Type *t = xmalloc(sizeof *t);
    memset(t,0,sizeof *t);
    t->kind = K_OPT; t->inner = inner; t->name = ty_name((Ty)t); /* placeholder */
    /* fix name */
    static char bufs[256][128]; static int bi;
    char *b = bufs[bi++ & 255];
    snprintf(b,128,"?%s", ty_name(inner));
    t->name = b;
    if (ntypes == captypes) { captypes = captypes?captypes*2:16; types = xrealloc(types,(size_t)captypes*sizeof(Type*)); }
    types[ntypes++] = t;
    return t;
}

Ty ptr_type(Ty inner)
{
    for (int i = 0; i < ntypes; i++)
        if (types[i]->kind == K_PTR && types[i]->inner == inner) return types[i];
    Type *t = xmalloc(sizeof *t);
    memset(t,0,sizeof *t);
    t->kind = K_PTR; t->inner = inner;
    static char bufs[256][128]; static int bi;
    char *b = bufs[bi++ & 255];
    snprintf(b,128,"*%s", ty_name(inner));
    t->name = b;
    if (ntypes == captypes) { captypes = captypes?captypes*2:16; types = xrealloc(types,(size_t)captypes*sizeof(Type*)); }
    types[ntypes++] = t;
    return t;
}

Ty class_type_get(const char *name, int line, int col)
{
    for (int i = 0; i < ntypes; i++)
        if (!strcmp(types[i]->name, name)) return types[i];
    Type *t = xmalloc(sizeof *t);
    *t = (Type){K_CLASS, xstrdup(name), NULL, NULL, line, col};
    if (ntypes == captypes) {
        captypes = captypes ? captypes * 2 : 16;
        types = xrealloc(types, (size_t)captypes * sizeof(Type *));
    }
    types[ntypes++] = t;
    return t;
}

bool class_define(Class *c)
{
    Type *t = (Type *)class_type_get(c->name, c->line, c->col);
    if (t->cls) return false;
    t->cls = c;
    c->type = t;
    return true;
}

int class_type_count(void) { return ntypes; }
Ty class_type_at(int i) { return types[i]; }

/* ------------------------------------------------------------ scopes */

static void push_scope(void)
{
    if (nmarks == capmarks) {
        capmarks = capmarks ? capmarks * 2 : 16;
        marks = xrealloc(marks, (size_t)capmarks * sizeof(int));
    }
    marks[nmarks++] = nsyms;
}

static void pop_scope(void) { nsyms = marks[--nmarks]; }

static Sym *lookup(const char *name)
{
    for (int i = nsyms - 1; i >= 0; i--)
        if (!strcmp(syms[i].name, name)) return &syms[i];
    return NULL;
}

static void declare(const char *name, Ty ty, bool is_mut)
{
    if (nsyms == capsyms) {
        capsyms = capsyms ? capsyms * 2 : 32;
        syms = xrealloc(syms, (size_t)capsyms * sizeof(Sym));
    }
    syms[nsyms++] = (Sym){name, ty, is_mut};
}

static bool is_builtin_name(const char *n) { return !strcmp(n, "print") || !strcmp(n, "taut"); }

static bool is_reserved_var(const char *n) { return is_builtin_name(n) || !strcmp(n, "self"); }

static void reject_reserved(const char *name, int line, int col)
{
    if (is_reserved_var(name))
        err(line, col, "'%s' is reserved and cannot be used as a variable name", name);
}

static Func *find_func(const char *name)
{
    for (int i = 0; i < g_prog->nfuncs; i++)
        if (!strcmp(g_prog->funcs[i]->name, name)) return g_prog->funcs[i];
    return NULL;
}

static Class *find_class(const char *name)
{
    for (int i = 0; i < g_prog->nclasses; i++)
        if (!strcmp(g_prog->classes[i]->name, name)) return g_prog->classes[i];
    return NULL;
}

static Func *find_method(Class *c, const char *name)
{
    for (int i = 0; i < c->nmethods; i++)
        if (!strcmp(c->methods[i]->name, name)) return c->methods[i];
    return NULL;
}

static int find_field(Class *c, const char *name)
{
    for (int i = 0; i < c->nfields; i++)
        if (!strcmp(c->fields[i].name, name)) return i;
    return -1;
}

/* ------------------------------------------------------ literal typing */

static bool is_arith(TokKind k)
{
    return k == T_PLUS || k == T_MINUS || k == T_STAR || k == T_SLASH || k == T_PERCENT;
}

/* Re-type a literal expression tree (an int literal adapting to float). */
static void retype(Expr *e, Ty t)
{
    e->ty = t;
    if (e->kind == E_UNARY) retype(e->lhs, t);
    else if (e->kind == E_BINARY && is_arith(e->op)) {
        retype(e->lhs, t);
        retype(e->rhs, t);
    }
}

static void coerce(Expr *e, Ty want)
{
    if (e->ty == want) return;
    if (e->kind == E_NIL && (want->kind == K_OPT || want->kind == K_PTR || want->kind == K_STR || want->kind == K_CLASS)) {
        e->ty = want; return;
    }
    if (want->kind == K_OPT && e->ty == want->inner) return; /* wrap T into ?T (runtime same for ptrs for now) */
    if (want->kind == K_OPT && e->kind != E_NIL && e->ty && e->ty->kind != K_OPT) {
        /* allow coercing inner */
        if (e->is_lit && e->ty == TY_INT && want->inner == TY_FLOAT) { retype(e, TY_FLOAT); e->ty = want; return; }
        if (e->ty == want->inner) { e->ty = want; return; }
    }
    if (e->is_lit && e->ty == TY_INT && want == TY_FLOAT) {
        retype(e, TY_FLOAT);
        return;
    }
    if (e->ty == TY_INT && want == TY_FLOAT)
        err(e->line, e->col, "expected float, found int; convert it with 'as float'");
    if (e->ty == TY_FLOAT && want == TY_INT)
        err(e->line, e->col, "expected int, found float; use 'as! int' to truncate");
    if (e->ty->kind == K_PTR && want->kind == K_PTR) return; /* loose ptr compat for C interop for now */
    if (want->kind == K_PTR && e->kind == E_NIL) { e->ty = want; return; }
    err(e->line, e->col, "type mismatch: expected %s, found %s", ty_name(want), ty_name(e->ty));
}

/* Find the common type of two operands. */
static Ty unify(Expr *l, Expr *r, const char *op)
{
    if (l->ty == r->ty) return l->ty;
    if (l->kind == E_NIL && (r->ty->kind==K_PTR||r->ty->kind==K_OPT||r->ty->kind==K_STR||r->ty->kind==K_CLASS)) { l->ty=r->ty; return r->ty; }
    if (r->kind == E_NIL && (l->ty->kind==K_PTR||l->ty->kind==K_OPT||l->ty->kind==K_STR||l->ty->kind==K_CLASS)) { r->ty=l->ty; return l->ty; }
    if (l->is_lit && l->ty == TY_INT && r->ty == TY_FLOAT) {
        retype(l, TY_FLOAT);
        return TY_FLOAT;
    }
    if (r->is_lit && r->ty == TY_INT && l->ty == TY_FLOAT) {
        retype(r, TY_FLOAT);
        return TY_FLOAT;
    }
    if (is_numeric(l->ty) && is_numeric(r->ty))
        err(l->line, l->col,
            "cannot mix int and float in '%s'; convert one side with 'as' (for example 'n as float')",
            op);
    if (l->ty->kind==K_PTR && r->ty->kind==K_PTR) return l->ty;
    err(l->line, l->col, "cannot use '%s' between %s and %s", op, ty_name(l->ty), ty_name(r->ty));
}

/* ---------------------------------------------------------- expressions */

static void check_expr(Expr *e);

static void check_value(Expr *e)
{
    check_expr(e);
    if (e->ty == TY_VOID) err(e->line, e->col, "this expression has no value (it returns void)");
}

static void require_printable(Expr *e)
{
    if (e->ty->kind == K_CLASS)
        err(e->line, e->col, "cannot print a %s value yet; print its fields instead",
            ty_name(e->ty));
}

static void reject_named(Expr *e)
{
    for (int i = 0; i < e->nargs; i++)
        if (e->argnames && e->argnames[i])
            err(e->args[i]->line, e->args[i]->col,
                "'name: value' arguments are only for creating a class, like Player(name: \"Zed\")");
}

/* The variable at the root of a place like "a.b.c", which must be mutable to change it. */
static void require_mutable(Expr *e, const char *what)
{
    Expr *root = e;
    while (root->kind == E_FIELD) root = root->lhs;
    if (root->kind != E_IDENT)
        err(e->line, e->col, "cannot %s: it is a temporary value, not a variable", what);
    Sym *s = lookup(root->name);
    if (!s) err(root->line, root->col, "undefined variable '%s'", root->name);
    if (!s->is_mut) {
        if (!strcmp(root->name, "self"))
            err(e->line, e->col,
                "cannot %s: 'self' is read-only in this method (declare the method with '@self')",
                what);
        err(e->line, e->col, "cannot %s: '%s' is immutable (declare it mutable with '%s = @value')",
            what, root->name, root->name);
    }
}

static void check_ctor(Expr *e, Class *c)
{
    bool *given = xmalloc((size_t)c->nfields * sizeof(bool));
    memset(given, 0, (size_t)c->nfields * sizeof(bool));
    for (int i = 0; i < e->nargs; i++) {
        if (!e->argnames || !e->argnames[i])
            err(e->args[i]->line, e->args[i]->col,
                "write the field name for each value when creating a %s, like %s(%s: ...)", c->name,
                c->name, c->nfields ? c->fields[0].name : "field");
        int idx = find_field(c, e->argnames[i]);
        if (idx < 0)
            err(e->args[i]->line, e->args[i]->col, "class '%s' has no field '%s'", c->name,
                e->argnames[i]);
        if (given[idx])
            err(e->args[i]->line, e->args[i]->col, "field '%s' is given twice", e->argnames[i]);
        given[idx] = true;
        check_value(e->args[i]);
        coerce(e->args[i], c->fields[idx].ty);
    }
    for (int i = 0; i < c->nfields; i++)
        if (!given[i] && !c->fields[i].def)
            err(e->line, e->col, "missing field '%s' when creating a %s", c->fields[i].name, c->name);
    free(given);
    e->cls = c;
    e->builtin = BI_CTOR;
    e->ty = c->type;
}

static Func *find_func_ns(const char *ns, const char *name)
{
    char buf[256]; snprintf(buf,sizeof buf,"%s.%s", ns, name);
    Func *f = find_func(buf);
    if (f) return f;
    /* also allow plain name for selective grabs */
    return find_func(name);
}

static void check_method_call(Expr *e)
{
    /* namespace call: ns.func(...) where ns is not a variable */
    if (e->recv->kind == E_IDENT) {
        Sym *sv = lookup(e->recv->name);
        if (!sv) {
            Func *f = find_func_ns(e->recv->name, e->name);
            if (f) {
                e->recv = NULL; /* turn into plain call */
                e->name = xstrdup(f->name);
                e->fn = f; e->builtin = BI_USER;
                reject_named(e);
                if (e->nargs != f->nparams)
                    err(e->line, e->col, "'%s' takes %d argument%s, but %d given", f->name,
                        f->nparams, f->nparams==1?"":"s", e->nargs);
                for (int i=0;i<e->nargs;i++){ check_value(e->args[i]); coerce(e->args[i], f->params[i].ty); }
                e->ty = f->ret;
                return;
            }
        }
    }
    check_value(e->recv);
    Ty rt = e->recv->ty;
    if (rt->kind != K_CLASS)
        err(e->line, e->col, "'%s' is not a method: a %s value has no methods", e->name,
            ty_name(rt));
    Class *c = rt->cls;
    Func *m = find_method(c, e->name);
    if (!m) {
        if (find_field(c, e->name) >= 0)
            err(e->line, e->col, "'%s' is a field of %s, not a method", e->name, c->name);
        err(e->line, e->col, "class '%s' has no method '%s'", c->name, e->name);
    }
    reject_named(e);
    if (e->nargs != m->nparams)
        err(e->line, e->col, "'%s.%s' takes %d argument%s, but %d given", c->name, m->name,
            m->nparams, m->nparams == 1 ? "" : "s", e->nargs);
    for (int i = 0; i < e->nargs; i++) {
        check_value(e->args[i]);
        coerce(e->args[i], m->params[i].ty);
    }
    if (m->self_mut) require_mutable(e->recv, "call a method that changes the object");
    e->fn = m;
    e->builtin = BI_USER;
    e->ty = m->ret;
}

static void check_call(Expr *e)
{
    if (e->recv) {
        check_method_call(e);
        return;
    }
    if (!strcmp(e->name, "print")) {
        reject_named(e);
        e->builtin = BI_PRINT;
        for (int i = 0; i < e->nargs; i++) {
            check_value(e->args[i]);
            require_printable(e->args[i]);
        }
        e->ty = TY_VOID;
        return;
    }
    if (!strcmp(e->name, "taut")) {
        reject_named(e);
        e->builtin = BI_TAUT;
        if (e->nargs < 1 || e->nargs > 2)
            err(e->line, e->col, "taut takes a condition and an optional message");
        check_value(e->args[0]);
        if (e->args[0]->ty != TY_BOOL)
            err(e->args[0]->line, e->args[0]->col,
                "taut needs a bool condition, found %s", ty_name(e->args[0]->ty));
        if (e->nargs == 2) {
            check_value(e->args[1]);
            if (e->args[1]->ty != TY_STR)
                err(e->args[1]->line, e->args[1]->col,
                    "the taut message must be a str, found %s", ty_name(e->args[1]->ty));
        }
        e->ty = TY_BOOL;
        return;
    }
    Class *c = find_class(e->name);
    if (c) {
        check_ctor(e, c);
        return;
    }
    Func *f = find_func(e->name);
    if (!f) err(e->line, e->col, "undefined function '%s'", e->name);
    reject_named(e);
    if (e->nargs != f->nparams)
        err(e->line, e->col, "'%s' takes %d argument%s, but %d given", f->name, f->nparams,
            f->nparams == 1 ? "" : "s", e->nargs);
    for (int i = 0; i < e->nargs; i++) {
        check_value(e->args[i]);
        coerce(e->args[i], f->params[i].ty);
    }
    e->fn = f;
    e->builtin = BI_USER;
    e->ty = f->ret;
}

static void check_binary(Expr *e)
{
    TokKind op = e->op;
    const char *name = tok_name(op);
    char opstr[16];
    snprintf(opstr, sizeof opstr, "%.*s", (int)strlen(name) - 2, name + 1);
    check_value(e->lhs);
    check_value(e->rhs);

    if (op == T_AND || op == T_OR) {
        if (e->lhs->ty != TY_BOOL || e->rhs->ty != TY_BOOL)
            err(e->line, e->col, "'%s' needs bool operands, found %s and %s", opstr,
                ty_name(e->lhs->ty), ty_name(e->rhs->ty));
        e->ty = TY_BOOL;
        return;
    }

    Ty t = unify(e->lhs, e->rhs, opstr);
    if (t->kind == K_CLASS)
        err(e->line, e->col, "cannot use '%s' on %s values yet; compare their fields instead",
            opstr, ty_name(t));
    if (is_arith(op)) {
        if (t == TY_STR && op == T_PLUS)
            err(e->line, e->col,
                "'+' cannot join strings (that would allocate); use interpolation: \"{a}{b}\"");
        if (t != TY_INT && t != TY_FLOAT)
            err(e->line, e->col, "'%s' needs numbers, found %s", opstr, ty_name(t));
        if (op == T_PERCENT && t != TY_INT)
            err(e->line, e->col, "'%%' needs int operands, found %s", ty_name(t));
        e->ty = t;
        e->is_lit = e->lhs->is_lit && e->rhs->is_lit;
        return;
    }
    if (op == T_EQEQ || op == T_NEQ || op == T_IS) {
        if (t == TY_VOID && op != T_IS) err(e->line, e->col, "cannot compare void values");
        e->ty = TY_BOOL;
        return;
    }
    /* < <= > >= */
    if (t != TY_INT && t != TY_FLOAT)
        err(e->line, e->col, "'%s' needs numbers, found %s", opstr, ty_name(t));
    e->ty = TY_BOOL;
}

static void check_expr(Expr *e)
{
    switch (e->kind) {
    case E_INT:
        e->ty = TY_INT;
        e->is_lit = true;
        break;
    case E_FLOAT:
        e->ty = TY_FLOAT;
        e->is_lit = true;
        break;
    case E_BOOL:
        e->ty = TY_BOOL;
        break;
    case E_STR:
        e->ty = TY_STR;
        break;
    case E_NIL:
        e->ty = opt_type(TY_VOID); /* placeholder; coerced by context */
        break;
    case E_INTERP:
        for (int i = 0; i < e->nargs; i++) {
            check_value(e->args[i]);
            require_printable(e->args[i]);
        }
        e->ty = TY_STR;
        break;
    case E_IDENT: {
        Sym *s = lookup(e->name);
        if (!s) {
            if (find_class(e->name))
                err(e->line, e->col, "'%s' is a class; create one with %s(field: value)", e->name,
                    e->name);
            if (find_func(e->name) || is_builtin_name(e->name))
                err(e->line, e->col, "'%s' is a function; call it with '%s(...)'", e->name,
                    e->name);
            err(e->line, e->col, "undefined variable '%s'", e->name);
        }
        e->ty = s->ty;
        break;
    }
    case E_CALL:
        check_call(e);
        break;
    case E_FIELD: {
        check_value(e->lhs);
        Ty lt = e->lhs->ty;
        if (lt->kind != K_CLASS)
            err(e->line, e->col, "cannot use '.%s' on a %s: only class values have fields", e->name,
                ty_name(lt));
        int idx = find_field(lt->cls, e->name);
        if (idx < 0) {
            if (find_method(lt->cls, e->name))
                err(e->line, e->col, "'%s' is a method; call it with .%s(...)", e->name, e->name);
            err(e->line, e->col, "class '%s' has no field '%s'", lt->cls->name, e->name);
        }
        e->ty = lt->cls->fields[idx].ty;
        break;
    }
    case E_UNARY:
        check_value(e->lhs);
        if (e->op == T_NOT) {
            if (e->lhs->ty != TY_BOOL)
                err(e->line, e->col, "'not' needs a bool, found %s", ty_name(e->lhs->ty));
            e->ty = TY_BOOL;
        } else {
            if (e->lhs->ty != TY_INT && e->lhs->ty != TY_FLOAT)
                err(e->line, e->col, "unary '-' needs a number, found %s", ty_name(e->lhs->ty));
            e->ty = e->lhs->ty;
            e->is_lit = e->lhs->is_lit;
        }
        break;
    case E_BINARY:
        check_binary(e);
        break;
    case E_CAST: {
        check_value(e->lhs);
        Ty from = e->lhs->ty, to = e->cast_to;
        e->ty = to;
        if (from == to) break;
        if (from == TY_INT && to == TY_FLOAT) break; /* widening */
        if (from == TY_FLOAT && to == TY_INT) {
            if (!e->cast_unchecked)
                err(e->line, e->col,
                    "float to int is a narrowing cast (it truncates); write 'as! int'");
            break;
        }
        if (from->kind == K_PTR && to->kind == K_PTR) break;
        if (from->kind == K_PTR && to == TY_INT) { if(!e->cast_unchecked) err(e->line,e->col,"pointer to int needs 'as!'"); break; }
        if (from == TY_INT && to->kind == K_PTR) { if(!e->cast_unchecked) err(e->line,e->col,"int to pointer needs 'as!'"); break; }
        err(e->line, e->col, "cannot cast %s to %s", ty_name(from), ty_name(to));
    }
    case E_INDEX:
        check_value(e->lhs);
        check_value(e->index);
        if (e->index->ty != TY_INT) err(e->index->line,e->index->col,"index must be int");
        if (e->lhs->ty->kind == K_PTR) e->ty = e->lhs->ty->inner;
        else err(e->line,e->col,"cannot index into %s (arrays/slices not fully implemented yet)", ty_name(e->lhs->ty));
        break;
    case E_ARRAY:
        if (e->nargs == 0) err(e->line,e->col,"empty array literal needs a type (not supported yet)");
        for(int i=0;i<e->nargs;i++){ check_value(e->args[i]); if(i>0) coerce(e->args[i], e->args[0]->ty); }
        e->ty = ptr_type(e->args[0]->ty); /* temporary */
        break;
    case E_ADDR:
        check_value(e->lhs);
        e->ty = ptr_type(e->lhs->ty);
        break;
    case E_DEREF:
        check_value(e->lhs);
        if (e->lhs->ty->kind != K_PTR && e->lhs->ty->kind != K_OPT) err(e->line,e->col,"cannot dereference %s", ty_name(e->lhs->ty));
        e->ty = e->lhs->ty->inner ? e->lhs->ty->inner : TY_VOID;
        break;
    }
}

/* ----------------------------------------------------------- statements */

static void check_block(Stmt *blk);

static void check_compound(Stmt *s, Ty target_ty, const char *what)
{
    if (s->op == T_EQ) return;
    if (target_ty != TY_INT && target_ty != TY_FLOAT)
        err(s->line, s->col, "'%s' needs a number, but %s is %s", tok_name(s->op), what,
            ty_name(target_ty));
    if (s->op == T_PERCENTEQ && target_ty != TY_INT) err(s->line, s->col, "'%%=' needs an int");
}

static void check_stmt(Stmt *s)
{
    switch (s->kind) {
    case S_SET: {
        Sym *existing = lookup(s->name);
        check_value(s->expr);
        if (existing) {
            if (!existing->is_mut)
                err(s->line, s->col,
                    "cannot assign to '%s': it is immutable (declare it mutable with '%s = @value')",
                    s->name, s->name);
            coerce(s->expr, existing->ty);
            s->kind = S_ASSIGN;
            s->op = T_EQ;
            s->ty = existing->ty;
        } else {
            reject_reserved(s->name, s->line, s->col);
            s->kind = S_DECL;
            s->is_mut = false;
            s->ty = s->expr->ty;
            declare(s->name, s->ty, false);
        }
        break;
    }
    case S_DECL: {
        if (lookup(s->name))
            err(s->line, s->col,
                "variable '%s' is already declared (to change it, assign with '%s = value')",
                s->name, s->name);
        reject_reserved(s->name, s->line, s->col);
        check_value(s->expr);
        if (s->has_ty) {
            if (s->ty == TY_VOID) err(s->line, s->col, "a variable cannot have type void");
            coerce(s->expr, s->ty);
        } else {
            s->ty = s->expr->ty;
        }
        declare(s->name, s->ty, s->is_mut);
        break;
    }
    case S_ASSIGN: {
        if (s->target) { /* a field: p.hp = 5, self.hp -= n */
            check_value(s->target);
            require_mutable(s->target, "assign to this field");
            check_value(s->expr);
            coerce(s->expr, s->target->ty);
            check_compound(s, s->target->ty, "this field");
            s->ty = s->target->ty;
            break;
        }
        Sym *v = lookup(s->name);
        if (!v) err(s->line, s->col, "undefined variable '%s'", s->name);
        if (!v->is_mut)
            err(s->line, s->col,
                "cannot assign to '%s': it is immutable (declare it mutable with '%s = @value')",
                s->name, s->name);
        check_value(s->expr);
        coerce(s->expr, v->ty);
        check_compound(s, v->ty, s->name);
        s->ty = v->ty;
        break;
    }
    case S_EXPR:
        check_expr(s->expr);
        if (s->expr->kind != E_CALL)
            err(s->line, s->col, "this expression has no effect");
        break;
    case S_IF:
        check_value(s->expr);
        if (s->expr->ty != TY_BOOL)
            err(s->expr->line, s->expr->col, "'if' needs a bool condition, found %s",
                ty_name(s->expr->ty));
        check_block(s->body);
        if (s->els) {
            if (s->els->kind == S_IF) check_stmt(s->els);
            else check_block(s->els);
        }
        break;
    case S_WHILE:
        check_value(s->expr);
        if (s->expr->ty != TY_BOOL)
            err(s->expr->line, s->expr->col, "'while' needs a bool condition, found %s",
                ty_name(s->expr->ty));
        g_loop++;
        check_block(s->body);
        g_loop--;
        break;
    case S_LOOP:
        g_loop++;
        check_block(s->body);
        g_loop--;
        break;
    case S_FOR: {
        check_value(s->expr);
        check_value(s->to);
        Ty t = unify(s->expr, s->to, "..");
        if (t != TY_INT)
            err(s->expr->line, s->expr->col, "range bounds must be int, found %s", ty_name(t));
        if (lookup(s->name))
            err(s->line, s->col, "variable '%s' is already declared", s->name);
        reject_reserved(s->name, s->line, s->col);
        push_scope();
        declare(s->name, TY_INT, false);
        g_loop++;
        check_block(s->body);
        g_loop--;
        pop_scope();
        break;
    }
    case S_RETURN:
        if (g_fn->ret == TY_VOID) {
            if (s->expr) err(s->line, s->col, "'%s' returns void, so 'return' takes no value", g_fn->name);
        } else {
            if (!s->expr)
                err(s->line, s->col, "'%s' must return a %s", g_fn->name, ty_name(g_fn->ret));
            check_value(s->expr);
            coerce(s->expr, g_fn->ret);
        }
        break;
    case S_BREAK:
        if (!g_loop) err(s->line, s->col, "'break' outside of a loop");
        break;
    case S_CONTINUE:
        if (!g_loop) err(s->line, s->col, "'continue' outside of a loop");
        break;
    case S_DEFER:
        if (!s->expr) err(s->line,s->col,"defer needs an expression");
        check_expr(s->expr);
        break;
    case S_FAIL:
        if (s->expr) check_value(s->expr);
        /* TODO: enforce function returns T! */
        break;
    case S_BLOCK:
        check_block(s);
        break;
    }
}

static void check_block(Stmt *blk)
{
    push_scope();
    for (Stmt *s = blk->body; s; s = s->next) check_stmt(s);
    pop_scope();
}

/* -------------------------------------------------- "does it return?" */

static bool list_has_break(Stmt *s);

static bool stmt_has_break(Stmt *s)
{
    switch (s->kind) {
    case S_BREAK: return true;
    case S_IF:
        return list_has_break(s->body->body) ||
               (s->els && (s->els->kind == S_IF ? stmt_has_break(s->els)
                                                : list_has_break(s->els->body)));
    case S_BLOCK: return list_has_break(s->body);
    default: return false; /* a nested loop owns its own breaks */
    }
}

static bool list_has_break(Stmt *s)
{
    for (; s; s = s->next)
        if (stmt_has_break(s)) return true;
    return false;
}

static bool always_returns(Stmt *s);

static bool list_always_returns(Stmt *s)
{
    for (; s; s = s->next)
        if (always_returns(s)) return true;
    return false;
}

static bool always_returns(Stmt *s)
{
    switch (s->kind) {
    case S_RETURN: return true;
    case S_BLOCK: return list_always_returns(s->body);
    case S_IF:
        return s->els && list_always_returns(s->body->body) &&
               (s->els->kind == S_IF ? always_returns(s->els) : list_always_returns(s->els->body));
    case S_LOOP: return !list_has_break(s->body->body);
    default: return false;
    }
}

/* ------------------------------------------------ functions and methods */

static void check_func(Func *f)
{
    if (f->is_extern) return;
    g_fn = f;
    g_loop = 0;
    nsyms = 0;
    nmarks = 0;

    /* The last expression of a non-void function is its return value. */
    if (f->ret != TY_VOID && f->body && f->body->body) {
        Stmt *last = f->body->body;
        while (last->next) last = last->next;
        if (last->kind == S_EXPR) last->kind = S_RETURN;
    }

    push_scope();
    if (f->owner) declare("self", f->owner->type, f->self_mut);
    for (int i = 0; i < f->nparams; i++) {
        reject_reserved(f->params[i].name, f->params[i].line, f->params[i].col);
        if (lookup(f->params[i].name))
            err(f->params[i].line, f->params[i].col, "duplicate parameter '%s'", f->params[i].name);
        if (f->params[i].ty == TY_VOID)
            err(f->params[i].line, f->params[i].col, "a parameter cannot have type void");
        declare(f->params[i].name, f->params[i].ty, false);
    }
    check_block(f->body);
    pop_scope();

    if (f->ret != TY_VOID && !list_always_returns(f->body->body))
        err(f->line, f->col, "function '%s' can reach its end without returning a value of type %s",
            f->name, ty_name(f->ret));
}

static void visit_class(Class *c)
{
    if (c->mark == 2) return;
    if (c->mark == 1)
        err(c->line, c->col, "class '%s' contains itself (directly or through another class)",
            c->name);
    c->mark = 1;
    for (int i = 0; i < c->nfields; i++)
        if (c->fields[i].ty->kind == K_CLASS) visit_class(c->fields[i].ty->cls);
    c->mark = 2;
}

static void check_class_decls(Program *p)
{
    static const char *taken[] = {"int", "i64", "float", "f64", "bool", "str", "void",
                                  "print", "taut", "self", NULL};
    for (int i = 0; i < p->nclasses; i++) {
        Class *c = p->classes[i];
        for (int k = 0; taken[k]; k++)
            if (!strcmp(c->name, taken[k]))
                err(c->line, c->col, "'%s' is a built-in name and cannot be a class name", c->name);
        if (find_func(c->name))
            err(c->line, c->col, "'%s' is used for both a class and a function", c->name);
        if (c->nfields == 0)
            err(c->line, c->col, "class '%s' has no fields (a class needs at least one)", c->name);
        for (int a = 0; a < c->nfields; a++) {
            Field *f = &c->fields[a];
            if (f->ty == TY_VOID) err(f->line, f->col, "a field cannot have type void");
            for (int b = 0; b < a; b++)
                if (!strcmp(c->fields[b].name, f->name))
                    err(f->line, f->col, "class '%s' already has a field '%s'", c->name, f->name);
        }
        for (int a = 0; a < c->nmethods; a++) {
            Func *m = c->methods[a];
            for (int b = 0; b < a; b++)
                if (!strcmp(c->methods[b]->name, m->name))
                    err(m->line, m->col, "class '%s' already has a method '%s'", c->name, m->name);
            if (find_field(c, m->name) >= 0)
                err(m->line, m->col, "'%s' is used for both a field and a method of %s", m->name,
                    c->name);
        }
    }
    for (int i = 0; i < p->nclasses; i++) visit_class(p->classes[i]);
    for (int i = 0; i < p->nclasses; i++) p->classes[i]->mark = 0;

    /* default values are checked where no variables exist */
    g_fn = NULL;
    g_loop = 0;
    nsyms = 0;
    nmarks = 0;
    for (int i = 0; i < p->nclasses; i++)
        for (int a = 0; a < p->classes[i]->nfields; a++) {
            Field *f = &p->classes[i]->fields[a];
            if (!f->def) continue;
            check_value(f->def);
            coerce(f->def, f->ty);
        }
}

void check(Program *p)
{
    g_prog = p;
    g_file = p->file;

    for (int i = 0; i < class_type_count(); i++) {
        Ty t = class_type_at(i);
        if (t->kind == K_CLASS && !t->cls) err(t->line, t->col, "unknown type '%s'", t->name);
    }

    for (int i = 0; i < p->nfuncs; i++) {
        Func *f = p->funcs[i];
        if (is_builtin_name(f->name))
            err(f->line, f->col, "'%s' is a built-in and cannot be redefined", f->name);
        for (int j = 0; j < i; j++)
            if (!strcmp(p->funcs[j]->name, f->name))
                err(f->line, f->col, "function '%s' is already defined (line %d)", f->name,
                    p->funcs[j]->line);
    }

    Func *main_fn = find_func("main");
    if (!main_fn) err(1, 1, "no 'main' function (every program starts at 'main :: () { ... }')");
    if (main_fn->nparams != 0)
        err(main_fn->line, main_fn->col, "'main' cannot take parameters");
    if (main_fn->ret != TY_VOID && main_fn->ret != TY_INT)
        err(main_fn->line, main_fn->col, "'main' must return nothing or int");

    check_class_decls(p);

    for (int i = 0; i < p->nfuncs; i++) check_func(p->funcs[i]);
    for (int i = 0; i < p->nclasses; i++)
        for (int a = 0; a < p->classes[i]->nmethods; a++) check_func(p->classes[i]->methods[a]);
}
