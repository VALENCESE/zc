/* codegen.c - typed AST -> C11 (plus gcc/clang builtins used by zarc_rt.h) */
#include "zarc.h"

#include <string.h>

static FILE *out;
static const char *g_file;
static int loop_id;

static const char *ctype(Ty t)
{
    switch (t) {
    case TY_VOID: return "void";
    case TY_BOOL: return "bool";
    case TY_INT: return "int64_t";
    case TY_FLOAT: return "double";
    case TY_STR: return "zstr";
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
    switch (e->ty) {
    case TY_INT: fputs("ZP_INT(", out); break;
    case TY_FLOAT: fputs("ZP_FLT(", out); break;
    case TY_BOOL: fputs("ZP_BOOL(", out); break;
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
    case E_INTERP:
        fprintf(out, "zarc_interp(%d, (zpart[]){", e->nargs);
        for (int i = 0; i < e->nargs; i++) {
            if (i) fputs(", ", out);
            part(e->args[i]);
        }
        fputs("})", out);
        break;
    case E_IDENT:
        fprintf(out, "v_%s", e->name);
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
        } else {
            fprintf(out, "zrc_%s(", e->name);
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
        if (e->lhs->ty == TY_STR && (e->op == T_EQEQ || e->op == T_NEQ)) {
            fputs(e->op == T_NEQ ? "(!zarc_str_eq(" : "zarc_str_eq(", out);
            expr(e->lhs);
            fputs(", ", out);
            expr(e->rhs);
            fputs(e->op == T_NEQ ? "))" : ")", out);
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
    }
}

static void stmt(const Stmt *s, int lvl);

static void block(const Stmt *blk, int lvl)
{
    fputs("{\n", out);
    for (const Stmt *s = blk->body; s; s = s->next) stmt(s, lvl + 1);
    indent(lvl);
    fputc('}', out);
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
        indent(lvl);
        fprintf(out, "v_%s = ", s->name);
        if (s->op == T_EQ) {
            expr(s->expr);
        } else if (s->ty == TY_INT) {
            fprintf(out, "%s(v_%s, ", int_fn(s->op), s->name);
            expr(s->expr);
            fputc(')', out);
        } else {
            fprintf(out, "v_%s %s (", s->name, c_op(s->op));
            expr(s->expr);
            fputc(')', out);
        }
        fputs(";\n", out);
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
    case S_RETURN:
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
    fprintf(out, "%s zrc_%s(", ctype(f->ret), f->name);
    if (f->nparams == 0) fputs("void", out);
    for (int i = 0; i < f->nparams; i++) {
        if (i) fputs(", ", out);
        fprintf(out, "const %s v_%s", ctype(f->params[i].ty), f->params[i].name);
    }
    fputc(')', out);
}

void codegen(Program *p, FILE *o)
{
    out = o;
    g_file = p->file;
    loop_id = 0;

    fprintf(out, "/* generated by zc %s from %s - do not edit */\n", ZARC_VERSION, p->file);
    fputs("#include \"zarc_rt.h\"\n\n", out);

    for (int i = 0; i < p->nfuncs; i++) {
        signature(p->funcs[i]);
        fputs(";\n", out);
    }
    fputc('\n', out);

    for (int i = 0; i < p->nfuncs; i++) {
        signature(p->funcs[i]);
        fputc(' ', out);
        block(p->funcs[i]->body, 0);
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
