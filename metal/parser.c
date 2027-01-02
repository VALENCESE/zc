/* parser.c - recursive-descent parser: tokens -> AST
 *
 * Expression precedence, loosest to tightest:
 *   or  <  and  <  == !=  <  < <= > >=  <  + -  <  * / %  <  unary (- not)  <  as  <  . and calls
 */
#include "zarc.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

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

static Ty parse_type(P *p);

static Ty parse_type_atom(P *p)
{
    Token *t = cur(p);
    if (t->kind == T_QUESTION) {
        adv(p);
        return opt_type(parse_type_atom(p));
    }
    if (t->kind == T_STAR) {
        adv(p);
        return ptr_type(parse_type_atom(p));
    }
    if (t->kind == T_LBRACK) {
        adv(p);
        if (accept(p, T_RBRACK)) {
            /* []T slice - represented as pointer-like wrapper type name for now */
            Ty inner = parse_type_atom(p);
            return ptr_type(inner); /* TODO: real slice type */
        }
        /* [N]T fixed array - parse N but treat as pointer for now in type system */
        /* consume size expr tokens simply: expect int/ident */
        if (cur(p)->kind == T_INT || cur(p)->kind == T_IDENT) adv(p);
        else perr(p, cur(p), "expected array size or ']'");
        expect(p, T_RBRACK);
        Ty inner = parse_type_atom(p);
        return ptr_type(inner); /* TODO: real array type */
    }
    if (t->kind != T_IDENT) {
        char d[128];
        describe(t, d, sizeof d);
        perr(p, t, "expected a type, found %s", d);
    }
    adv(p);
    const char *sname = t->text;
    if (!strcmp(sname, "int") || !strcmp(sname, "i64")) return TY_INT;
    if (!strcmp(sname, "float") || !strcmp(sname, "f64")) return TY_FLOAT;
    if (!strcmp(sname, "bool")) return TY_BOOL;
    if (!strcmp(sname, "str")) return TY_STR;
    if (!strcmp(sname, "void")) return TY_VOID;
    if (!strcmp(sname, "c_char") || !strcmp(sname, "cchar")) return TY_CCHAR;
    if (!strcmp(sname, "c_int") || !strcmp(sname, "c_uint") || !strcmp(sname, "c_long") ||
        !strcmp(sname, "c_ulong") || !strcmp(sname, "c_size") || !strcmp(sname, "usize") ||
        !strcmp(sname, "isize")) return TY_INT;
    if (!strcmp(sname, "c_void")) return TY_VOID;
    if (!strcmp(sname, "f32")) return TY_FLOAT; /* temporary alias */
    static const char *later[] = {"i8", "i16", "i32", "u8", "u16", "u32", "u64", "u128", "i128", NULL};
    for (int i = 0; later[i]; i++)
        if (!strcmp(sname, later[i])) return TY_INT; /* temporary: map to int */
    /* anything else must be a class; the checker reports names that never get defined */
    return class_type_get(sname, t->line, t->col);
}

static Ty parse_type(P *p) {
    Ty t = parse_type_atom(p);
    if (cur(p)->kind == T_BANG) {
        /* T! or T!E - for now treat as T (errors not fully modeled) */
        adv(p);
        if (cur(p)->kind == T_IDENT) {
            /* consume error type name */
            adv(p);
        }
    }
    return t;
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

static Expr *parse_unary(P *p);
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
    case T_NIL: {
        adv(p);
        return new_expr(E_NIL, t);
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
    case T_LBRACK: {
        adv(p);
        Expr *e = new_expr(E_ARRAY, t);
        ExprVec items = {0};
        skip_nl(p);
        if (!accept(p, T_RBRACK)) {
            for (;;) {
                skip_nl(p);
                ev_push(&items, parse_expr(p));
                skip_nl(p);
                if (accept(p, T_COMMA)) { skip_nl(p); if (cur(p)->kind==T_RBRACK) { adv(p); break; } continue; }
                expect(p, T_RBRACK); break;
            }
        }
        e->args = items.v; e->nargs = items.n;
        return e;
    }
    default: {
        char d[128];
        describe(t, d, sizeof d);
        perr(p, t, "expected an expression, found %s", d);
    }
    }
}

/* primary, then any number of ".field", ".method(args)", "[i]", postfix "?" */
static Expr *parse_postfix(P *p)
{
    Expr *e = parse_primary(p);
    for (;;) {
        if (cur(p)->kind == T_DOT) {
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
        } else if (cur(p)->kind == T_LBRACK) {
            Token *lb = adv(p);
            Expr *idx = parse_expr(p);
            expect(p, T_RBRACK);
            Expr *x = new_expr(E_INDEX, lb);
            x->lhs = e; x->index = idx; e = x;
        } else if (cur(p)->kind == T_QUESTION && at(p,1)->kind != T_COLON) {
            /* postfix ? (try/propagate) - only when not followed by ':' (elvis) */
            Token *qt = adv(p);
            Expr *x = new_expr(E_UNARY, qt);
            x->op = T_QUESTION; x->lhs = e; e = x;
        } else break;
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
    if (t->kind == T_MINUS || t->kind == T_NOT || t->kind == T_STAR || t->kind == T_AMP) {
        adv(p);
        if (t->kind == T_AMP) {
            Expr *e = new_expr(E_ADDR, t);
            e->lhs = parse_unary(p);
            return e;
        }
        if (t->kind == T_STAR) {
            Expr *e = new_expr(E_DEREF, t);
            e->lhs = parse_unary(p);
            return e;
        }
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
    while (cur(p)->kind == T_EQEQ || cur(p)->kind == T_NEQ || cur(p)->kind == T_IS) {
        Token *op = adv(p);
        if (op->kind == T_IS) {
            if (cur(p)->kind == T_NIL) {
                Token *n = adv(p);
                Expr *rhs = new_expr(E_NIL,n);
                Expr *e = binary(op, l, rhs);
                e->op = T_IS;
                l = e;
            } else {
                /* type test - not fully supported */
                Ty t = parse_type(p);
                Expr *rhs = new_expr(E_NIL, op); rhs->ty = t; /* hack carrier */
                Expr *e = binary(op,l,rhs); e->op = T_IS; e->cast_to = t; l=e;
            }
        } else {
            l = binary(op, l, parse_cmp(p));
        }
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

static Expr *parse_expr(P *p)
{
    Expr *l = parse_or(p);
    if (cur(p)->kind == T_QUESTION && at(p,1)->kind == T_COLON) {
        Token *op = cur(p); adv(p); adv(p);
        Expr *r = parse_expr(p);
        Expr *e = new_expr(E_BINARY, op);
        e->op = T_QUESTION; e->lhs = l; e->rhs = r; return e;
    }
    return l;
}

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
    case T_FAIL: {
        adv(p);
        Stmt *s = new_stmt(S_FAIL, t);
        s->expr = parse_expr(p);
        return s;
    }
    case T_DEFER:
    case T_TILDEGT: {
        adv(p);
        Stmt *s = new_stmt(S_DEFER, t);
        s->expr = parse_expr(p);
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

static char *parse_string_lit(P *p)
{
    Token *t = expect(p, T_STRING);
    return xstrdup(t->text);
}

static void add_func(Program *prog, Func *f, int *fcap)
{
    if (prog->nfuncs == *fcap) { *fcap = *fcap ? *fcap * 2 : 8; prog->funcs = xrealloc(prog->funcs, (size_t)(*fcap) * sizeof(Func*)); }
    prog->funcs[prog->nfuncs++] = f;
}
static void add_class(Program *prog, Class *c, int *ccap)
{
    if (prog->nclasses == *ccap) { *ccap = *ccap ? *ccap * 2 : 8; prog->classes = xrealloc(prog->classes, (size_t)(*ccap) * sizeof(Class*)); }
    prog->classes[prog->nclasses++] = c;
}

/* very small C header prototype scanner: pulls function decls and typedef structs */
static void grab_c_header(Program *prog, int *fcap, int *ccap, const char *name, const char *from, const char *as)
{
    const char *hdr = from ? from : name;
    char pathbuf[4096];
    /* try as-is, then common include dirs */
    const char *cands[6];
    int nc=0;
    cands[nc++]=hdr;
    snprintf(pathbuf,sizeof pathbuf,"/usr/include/%s", hdr); cands[nc++]=xstrdup(pathbuf);
    snprintf(pathbuf,sizeof pathbuf,"/usr/local/include/%s", hdr); cands[nc++]=xstrdup(pathbuf);
    snprintf(pathbuf,sizeof pathbuf,"/usr/include/%s.h", hdr); cands[nc++]=xstrdup(pathbuf);
    FILE *f=NULL; const char *used=NULL;
    for(int i=0;i<nc;i++){ f=fopen(cands[i],"rb"); if(f){ used=cands[i]; break; } }
    if(!f) {
        /* not fatal: create namespace-less extern stub? just warn by skipping */
        fprintf(stderr, "zc: note: could not read C header '%s' (looked for %s); declarations from it will be unresolved unless provided\n", hdr, hdr);
        (void)name; (void)as; return;
    }
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    char *buf=xmalloc((size_t)n+1); fread(buf,1,(size_t)n,f); buf[n]=0; fclose(f);
    const char *ns = as ? as : name;
    prog->cheaders = xrealloc(prog->cheaders, (size_t)(prog->ncheaders+1)*sizeof(char*));
    prog->cheaders[prog->ncheaders++] = xstrdup(used ? used : hdr);

    /* scan lines for simple prototypes: ret name(args); */
    char *p = buf;
    while (*p) {
        /* skip preprocessor/comments crudely */
        while (*p==' '||*p=='\t'||*p=='\n'||*p=='\r') p++;
        if (!*p) break;
        if (*p=='#') { while(*p && *p!='\n') p++; continue; }
        if (*p=='/' && p[1]=='*') { p+=2; while(*p && !(*p=='*'&&p[1]=='/')) p++; if(*p) p+=2; continue; }
        if (*p=='/' && p[1]=='/') { while(*p && *p!='\n') p++; continue; }
        /* typedef struct { ... } Name; or typedef struct Name Name; */
        if (!strncmp(p,"typedef struct",14)) {
            char *brace = strchr(p,'{');
            char *semi = strchr(p,';');
            if (brace && semi && brace < semi) {
                /* find name after closing brace */
                int depth=0; char *q=brace; while(*q){ if(*q=='{')depth++; else if(*q=='}'){depth--; if(depth==0){q++; break;} } q++; }
                while(*q==' '||*q=='\t'||*q=='\n'||*q=='\r') q++;
                char cname[128]={0}; int ci=0; while((*q=='_'||isalnum((unsigned char)*q)) && ci<127) cname[ci++]=*q++;
                if (ci>0) {
                    Class *c = xmalloc(sizeof *c); memset(c,0,sizeof*c);
                    char nm[256]; snprintf(nm,sizeof nm,"%s.%s", ns, cname);
                    c->name = xstrdup(nm); c->line=1; c->col=1;
                    /* add a dummy field so checker accepts; real fields unknown */
                    c->fields = xmalloc(sizeof(Field)); memset(&c->fields[0],0,sizeof(Field));
                    c->fields[0].name = xstrdup("_opaque"); c->fields[0].ty = TY_INT; c->fields[0].def=NULL;
                    c->nfields=1;
                    /* don't class_define with dotted name in normal way; store as-is */
                    /* register type manually */
                    Type *t = (Type*)class_type_get(c->name,1,1); t->cls=c; c->type=t;
                    add_class(prog,c,ccap);
                }
                p = q; continue;
            }
        }
        /* function prototype: look for "name(...);" pattern on a line */
        char *lineend = strchr(p,'\n'); if(!lineend) lineend=p+strlen(p);
        char *semi = memchr(p,';', (size_t)(lineend-p));
        char *lpar = memchr(p,'(', (size_t)(lineend-p));
        char *rpar = lpar ? memchr(lpar,')', (size_t)(lineend - lpar)) : NULL;
        if (semi && lpar && rpar && semi > rpar) {
            /* extract name before '(' */
            char *nend = lpar;
            while (nend>p && (nend[-1]==' '||nend[-1]=='\t')) nend--;
            char *nstart = nend;
            while (nstart>p && (isalnum((unsigned char)nstart[-1])||nstart[-1]=='_')) nstart--;
            char fname[128]={0}; int fnl=(int)(nend-nstart); if (fnl>0 && fnl<127){ memcpy(fname,nstart,(size_t)fnl); fname[fnl]=0; }
            /* skip common non-functions */
            if (fnl>0 && fname[0]!='_' && strcmp(fname,"if") && strcmp(fname,"while") && strcmp(fname,"for") && strcmp(fname,"return") && strcmp(fname,"typedef") && strcmp(fname,"sizeof")) {
                /* skip if looks like macro/uppercase-only or has no return type token before */
                bool hasRet = nstart > p;
                char *retStart=p; while(retStart<nstart && (*retStart==' '||*retStart=='\t')) retStart++;
                bool isTypedef = !strncmp(retStart,"typedef",7);
                bool isStaticInline = !strncmp(retStart,"static inline",13) || !strncmp(retStart,"static",6);
                if (hasRet && !isTypedef && !isStaticInline) {
                    Func *fnc = xmalloc(sizeof *fnc); memset(fnc,0,sizeof*fnc);
                    char zn[256]; snprintf(zn,sizeof zn,"%s.%s", ns, fname);
                    fnc->name = xstrdup(zn);
                    fnc->c_name = xstrdup(fname);
                    fnc->ret = TY_INT; /* conservative default */
                    fnc->is_extern = true;
                    fnc->ns = xstrdup(ns);
                    fnc->line=1; fnc->col=1;
                    /* parse args loosely */
                    char *ap = lpar+1;
                    int cap=0;
                    while (ap < rpar) {
                        while(ap<rpar && (*ap==' '||*ap=='\t'||*ap=='\n'||*ap=='\r'||*ap==',')) ap++;
                        if (ap>=rpar) break;
                        if (!strncmp(ap,"void",4) && (ap+4==rpar || ap[4]==' '||ap[4]=='\t')) break;
                        /* find arg name = last ident before , or ) */
                        char *ae = ap; int depth=0;
                        while(ae<rpar && !(depth==0 && *ae==',')) { if(*ae=='(')depth++; else if(*ae==')')depth--; ae++; }
                        /* extract last identifier in ap..ae */
                        char *anend=ae; while(anend>ap && (anend[-1]==' '||anend[-1]=='\t')) anend--;
                        char *anstart=anend; while(anstart>ap && (isalnum((unsigned char)anstart[-1])||anstart[-1]=='_')) anstart--;
                        char an[64]={0}; int anl=(int)(anend-anstart); if(anl>63) anl=63; if(anl>0) memcpy(an,anstart,(size_t)anl);
                        /* type is everything before anstart */
                        char tybuf[128]={0}; int tl=(int)(anstart-ap); if(tl>127) tl=127; if(tl<0) tl=0; memcpy(tybuf,ap,(size_t)tl);
                        /* decide type */
                        Ty aty = TY_INT;
                        if (strstr(tybuf,"char") && strstr(tybuf,"*")) aty = ptr_type(TY_CCHAR);
                        else if (strstr(tybuf,"double")||strstr(tybuf,"float")) aty = TY_FLOAT;
                        else if (strstr(tybuf,"*")) aty = ptr_type(TY_VOID);
                        if (anl==0) snprintf(an,sizeof an,"arg%d", fnc->nparams);
                        /* avoid duplicate param names */
                        if (fnc->nparams==cap){ cap=cap?cap*2:4; fnc->params=xrealloc(fnc->params,(size_t)cap*sizeof(Param)); }
                        fnc->params[fnc->nparams++] = (Param){xstrdup(an), aty, 1,1};
                        ap = (*ae==',')? ae+1 : ae;
                    }
                    /* return type guess (bounded to the return-type prefix only) */
                    char rbuf[256]={0};
                    int rl = (int)(nstart - retStart);
                    if (rl > 255) rl = 255;
                    if (rl < 0) rl = 0;
                    memcpy(rbuf, retStart, (size_t)rl);
                    /* trim */
                    while (rl>0 && (rbuf[rl-1]==' '||rbuf[rl-1]=='\t')) rbuf[--rl]=0;
                    char *rb = rbuf; while(*rb==' '||*rb=='\t') rb++;
                    if (strstr(rb,"void") && !strchr(rb,'*')) {
                        char tmp[32]={0}; sscanf(rb,"%31s",tmp); if(!strcmp(tmp,"void")) fnc->ret=TY_VOID;
                    } else if (strstr(rb,"char") && strchr(rb,'*')) fnc->ret = ptr_type(TY_CCHAR);
                    else if (strstr(rb,"double") || strstr(rb,"float")) fnc->ret = TY_FLOAT;
                    else if (strchr(rb,'*')) fnc->ret = ptr_type(TY_VOID);
                    else if (strstr(rb,"int") || strstr(rb,"long") || strstr(rb,"short") || strstr(rb,"size_t") || strstr(rb,"ssize_t") || strstr(rb,"uint") ) fnc->ret = TY_INT;
                    else if (strstr(rb,"bool") || strstr(rb,"_Bool")) fnc->ret = TY_BOOL;
                    else fnc->ret = TY_INT;
                    bool dup=false;
                    for(int di=0; di<prog->nfuncs; di++){
                        if(prog->funcs[di]->name && !strcmp(prog->funcs[di]->name, fnc->name)) { dup=true; break; }
                    }
                    if(!dup) add_func(prog, fnc, fcap);
                }
            }
            p = semi+1;
            continue;
        }
        /* advance one line */
        p = lineend;
        if (*p=='\n') p++;
    }
    free(buf);
    (void)used;
}

Program parse(TokenList toks, const char *src, const char *file)
{
    P p = {toks.v, toks.n, 0, src, file};
    Program prog = {0};
    prog.file = file;
    int fcap = 0, ccap = 0;
    skip_nl(&p);
    while (cur(&p)->kind != T_EOF) {
        if (cur(&p)->kind == T_GRAB) {
            Token *gt = adv(&p);
            Token *name = expect(&p, T_IDENT);
            char *from=NULL,*as=NULL,*lang=NULL; bool selective=false;
            if (accept(&p, T_WITH)) { lang = parse_string_lit(&p); }
            if (accept(&p, T_FROM)) { from = parse_string_lit(&p); }
            if (accept(&p, T_AS)) { as = expect(&p, T_IDENT)->text; }
            if (cur(&p)->kind == T_LBRACE) { selective=true; /* skip { names } for now */ 
                adv(&p); while(cur(&p)->kind!=T_RBRACE && cur(&p)->kind!=T_EOF){ adv(&p); } accept(&p,T_RBRACE);
            }
            if (lang && !strcmp(lang,"c")) {
                grab_c_header(&prog,&fcap,&ccap,name->text,from,as);
            } else if (lang) {
                fprintf(stderr, "%s:%d:%d: error: language '%s' is not supported by this zc build yet (only \"c\" is supported now)\n", file, gt->line, gt->col, lang);
                exit(1);
            } else {
                /* local zarc module grab: merge another .zrc file */
                const char *mname = from ? from : name->text;
                char mp[4096];
                if (strchr(mname,'/') || strstr(mname,".zrc")) snprintf(mp,sizeof mp,"%s",mname);
                else snprintf(mp,sizeof mp,"%s.zrc", mname);
                /* resolve relative to current file */
                char full[4096];
                if (mp[0]=='/') snprintf(full,sizeof full,"%s",mp);
                else {
                    const char *slash = strrchr(file,'/');
                    if (slash) { size_t dl=(size_t)(slash-file+1); memcpy(full,file,dl); full[dl]=0; strncat(full,mp,sizeof full-strlen(full)-1); }
                    else snprintf(full,sizeof full,"%s",mp);
                }
                FILE *mf=fopen(full,"rb");
                if(!mf){ fprintf(stderr,"%s:%d:%d: error: cannot open module '%s' (%s)\n", file,gt->line,gt->col,mname,full); exit(1); }
                fseek(mf,0,SEEK_END); long mn=ftell(mf); fseek(mf,0,SEEK_SET);
                char *ms=xmalloc((size_t)mn+1); fread(ms,1,(size_t)mn,mf); ms[mn]=0; fclose(mf);
                TokenList mt = lex(ms, full, 1, 1);
                Program mp2 = parse(mt, ms, full);
                /* merge (skip duplicate mains) */
                for(int i=0;i<mp2.nfuncs;i++){
                    if(!strcmp(mp2.funcs[i]->name,"main")) continue;
                    bool dup=false; for(int j=0;j<prog.nfuncs;j++) if(!strcmp(prog.funcs[j]->name, mp2.funcs[i]->name)) {dup=true; break;}
                    if(!dup) add_func(&prog, mp2.funcs[i], &fcap);
                }
                for(int i=0;i<mp2.nclasses;i++){
                    bool dup=false; for(int j=0;j<prog.nclasses;j++) if(!strcmp(prog.classes[j]->name, mp2.classes[i]->name)) {dup=true; break;}
                    if(!dup) add_class(&prog, mp2.classes[i], &ccap);
                }
                for(int i=0;i<mp2.ncheaders;i++){ prog.cheaders=xrealloc(prog.cheaders,(size_t)(prog.ncheaders+1)*sizeof(char*)); prog.cheaders[prog.ncheaders++]=mp2.cheaders[i]; }
            }
            (void)selective;
            if (cur(&p)->kind != T_EOF && cur(&p)->kind != T_NEWLINE) { char d[128]; describe(cur(&p),d,sizeof d); perr(&p,cur(&p),"expected end of line, found %s",d); }
            skip_nl(&p);
            continue;
        }
        bool is_pub=false,is_ship=false;
        if (cur(&p)->kind==T_PUB){ is_pub=true; adv(&p); }
        if (cur(&p)->kind==T_SHIP){ is_ship=true; adv(&p); }
        Token *name = expect(&p, T_IDENT);
        expect(&p, T_COLONCOLON);
        if (cur(&p)->kind == T_CLASS) {
            Class *c = parse_class(&p, name);
            add_class(&prog,c,&ccap);
        } else if (cur(&p)->kind == T_EXTERN) {
            adv(&p);
            Func *f = new_func(name);
            f->is_extern = true; f->is_pub = is_pub;
            if (cur(&p)->kind == T_STRING) { f->c_name = parse_string_lit(&p); }
            expect(&p, T_LPAREN);
            /* parse extern params (names optional) */
            skip_nl(&p);
            if (!accept(&p, T_RPAREN)) {
                for (;;) {
                    skip_nl(&p);
                    /* could be "name: type" or just "type" */
                    if (cur(&p)->kind == T_IDENT && at(&p,1)->kind == T_COLON) {
                        Token *pn = adv(&p); adv(&p); Ty ty = parse_type(&p);
                        f->params = xrealloc(f->params,(size_t)(f->nparams+1)*sizeof(Param));
                        f->params[f->nparams++] = (Param){xstrdup(pn->text), ty, pn->line, pn->col};
                    } else {
                        Ty ty = parse_type(&p);
                        char an[32]; snprintf(an,sizeof an,"a%d", f->nparams);
                        f->params = xrealloc(f->params,(size_t)(f->nparams+1)*sizeof(Param));
                        f->params[f->nparams++] = (Param){xstrdup(an), ty, cur(&p)->line, cur(&p)->col};
                        /* maybe unnamed param had name before? */
                    }
                    skip_nl(&p);
                    if (accept(&p, T_COMMA)) continue;
                    expect(&p, T_RPAREN); break;
                }
            }
            if (accept(&p, T_ARROW)) f->ret = parse_type(&p);
            add_func(&prog,f,&fcap);
        } else if (cur(&p)->kind == T_LPAREN) {
            Func *f = parse_func(&p, name);
            f->is_pub = is_pub;
            if (is_ship) f->c_name = xstrdup(name->text); /* ship: unmangled name */
            add_func(&prog,f,&fcap);
        } else {
            perr(&p, cur(&p),
                 "at the top level, write 'name :: (params) { ... }' for a function or 'Name :: class { ... }' for a class (zc %s)",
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
