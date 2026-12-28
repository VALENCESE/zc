/* parser.c - recursive-descent parser: tokens -> AST
 *
 * Expression precedence, loosest to tightest:
 *   or  <  and  <  == !=  <  < <= > >=  <  + -  <  * / %  <  unary (- not)  <  as  <  . and calls
 */
#include "zarc.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    Token *t;
    int n, pos;
    const char *src;
    const char *file;
} P;

static Token *cur(P *p) { return &p->t[p->pos]; }

static Token *at(P *p, int k)
{
    int i = p->pos + k;
    return &p->t[i < p->n ? i : p->n - 1];
}

static Token *adv(P *p)
{
    Token *t = cur(p);
    if (p->pos < p->n - 1) p->pos++;
    return t;
}

static bool accept(P *p, TokKind k)
{
    if (cur(p)->kind == k) {
        adv(p);
        return true;
    }
    return false;
}

static void describe(const Token *t, char *buf, size_t cap)
{
    if (t->kind == T_IDENT) snprintf(buf, cap, "'%s'", t->text);
    else snprintf(buf, cap, "%s", tok_name(t->kind));
}

static _Noreturn void perr(P *p, const Token *t, const char *fmt, ...)
{
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    zc_die(p->file, t->line, t->col, "%s", msg);
}

static Token *expect(P *p, TokKind k)
{
    Token *t = cur(p);
    if (t->kind != k) {
        char d[128];
        describe(t, d, sizeof d);
        perr(p, t, "expected %s, found %s", tok_name(k), d);
    }
    return adv(p);
}

static void skip_nl(P *p)
{
    while (cur(p)->kind == T_NEWLINE) adv(p);
}

/* ---------------------------------------------------------------- types */

static Ty parse_type(P *p)
{
    Token *t = cur(p);
    if (t->kind != T_IDENT) {
        char d[128];
        describe(t, d, sizeof d);
        perr(p, t, "expected a type, found %s", d);
    }
    adv(p);
    const char *s = t->text;
    if (!strcmp(s, "int") || !strcmp(s, "i64")) return TY_INT;
    if (!strcmp(s, "float") || !strcmp(s, "f64")) return TY_FLOAT;
    if (!strcmp(s, "bool")) return TY_BOOL;
    if (!strcmp(s, "str")) return TY_STR;
    if (!strcmp(s, "void")) return TY_VOID;
    static const char *later[] = {"i8", "i16", "i32", "u8", "u16", "u32", "u64", "f32", NULL};
    for (int i = 0; later[i]; i++)
        if (!strcmp(s, later[i]))
            perr(p, t, "type '%s' is not supported yet (zc %s has int, float, bool, str, and classes)",
                 s, ZARC_VERSION);
    /* anything else must be a class; the checker reports names that never get defined */
    return class_type_get(s, t->line, t->col);
}

/* ---------------------------------------------------------- expressions */

static Expr *new_expr(ExprKind k, const Token *t)
{
    Expr *e = xmalloc(sizeof *e);
    memset(e, 0, sizeof *e);
    e->kind = k;
    e->line = t->line;
    e->col = t->col;
    return e;
}

static Expr *parse_expr(P *p);

typedef struct {
    Expr **v;
    int n, cap;
} ExprVec;

static void ev_push(ExprVec *ev, Expr *e)
{
    if (ev->n == ev->cap) {
        ev->cap = ev->cap ? ev->cap * 2 : 4;
        ev->v = xrealloc(ev->v, (size_t)ev->cap * sizeof(Expr *));
    }
    ev->v[ev->n++] = e;
}

static Expr *parse_sub_expr(P *p, const Token *strtok, const char *sub)
{
    TokenList tl = lex(sub, p->file, strtok->line, strtok->col + 1);
    P q = {tl.v, tl.n, 0, sub, p->file};
    skip_nl(&q);
    if (cur(&q)->kind == T_EOF) perr(p, strtok, "empty '{}' in string");
    Expr *e = parse_expr(&q);
    skip_nl(&q);
    if (cur(&q)->kind != T_EOF) {
        char d[128];
        describe(cur(&q), d, sizeof d);
        perr(&q, cur(&q), "unexpected %s inside '{}' in string", d);
    }
    return e;
}

static Expr *lit_str(const Token *t, const char *s, size_t len)
{
    Expr *e = new_expr(E_STR, t);
    e->sval = xstrndup(s, len);
    e->slen = len;
    return e;
}

/* A string literal: resolves escapes, and splits "text {expr} text" into parts. */
static Expr *parse_string(P *p, const Token *t)
{
    const char *r = t->text;
    size_t n = strlen(r);
    char *buf = xmalloc(n + 1);
    size_t bl = 0;
    ExprVec parts = {0};
    bool interp = false;

    for (size_t i = 0; i < n;) {
        if (r[i] == '\\') {
            char c = i + 1 < n ? r[i + 1] : '\0';
            switch (c) {
            case 'n': buf[bl++] = '\n'; break;
            case 't': buf[bl++] = '\t'; break;
            case 'r': buf[bl++] = '\r'; break;
            case '\\': buf[bl++] = '\\'; break;
            case '"': buf[bl++] = '"'; break;
            case '{': buf[bl++] = '{'; break;
            case '}': buf[bl++] = '}'; break;
            default: perr(p, t, "unknown escape '\\%c' in string", c ? c : ' ');
            }
            i += 2;
        } else if (r[i] == '{') {
            size_t j = i + 1;
            int depth = 1;
            while (j < n && depth > 0) {
                if (r[j] == '{') depth++;
                else if (r[j] == '}') depth--;
                if (depth > 0) j++;
            }
            if (depth != 0) perr(p, t, "unclosed '{' in string (use '\\{' for a literal brace)");
            char *sub = xstrndup(r + i + 1, j - i - 1);
            if (bl > 0) {
                ev_push(&parts, lit_str(t, buf, bl));
                bl = 0;
            }
            ev_push(&parts, parse_sub_expr(p, t, sub));
            interp = true;
            i = j + 1;
        } else {
            buf[bl++] = r[i++];
        }
    }

    if (!interp) {
        Expr *e = lit_str(t, buf, bl);
        free(buf);
        return e;
    }
    if (bl > 0) ev_push(&parts, lit_str(t, buf, bl));
    free(buf);
    Expr *e = new_expr(E_INTERP, t);
    e->args = parts.v;
    e->nargs = parts.n;
    return e;
}

/* "(a, b, name: c)" - fills in e->args and e->argnames */
static void parse_args(P *p, Expr *e)
{
    expect(p, T_LPAREN);
    ExprVec args = {0};
    char **names = NULL;
    skip_nl(p);
    if (!accept(p, T_RPAREN)) {
        for (;;) {
            skip_nl(p);
            char *aname = NULL;
            if (cur(p)->kind == T_IDENT && at(p, 1)->kind == T_COLON) {
                aname = xstrdup(cur(p)->text);
                adv(p);
                adv(p);
            }
            size_t start = cur(p)->start;
            Expr *a = parse_expr(p);
            if (args.n == 0) {
                size_t end = p->t[p->pos - 1].end;
                e->src_text = xstrndup(p->src + start, end - start);
            }
            ev_push(&args, a);
            names = xrealloc(names, (size_t)args.n * sizeof(char *));
            names[args.n - 1] = aname;
            skip_nl(p);
            if (accept(p, T_COMMA)) continue;
            expect(p, T_RPAREN);
            break;
        }
    }
    e->args = args.v;
    e->argnames = names;
    e->nargs = args.n;
}

static Expr *parse_call(P *p, Token *name)
{
    Expr *e = new_expr(E_CALL, name);
    e->name = xstrdup(name->text);
    parse_args(p, e);
    return e;
}

static Expr *parse_primary(P *p)
{
    Token *t = cur(p);
    switch (t->kind) {
    case T_INT: {
        adv(p);
        Expr *e = new_expr(E_INT, t);
        e->ival = t->ival;
        return e;
    }
    case T_FLOAT: {
        adv(p);
        Expr *e = new_expr(E_FLOAT, t);
        e->fval = t->fval;
        return e;
    }
    case T_TRUE:
    case T_FALSE: {
        adv(p);
        Expr *e = new_expr(E_BOOL, t);
        e->bval = t->kind == T_TRUE;
        return e;
    }
    case T_STRING:
        adv(p);
        return parse_string(p, t);
    case T_IDENT:
        if (at(p, 1)->kind == T_LPAREN) {
            adv(p);
            return parse_call(p, t);
        } else {
            adv(p);
            Expr *e = new_expr(E_IDENT, t);
            e->name = xstrdup(t->text);
            return e;
        }
    case T_LPAREN: {
        adv(p);
        skip_nl(p);
        Expr *e = parse_expr(p);
        skip_nl(p);
        expect(p, T_RPAREN);
        return e;
    }
    default: {
        char d[128];
        describe(t, d, sizeof d);
        perr(p, t, "expected an expression, found %s", d);
    }
    }
}

/* primary, then any number of ".field" and ".method(args)" */
static Expr *parse_postfix(P *p)
{
    Expr *e = parse_primary(p);
    while (cur(p)->kind == T_DOT) {
        adv(p);
        Token *name = expect(p, T_IDENT);
        if (cur(p)->kind == T_LPAREN) {
            Expr *c = new_expr(E_CALL, name);
            c->name = xstrdup(name->text);
            c->recv = e;
            parse_args(p, c);
            e = c;
        } else {
            Expr *f = new_expr(E_FIELD, name);
            f->name = xstrdup(name->text);
            f->lhs = e;
            e = f;
        }
    }
    return e;
}

static Expr *parse_cast(P *p)
{
    Expr *e = parse_postfix(p);
    while (cur(p)->kind == T_AS) {
        Token *as = adv(p);
        bool unchecked = accept(p, T_BANG);
        Expr *c = new_expr(E_CAST, as);
        c->lhs = e;
        c->cast_unchecked = unchecked;
        c->cast_to = parse_type(p);
        e = c;
    }
    return e;
}

static Expr *parse_unary(P *p)
{
    Token *t = cur(p);
    if (t->kind == T_MINUS || t->kind == T_NOT) {
        adv(p);
        Expr *e = new_expr(E_UNARY, t);
        e->op = t->kind;
        e->lhs = parse_unary(p);
        return e;
    }
    return parse_cast(p);
}

static Expr *binary(const Token *op, Expr *l, Expr *r)
{
    Expr *e = new_expr(E_BINARY, op);
    e->op = op->kind;
    e->lhs = l;
    e->rhs = r;
    return e;
}

static Expr *parse_mul(P *p)
{
    Expr *l = parse_unary(p);
    while (cur(p)->kind == T_STAR || cur(p)->kind == T_SLASH || cur(p)->kind == T_PERCENT) {
        Token *op = adv(p);
        l = binary(op, l, parse_unary(p));
    }
    return l;
}

static Expr *parse_add(P *p)
{
    Expr *l = parse_mul(p);
    while (cur(p)->kind == T_PLUS || cur(p)->kind == T_MINUS) {
        Token *op = adv(p);
        l = binary(op, l, parse_mul(p));
    }
    return l;
}

static Expr *parse_cmp(P *p)
{
    Expr *l = parse_add(p);
    while (cur(p)->kind == T_LT || cur(p)->kind == T_LE || cur(p)->kind == T_GT ||
           cur(p)->kind == T_GE) {
        Token *op = adv(p);
        l = binary(op, l, parse_add(p));
    }
    return l;
}

static Expr *parse_eq(P *p)
{
    Expr *l = parse_cmp(p);
    while (cur(p)->kind == T_EQEQ || cur(p)->kind == T_NEQ) {
        Token *op = adv(p);
        l = binary(op, l, parse_cmp(p));
    }
    return l;
}

static Expr *parse_and(P *p)
{
    Expr *l = parse_eq(p);
    while (cur(p)->kind == T_AND) {
        Token *op = adv(p);
        l = binary(op, l, parse_eq(p));
    }
    return l;
}

static Expr *parse_or(P *p)
{
    Expr *l = parse_and(p);
    while (cur(p)->kind == T_OR) {
        Token *op = adv(p);
        l = binary(op, l, parse_and(p));
    }
    return l;
}

static Expr *parse_expr(P *p) { return parse_or(p); }

/* ----------------------------------------------------------- statements */

static Stmt *new_stmt(StmtKind k, const Token *t)
{
    Stmt *s = xmalloc(sizeof *s);
    memset(s, 0, sizeof *s);
    s->kind = k;
    s->line = t->line;
    s->col = t->col;
    return s;
}

static Stmt *parse_block(P *p);
static Stmt *parse_stmt(P *p);

static bool is_compound(TokKind k)
{
    return k == T_PLUSEQ || k == T_MINUSEQ || k == T_STAREQ || k == T_SLASHEQ ||
           k == T_PERCENTEQ;
}

static Stmt *parse_if(P *p)
{
    Token *t = expect(p, T_IF);
    Stmt *s = new_stmt(S_IF, t);
    s->expr = parse_expr(p);
    s->body = parse_block(p);
    if (accept(p, T_ELSE)) {
        if (cur(p)->kind == T_IF) s->els = parse_if(p);
        else s->els = parse_block(p);
    }
    return s;
}

static Stmt *parse_stmt(P *p)
{
    Token *t = cur(p);
    switch (t->kind) {
    case T_IF:
        return parse_if(p);
    case T_WHILE: {
        adv(p);
        Stmt *s = new_stmt(S_WHILE, t);
        s->expr = parse_expr(p);
        s->body = parse_block(p);
        return s;
    }
    case T_LOOP: {
        adv(p);
        Stmt *s = new_stmt(S_LOOP, t);
        s->body = parse_block(p);
        return s;
    }
    case T_FOR: {
        adv(p);
        Stmt *s = new_stmt(S_FOR, t);
        s->name = xstrdup(expect(p, T_IDENT)->text);
        expect(p, T_IN);
        s->expr = parse_add(p);
        if (accept(p, T_DOTDOT)) s->inclusive = false;
        else if (accept(p, T_DOTDOTEQ)) s->inclusive = true;
        else {
            char d[128];
            describe(cur(p), d, sizeof d);
            perr(p, cur(p), "expected '..' or '..=' in a for range, found %s", d);
        }
        s->to = parse_add(p);
        s->body = parse_block(p);
        return s;
    }
    case T_RETURN: {
        adv(p);
        Stmt *s = new_stmt(S_RETURN, t);
        TokKind k = cur(p)->kind;
        if (k != T_NEWLINE && k != T_RBRACE && k != T_EOF) s->expr = parse_expr(p);
        return s;
    }
    case T_BREAK:
        adv(p);
        return new_stmt(S_BREAK, t);
    case T_CONTINUE:
        adv(p);
        return new_stmt(S_CONTINUE, t);
    case T_IDENT:
        if (at(p, 1)->kind == T_COLON) { /* name: type = [@]value */
            Stmt *s = new_stmt(S_DECL, t);
            s->name = xstrdup(t->text);
            adv(p);
            adv(p);
            s->has_ty = true;
            s->ty = parse_type(p);
            expect(p, T_EQ);
            s->is_mut = accept(p, T_AT);
            s->expr = parse_expr(p);
            return s;
        }
        if (at(p, 1)->kind == T_EQ) { /* name = [@]value */
            Stmt *s = new_stmt(S_SET, t);
            s->name = xstrdup(t->text);
            adv(p);
            adv(p);
            if (accept(p, T_AT)) {
                s->kind = S_DECL;
                s->is_mut = true;
            }
            s->expr = parse_expr(p);
            return s;
        }
        if (is_compound(at(p, 1)->kind)) { /* name += value */
            Stmt *s = new_stmt(S_ASSIGN, t);
            s->name = xstrdup(t->text);
            adv(p);
            s->op = adv(p)->kind;
            s->expr = parse_expr(p);
            return s;
        }
        /* fall through */
    default: {
        Expr *e = parse_expr(p);
        if (e->kind == E_FIELD && (cur(p)->kind == T_EQ || is_compound(cur(p)->kind))) {
            Stmt *s = new_stmt(S_ASSIGN, t); /* p.hp = 5, self.hp -= n */
            s->target = e;
            s->op = adv(p)->kind;
            s->expr = parse_expr(p);
            return s;
        }
        Stmt *s = new_stmt(S_EXPR, t);
        s->expr = e;
        return s;
    }
    }
}

static Stmt *parse_block(P *p)
{
    Token *open = expect(p, T_LBRACE);
    Stmt *blk = new_stmt(S_BLOCK, open);
    Stmt **tail = &blk->body;
    skip_nl(p);
    while (cur(p)->kind != T_RBRACE) {
        if (cur(p)->kind == T_EOF) perr(p, open, "this '{' is never closed");
        Stmt *s = parse_stmt(p);
        *tail = s;
        tail = &s->next;
        if (cur(p)->kind == T_NEWLINE) skip_nl(p);
        else if (cur(p)->kind != T_RBRACE) {
            char d[128];
            describe(cur(p), d, sizeof d);
            perr(p, cur(p), "expected the end of the line, found %s", d);
        }
    }
    expect(p, T_RBRACE);
    return blk;
}

/* ------------------------------------------------- functions and classes */

/* name: type, name: type ...  up to and including the closing ')' */
static void parse_params(P *p, Func *f)
{
    int cap = f->nparams;
    skip_nl(p);
    if (accept(p, T_RPAREN)) return;
    for (;;) {
        skip_nl(p);
        Token *pn = expect(p, T_IDENT);
        expect(p, T_COLON);
        Ty ty = parse_type(p);
        if (f->nparams == cap) {
            cap = cap ? cap * 2 : 4;
            f->params = xrealloc(f->params, (size_t)cap * sizeof(Param));
        }
        f->params[f->nparams++] = (Param){xstrdup(pn->text), ty, pn->line, pn->col};
        skip_nl(p);
        if (accept(p, T_COMMA)) continue;
        expect(p, T_RPAREN);
        break;
    }
}

static Func *new_func(const Token *name)
{
    Func *f = xmalloc(sizeof *f);
    memset(f, 0, sizeof *f);
    f->name = xstrdup(name->text);
    f->line = name->line;
    f->col = name->col;
    f->ret = TY_VOID;
    return f;
}

/* "(params) -> type { body }" - the cursor is on '(' */
static Func *parse_func(P *p, Token *name)
{
    Func *f = new_func(name);
    expect(p, T_LPAREN);
    parse_params(p, f);
    if (accept(p, T_ARROW)) f->ret = parse_type(p);
    f->body = parse_block(p);
    return f;
}

/* "(self, params) -> type { body }" or "(@self, ...)" - the cursor is on '(' */
static Func *parse_method(P *p, Token *name, Class *owner)
{
    Func *f = new_func(name);
    f->owner = owner;
    expect(p, T_LPAREN);
    skip_nl(p);
    f->self_mut = accept(p, T_AT);
    Token *st = expect(p, T_IDENT);
    if (strcmp(st->text, "self"))
        perr(p, st, "a method's first parameter must be 'self' (or '@self' to change the object)");
    skip_nl(p);
    if (!accept(p, T_RPAREN)) {
        expect(p, T_COMMA);
        parse_params(p, f);
    }
    if (accept(p, T_ARROW)) f->ret = parse_type(p);
    f->body = parse_block(p);
    return f;
}

/* "class { field: type = default, method :: (self) { } }" - the cursor is on 'class' */
static Class *parse_class(P *p, Token *name)
{
    expect(p, T_CLASS);
    Class *c = xmalloc(sizeof *c);
    memset(c, 0, sizeof *c);
    c->name = xstrdup(name->text);
    c->line = name->line;
    c->col = name->col;
    if (!class_define(c)) perr(p, name, "class '%s' is already defined", c->name);

    Token *open = expect(p, T_LBRACE);
    int fcap = 0, mcap = 0;
    skip_nl(p);
    while (cur(p)->kind != T_RBRACE) {
        if (cur(p)->kind == T_EOF) perr(p, open, "this '{' is never closed");
        Token *mn = expect(p, T_IDENT);
        if (accept(p, T_COLON)) { /* field */
            Field f = {xstrdup(mn->text), parse_type(p), NULL, mn->line, mn->col};
            if (accept(p, T_EQ)) f.def = parse_expr(p);
            if (c->nfields == fcap) {
                fcap = fcap ? fcap * 2 : 4;
                c->fields = xrealloc(c->fields, (size_t)fcap * sizeof(Field));
            }
            c->fields[c->nfields++] = f;
        } else if (accept(p, T_COLONCOLON)) { /* method */
            Func *m = parse_method(p, mn, c);
            if (c->nmethods == mcap) {
                mcap = mcap ? mcap * 2 : 4;
                c->methods = xrealloc(c->methods, (size_t)mcap * sizeof(Func *));
            }
            c->methods[c->nmethods++] = m;
        } else {
            char d[128];
            describe(cur(p), d, sizeof d);
            perr(p, cur(p), "in a class, write 'name: type' for a field or 'name :: (self) {...}' for a method; found %s", d);
        }
        if (accept(p, T_COMMA)) skip_nl(p);
        else if (cur(p)->kind == T_NEWLINE) skip_nl(p);
        else if (cur(p)->kind != T_RBRACE) {
            char d[128];
            describe(cur(p), d, sizeof d);
            perr(p, cur(p), "expected the end of the line, found %s", d);
        }
    }
    expect(p, T_RBRACE);
    return c;
}

Program parse(TokenList toks, const char *src, const char *file)
{
    P p = {toks.v, toks.n, 0, src, file};
    Program prog = {0};
    prog.file = file;
    int fcap = 0, ccap = 0;
    skip_nl(&p);
    while (cur(&p)->kind != T_EOF) {
        Token *name = expect(&p, T_IDENT);
        expect(&p, T_COLONCOLON);
        if (cur(&p)->kind == T_CLASS) {
            Class *c = parse_class(&p, name);
            if (prog.nclasses == ccap) {
                ccap = ccap ? ccap * 2 : 8;
                prog.classes = xrealloc(prog.classes, (size_t)ccap * sizeof(Class *));
            }
            prog.classes[prog.nclasses++] = c;
        } else if (cur(&p)->kind == T_LPAREN) {
            Func *f = parse_func(&p, name);
            if (prog.nfuncs == fcap) {
                fcap = fcap ? fcap * 2 : 8;
                prog.funcs = xrealloc(prog.funcs, (size_t)fcap * sizeof(Func *));
            }
            prog.funcs[prog.nfuncs++] = f;
        } else {
            perr(&p, cur(&p),
                 "at the top level, write 'name :: (params) { ... }' for a function or "
                 "'Name :: class { ... }' for a class (zc %s)",
                 ZARC_VERSION);
        }
        if (cur(&p)->kind != T_EOF && cur(&p)->kind != T_NEWLINE) {
            char d[128];
            describe(cur(&p), d, sizeof d);
            perr(&p, cur(&p), "expected the end of the line, found %s", d);
        }
        skip_nl(&p);
    }
    return prog;
}
