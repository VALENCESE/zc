/* codegen.c - typed AST -> C11 (plus gcc/clang builtins used by zarc_rt.h)
 *
 * A class becomes a C struct named Z_<Class> with fields f_<name>. A method becomes a function
 * zrc_<Class>_<method> whose first parameter is a pointer to the object (v_self), and inside a
 * method the name "self" is written as (*v_self).
 */
#include "zarc.h"

#include <string.h>

static FILE *out;
static const char *g_file;
static int loop_id;

typedef struct { const Stmt *s; } DeferItem;
static DeferItem defer_stack[1024];
static int defer_sp = 0;
static int defer_marks[256];
static int defer_mark_sp = 0;
static int in_func = 0;

static const char *ctype(Ty t)
{
    static char bufs[16][256];
    static int bi;
    switch (t->kind) {
    case K_VOID: return "void";
    case K_BOOL: return "bool";
    case K_INT: return "int64_t";
    case K_FLOAT: return "double";
    case K_STR: return "zstr";
    case K_CCHAR: return "char";
    case K_CLASS: {
        char *b = bufs[bi++ & 15];
        snprintf(b, 256, "Z_%s", t->name);
        return b;
    }
    case K_PTR: {
        char *b = bufs[bi++ & 15];
        if (t->inner && t->inner->kind == K_VOID) { snprintf(b,256,"void*"); return b; }
        snprintf(b, 256, "%s*", ctype(t->inner ? t->inner : TY_VOID));
        return b;
    }
    case K_OPT: {
        /* nullable pointer or sentinel struct; for pointers/str keep pointer, else boxed */
        if (t->inner && (t->inner->kind == K_PTR || t->inner->kind == K_STR || t->inner->kind == K_CLASS)) {
            return ctype(t->inner);
        }
        char *b = bufs[bi++ & 15];
        snprintf(b,256,"zopt_%s", t->inner? (t->inner->kind==K_INT?"int":t->inner->kind==K_FLOAT?"float":t->inner->kind==K_BOOL?"bool":"int") : "int");
        return b;
    }
    }
    return "void";
}

static void indent(int n)
{
    for (int i = 0; i < n; i++) fputs("    ", out);
}

static void c_string(const char *s, size_t n)
{
    fputc('"', out);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"': fputs("\\\"", out); break;
        case '\\': fputs("\\\\", out); break;
        case '\n': fputs("\\n", out); break;
        case '\t': fputs("\\t", out); break;
        case '\r': fputs("\\r", out); break;
        case '?': fputs("\\?", out); break;
        default:
            if (c < 32 || c >= 127) fprintf(out, "\\%03o", c);
            else fputc(c, out);
        }
    }
    fputc('"', out);
}

static void expr(const Expr *e);

/* One part of a print/interpolation list. */
static void part(const Expr *e)
{
    if (e->kind == E_STR) {
        fputs("ZP_LIT(", out);
        c_string(e->sval, e->slen);
        fprintf(out, ", %zu)", e->slen);
        return;
    }
    switch (e->ty->kind) {
    case K_INT: fputs("ZP_INT(", out); break;
    case K_FLOAT: fputs("ZP_FLT(", out); break;
    case K_BOOL: fputs("ZP_BOOL(", out); break;
    default: fputs("ZP_STR(", out); break;
    }
    expr(e);
    fputc(')', out);
}

static void float_lit(double v)
{
    char buf[64];
    snprintf(buf, sizeof buf, "%.17g", v);
    fputs(buf, out);
    if (!strpbrk(buf, ".eEn")) fputs(".0", out); /* 'n' covers inf/nan, never produced by the lexer */
}

static const char *int_fn(TokKind op)
{
    switch (op) {
    case T_PLUS: case T_PLUSEQ: return "zarc_add";
    case T_MINUS: case T_MINUSEQ: return "zarc_sub";
    case T_STAR: case T_STAREQ: return "zarc_mul";
    case T_SLASH: case T_SLASHEQ: return "zarc_div";
    default: return "zarc_mod";
    }
}

static const char *c_op(TokKind op)
{
    switch (op) {
    case T_PLUS: case T_PLUSEQ: return "+";
    case T_MINUS: case T_MINUSEQ: return "-";
    case T_STAR: case T_STAREQ: return "*";
    case T_SLASH: case T_SLASHEQ: return "/";
    case T_PERCENT: case T_PERCENTEQ: return "%";
    case T_EQEQ: return "==";
    case T_NEQ: return "!=";
    case T_LT: return "<";
    case T_LE: return "<=";
    case T_GT: return ">";
    case T_GE: return ">=";
    case T_AND: return "&&";
    case T_OR: return "||";
    default: return "?";
    }
}

/* Can we take the address of this expression? (a variable, or a field of one) */
static bool is_lvalue(const Expr *e)
{
    return e->kind == E_IDENT || (e->kind == E_FIELD && is_lvalue(e->lhs));
}

static void ctor(const Expr *e)
{
    const Class *c = e->cls;
    fprintf(out, "((Z_%s){", c->name);
    for (int i = 0; i < c->nfields; i++) {
        const Field *f = &c->fields[i];
        const Expr *val = f->def;
        for (int a = 0; a < e->nargs; a++)
            if (e->argnames && e->argnames[a] && !strcmp(e->argnames[a], f->name)) val = e->args[a];
        fprintf(out, "%s.f_%s = ", i ? ", " : "", f->name);
        expr(val);
    }
    fputs("})", out);
}

static void expr(const Expr *e)
{
    switch (e->kind) {
    case E_INT:
        if (e->ty == TY_FLOAT) fprintf(out, "((double)%lld)", (long long)e->ival);
        else fprintf(out, "INT64_C(%lld)", (long long)e->ival);
        break;
    case E_FLOAT:
        float_lit(e->fval);
        break;
    case E_BOOL:
        fputs(e->bval ? "true" : "false", out);
        break;
    case E_STR:
        fputs("ZSTR(", out);
        c_string(e->sval, e->slen);
        fprintf(out, ", %zu)", e->slen);
        break;
    case E_NIL:
        fputs("NULL", out);
        break;
    case E_INTERP:
        fprintf(out, "zarc_interp(%d, (zpart[]){", e->nargs);
        for (int i = 0; i < e->nargs; i++) {
            if (i) fputs(", ", out);
            part(e->args[i]);
        }
        fputs("})", out);
        break;
    case E_IDENT:
        if (!strcmp(e->name, "self")) fputs("(*v_self)", out);
        else fprintf(out, "v_%s", e->name);
        break;
    case E_FIELD:
        fputc('(', out);
        expr(e->lhs);
        fprintf(out, ").f_%s", e->name);
        break;
    case E_CALL:
        if (e->builtin == BI_PRINT) {
            if (e->nargs == 0) {
                fputs("zarc_print(0, NULL)", out);
            } else {
                fprintf(out, "zarc_print(%d, (zpart[]){", e->nargs * 2 - 1);
                for (int i = 0; i < e->nargs; i++) {
                    if (i) fputs(", ZP_LIT(\" \", 1), ", out);
                    part(e->args[i]);
                }
                fputs("})", out);
            }
        } else if (e->builtin == BI_TAUT) {
            fputs("((", out);
            expr(e->args[0]);
            fputs(") ? true : zarc_taut_fail(", out);
            c_string(e->src_text, strlen(e->src_text));
            fputs(", ", out);
            c_string(g_file, strlen(g_file));
            fprintf(out, ", %d, ", e->line);
            if (e->nargs == 2) expr(e->args[1]);
            else fputs("ZSTR(\"\", 0)", out);
            fputs("))", out);
        } else if (e->builtin == BI_CTOR) {
            ctor(e);
        } else if (e->recv) { /* method call: pass a pointer to the receiver */
            const Class *c = e->fn->owner;
            fprintf(out, "zrc_%s_%s(", c->name, e->name);
            if (is_lvalue(e->recv)) {
                fputs("&(", out);
                expr(e->recv);
                fputc(')', out);
            } else { /* a temporary value: give it an address to live at */
                fprintf(out, "(Z_%s[]){", c->name);
                expr(e->recv);
                fputc('}', out);
            }
            for (int i = 0; i < e->nargs; i++) {
                fputs(", ", out);
                expr(e->args[i]);
            }
            fputc(')', out);
        } else {
            if (e->fn && e->fn->is_extern) {
                fprintf(out, "%s(", e->fn->c_name ? e->fn->c_name : e->name);
            } else {
                fputs("zrc_", out);
                for (const char *q=e->name; *q; q++) fputc(*q=='.'?'_':*q, out);
                fputc('(', out);
            }
            for (int i = 0; i < e->nargs; i++) {
                if (i) fputs(", ", out);
                expr(e->args[i]);
            }
            fputc(')', out);
        }
        break;
    case E_UNARY:
        if (e->op == T_NOT) {
            fputs("(!(", out);
            expr(e->lhs);
            fputs("))", out);
        } else if (e->op == T_QUESTION) {
            /* postfix ? - placeholder: just emit value (real error/opt unwrapping TODO) */
            expr(e->lhs);
        } else if (e->ty == TY_INT) {
            fputs("zarc_neg(", out);
            expr(e->lhs);
            fputc(')', out);
        } else {
            fputs("(-(", out);
            expr(e->lhs);
            fputs("))", out);
        }
        break;
    case E_BINARY:
        if (e->op == T_QUESTION) {
            /* ?: elvis - simple C ternary using nil/NULL check; works for pointers/opts */
            fputs("({ __auto_type _zv = ", out);
            expr(e->lhs);
            fputs("; _zv ? _zv : (", out);
            expr(e->rhs);
            fputs("); })", out);
        } else if (e->op == T_IS) {
            fputs("((", out); expr(e->lhs); fputs(") == (", out); expr(e->rhs); fputs("))", out);
        } else if (e->lhs->ty == TY_STR && (e->op == T_EQEQ || e->op == T_NEQ)) {
            fputs(e->op == T_NEQ ? "(!zarc_str_eq(" : "zarc_str_eq(", out);
            expr(e->lhs);
            fputs(", ", out);
            expr(e->rhs);
            fputs(e->op == T_NEQ ? "))" : ")", out);
        } else if (e->lhs->ty && e->lhs->ty->kind == K_PTR && (e->op == T_EQEQ || e->op == T_NEQ)) {
            fputs("((", out); expr(e->lhs); fprintf(out, ") %s (", c_op(e->op)); expr(e->rhs); fputs("))", out);
        } else if (e->lhs->ty && e->lhs->ty->kind == K_OPT && (e->op == T_EQEQ || e->op == T_NEQ)) {
            fputs("((", out); expr(e->lhs); fprintf(out, ") %s (", c_op(e->op)); expr(e->rhs); fputs("))", out);
        } else if (e->ty == TY_INT) { /* checked int arithmetic */
            fprintf(out, "%s(", int_fn(e->op));
            expr(e->lhs);
            fputs(", ", out);
            expr(e->rhs);
            fputc(')', out);
        } else {
            fputs("((", out);
            expr(e->lhs);
            fprintf(out, ") %s (", c_op(e->op));
            expr(e->rhs);
            fputs("))", out);
        }
        break;
    case E_CAST:
        fprintf(out, "((%s)(", ctype(e->cast_to));
        expr(e->lhs);
        fputs("))", out);
        break;
    case E_INDEX:
        fputc('(', out); expr(e->lhs); fputs(")[", out); expr(e->index); fputc(']', out); break;
    case E_ARRAY: {
        /* C compound literal; type may be unknown here so emit as int64_t[] fallback */
        const char *et = (e->ty && e->ty->kind==K_PTR && e->ty->inner)? ctype(e->ty->inner) : "int64_t";
        fprintf(out, "((%s[]){", et);
        for(int i=0;i<e->nargs;i++){ if(i) fputs(", ",out); expr(e->args[i]); }
        fputs("})", out);
        break;
    }
    case E_ADDR:
        fputs("(&(", out); expr(e->lhs); fputs("))", out); break;
    case E_DEREF:
        fputs("(*(", out); expr(e->lhs); fputs("))", out); break;
    }
}

static void stmt(const Stmt *s, int lvl);

static void emit_defer_to(int mark, int lvl)
{
    for (int i = defer_sp - 1; i >= mark; i--) {
        const Stmt *d = defer_stack[i].s;
        indent(lvl);
        if (d->expr->kind == E_CALL) {
            /* emit as statement expr */
            if (d->expr->ty != TY_VOID) fputs("(void)", out);
            expr(d->expr);
            fputs(";\n", out);
        } else {
            if (d->expr->ty != TY_VOID) fputs("(void)", out);
            expr(d->expr);
            fputs(";\n", out);
        }
    }
}

static void block(const Stmt *blk, int lvl)
{
    fputs("{\n", out);
    int mark = defer_sp;
    if (defer_mark_sp < 256) defer_marks[defer_mark_sp++] = mark;
    for (const Stmt *s = blk->body; s; s = s->next) stmt(s, lvl + 1);
    emit_defer_to(mark, lvl + 1);
    defer_sp = mark;
    if (defer_mark_sp > 0) defer_mark_sp--;
    indent(lvl);
    fputc('}', out);
}

static void assign(const Stmt *s, int lvl)
{
    indent(lvl);
    if (s->target) expr(s->target);
    else fprintf(out, "v_%s", s->name);
    fputs(" = ", out);
    if (s->op == T_EQ) {
        expr(s->expr);
    } else if (s->ty == TY_INT) {
        fprintf(out, "%s(", int_fn(s->op));
        if (s->target) expr(s->target);
        else fprintf(out, "v_%s", s->name);
        fputs(", ", out);
        expr(s->expr);
        fputc(')', out);
    } else {
        if (s->target) expr(s->target);
        else fprintf(out, "v_%s", s->name);
        fprintf(out, " %s (", c_op(s->op));
        expr(s->expr);
        fputc(')', out);
    }
    fputs(";\n", out);
}

static void stmt(const Stmt *s, int lvl)
{
    switch (s->kind) {
    case S_DECL:
        indent(lvl);
        fprintf(out, "%s%s v_%s = ", s->is_mut ? "" : "const ", ctype(s->ty), s->name);
        expr(s->expr);
        fputs(";\n", out);
        break;
    case S_ASSIGN:
        assign(s, lvl);
        break;
    case S_EXPR:
        indent(lvl);
        if (s->expr->ty != TY_VOID) fputs("(void)", out);
        expr(s->expr);
        fputs(";\n", out);
        break;
    case S_IF:
        indent(lvl);
        fputs("if (", out);
        expr(s->expr);
        fputs(") ", out);
        block(s->body, lvl);
        for (const Stmt *rest = s->els; rest;) {
            fputs(" else ", out);
            if (rest->kind == S_IF) {
                fputs("if (", out);
                expr(rest->expr);
                fputs(") ", out);
                block(rest->body, lvl);
                rest = rest->els;
            } else {
                block(rest, lvl);
                rest = NULL;
            }
        }
        fputc('\n', out);
        break;
    case S_WHILE:
        indent(lvl);
        fputs("while (", out);
        expr(s->expr);
        fputs(") ", out);
        block(s->body, lvl);
        fputc('\n', out);
        break;
    case S_LOOP:
        indent(lvl);
        fputs("for (;;) ", out);
        block(s->body, lvl);
        fputc('\n', out);
        break;
    case S_FOR: {
        int id = loop_id++;
        indent(lvl);
        fputs("{\n", out);
        indent(lvl + 1);
        fprintf(out, "const int64_t zl_end%d = ", id);
        expr(s->to);
        fputs(";\n", out);
        indent(lvl + 1);
        fprintf(out, "for (int64_t v_%s = ", s->name);
        expr(s->expr);
        fprintf(out, "; v_%s %s zl_end%d; v_%s++) ", s->name, s->inclusive ? "<=" : "<", id,
                s->name);
        block(s->body, lvl + 1);
        fputc('\n', out);
        indent(lvl);
        fputs("}\n", out);
        break;
    }
    case S_DEFER:
        if (defer_sp < 1024) { defer_stack[defer_sp++].s = s; }
        break;
    case S_FAIL:
        indent(lvl);
        /* minimal: print and exit for now */
        fputs("{ fflush(stdout); fprintf(stderr, \"zarc: fail\\n\"); exit(1); }\n", out);
        break;
    case S_RETURN:
        /* run defers for this function scope (all) */
        emit_defer_to(0, lvl);
        indent(lvl);
        if (s->expr) {
            fputs("return ", out);
            expr(s->expr);
            fputs(";\n", out);
        } else {
            fputs("return;\n", out);
        }
        break;
    case S_BREAK:
        indent(lvl);
        fputs("break;\n", out);
        break;
    case S_CONTINUE:
        indent(lvl);
        fputs("continue;\n", out);
        break;
    case S_BLOCK:
        indent(lvl);
        block(s, lvl);
        fputc('\n', out);
        break;
    case S_SET:
        break; /* resolved by the checker */
    }
}

static void signature(const Func *f)
{
    if (f->owner) {
        fprintf(out, "%s zrc_%s_%s(%sZ_%s *v_self", ctype(f->ret), f->owner->name, f->name,
                f->self_mut ? "" : "const ", f->owner->name);
        for (int i = 0; i < f->nparams; i++)
            fprintf(out, ", const %s v_%s", ctype(f->params[i].ty), f->params[i].name);
        fputc(')', out);
        return;
    }
    fprintf(out, "%s zrc_%s(", ctype(f->ret), f->name);
    if (f->nparams == 0) fputs("void", out);
    for (int i = 0; i < f->nparams; i++) {
        if (i) fputs(", ", out);
        fprintf(out, "const %s v_%s", ctype(f->params[i].ty), f->params[i].name);
    }
    fputc(')', out);
}

/* A struct that holds another class by value must be defined after it. */
static void emit_class(Class *c)
{
    if (c->mark) return;
    c->mark = 1;
    for (int i = 0; i < c->nfields; i++)
        if (c->fields[i].ty->kind == K_CLASS) emit_class(c->fields[i].ty->cls);
    fprintf(out, "typedef struct Z_%s {\n", c->name);
    for (int i = 0; i < c->nfields; i++)
        fprintf(out, "    %s f_%s;\n", ctype(c->fields[i].ty), c->fields[i].name);
    fprintf(out, "} Z_%s;\n\n", c->name);
}

void codegen(Program *p, FILE *o)
{
    out = o;
    g_file = p->file;
    loop_id = 0;

    fprintf(out, "/* generated by zc %s from %s - do not edit */\n", ZARC_VERSION, p->file);
    fputs("#include \"zarc_rt.h\"\n", out);
    for(int i=0;i<p->ncheaders;i++) fprintf(out, "#include \"%s\"\n", p->cheaders[i]);
    fputc('\n', out);

    for (int i = 0; i < p->nclasses; i++) emit_class(p->classes[i]);

    for (int i = 0; i < p->nfuncs; i++) {
        if (p->funcs[i]->is_extern) continue;
        signature(p->funcs[i]);
        fputs(";\n", out);
    }
    for (int i = 0; i < p->nclasses; i++)
        for (int a = 0; a < p->classes[i]->nmethods; a++) {
            signature(p->classes[i]->methods[a]);
            fputs(";\n", out);
        }
    fputc('\n', out);

    for (int i = 0; i < p->nfuncs; i++) {
        if (p->funcs[i]->is_extern) continue;
        signature(p->funcs[i]);
        fputc(' ', out);
        block(p->funcs[i]->body, 0);
        fputs("\n\n", out);
    }
    for (int i = 0; i < p->nclasses; i++)
        for (int a = 0; a < p->classes[i]->nmethods; a++) {
            signature(p->classes[i]->methods[a]);
            fputc(' ', out);
            block(p->classes[i]->methods[a]->body, 0);
            fputs("\n\n", out);
        }

    const Func *m = NULL;
    for (int i = 0; i < p->nfuncs; i++)
        if (!strcmp(p->funcs[i]->name, "main")) m = p->funcs[i];
    fputs("int main(void)\n{\n", out);
    if (m && m->ret == TY_INT) fputs("    return (int)zrc_main();\n", out);
    else fputs("    zrc_main();\n    return 0;\n", out);
    fputs("}\n", out);
}
