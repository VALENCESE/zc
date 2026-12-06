/* checker.c - name resolution, type checking, immutability checking
 *
 * Rules enforced here (v0.1):
 *   - variables are immutable unless declared with '@'
 *   - "x = e" assigns if x already exists, otherwise declares an immutable x
 *   - no implicit conversions; integer literals may adapt to float
 *   - the last expression of a non-void function is its return value
 */
#include "zarc.h"

#include <stdarg.h>
#include <string.h>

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
    switch (t) {
    case TY_VOID: return "void";
    case TY_BOOL: return "bool";
    case TY_INT: return "int";
    case TY_FLOAT: return "float";
    case TY_STR: return "str";
    }
    return "?";
}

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

static Func *find_func(const char *name)
{
    for (int i = 0; i < g_prog->nfuncs; i++)
        if (!strcmp(g_prog->funcs[i]->name, name)) return g_prog->funcs[i];
    return NULL;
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
    if (e->is_lit && e->ty == TY_INT && want == TY_FLOAT) {
        retype(e, TY_FLOAT);
        return;
    }
    if (e->ty == TY_INT && want == TY_FLOAT)
        err(e->line, e->col, "expected float, found int; convert it with 'as float'");
    if (e->ty == TY_FLOAT && want == TY_INT)
        err(e->line, e->col, "expected int, found float; use 'as! int' to truncate");
    err(e->line, e->col, "type mismatch: expected %s, found %s", ty_name(want), ty_name(e->ty));
}

/* Find the common type of two operands. */
static Ty unify(Expr *l, Expr *r, const char *op)
{
    if (l->ty == r->ty) return l->ty;
    if (l->is_lit && l->ty == TY_INT && r->ty == TY_FLOAT) {
        retype(l, TY_FLOAT);
        return TY_FLOAT;
    }
    if (r->is_lit && r->ty == TY_INT && l->ty == TY_FLOAT) {
        retype(r, TY_FLOAT);
        return TY_FLOAT;
    }
    if ((l->ty == TY_INT && r->ty == TY_FLOAT) || (l->ty == TY_FLOAT && r->ty == TY_INT))
        err(l->line, l->col,
            "cannot mix int and float in '%s'; convert one side with 'as' (for example 'n as float')",
            op);
    err(l->line, l->col, "cannot use '%s' between %s and %s", op, ty_name(l->ty), ty_name(r->ty));
}

/* ---------------------------------------------------------- expressions */

static void check_expr(Expr *e);

static void check_value(Expr *e)
{
    check_expr(e);
    if (e->ty == TY_VOID) err(e->line, e->col, "this expression has no value (it returns void)");
}

static void check_call(Expr *e)
{
    if (!strcmp(e->name, "print")) {
        e->builtin = BI_PRINT;
        for (int i = 0; i < e->nargs; i++) check_value(e->args[i]);
        e->ty = TY_VOID;
        return;
    }
    if (!strcmp(e->name, "taut")) {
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
    Func *f = find_func(e->name);
    if (!f) err(e->line, e->col, "undefined function '%s'", e->name);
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
    if (op == T_EQEQ || op == T_NEQ) {
        if (t == TY_VOID) err(e->line, e->col, "cannot compare void values");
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
    case E_INTERP:
        for (int i = 0; i < e->nargs; i++) check_value(e->args[i]);
        e->ty = TY_STR;
        break;
    case E_IDENT: {
        Sym *s = lookup(e->name);
        if (!s) {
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
        err(e->line, e->col, "cannot cast %s to %s", ty_name(from), ty_name(to));
    }
    }
}

/* ----------------------------------------------------------- statements */

static void check_block(Stmt *blk);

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
            if (is_builtin_name(s->name))
                err(s->line, s->col, "'%s' is a built-in and cannot be a variable name", s->name);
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
        if (is_builtin_name(s->name))
            err(s->line, s->col, "'%s' is a built-in and cannot be a variable name", s->name);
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
        Sym *v = lookup(s->name);
        if (!v) err(s->line, s->col, "undefined variable '%s'", s->name);
        if (!v->is_mut)
            err(s->line, s->col,
                "cannot assign to '%s': it is immutable (declare it mutable with '%s = @value')",
                s->name, s->name);
        check_value(s->expr);
        coerce(s->expr, v->ty);
        if (s->op != T_EQ) {
            if (v->ty != TY_INT && v->ty != TY_FLOAT)
                err(s->line, s->col, "'%s' needs a number, but '%s' is %s", tok_name(s->op),
                    s->name, ty_name(v->ty));
            if (s->op == T_PERCENTEQ && v->ty != TY_INT)
                err(s->line, s->col, "'%%=' needs an int");
        }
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

/* ----------------------------------------------------------- functions */

static void check_func(Func *f)
{
    g_fn = f;
    g_loop = 0;
    nsyms = 0;
    nmarks = 0;

    /* The last expression of a non-void function is its return value. */
    if (f->ret != TY_VOID && f->body->body) {
        Stmt *last = f->body->body;
        while (last->next) last = last->next;
        if (last->kind == S_EXPR) last->kind = S_RETURN;
    }

    push_scope();
    for (int i = 0; i < f->nparams; i++) {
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

void check(Program *p)
{
    g_prog = p;
    g_file = p->file;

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

    for (int i = 0; i < p->nfuncs; i++) check_func(p->funcs[i]);
}
