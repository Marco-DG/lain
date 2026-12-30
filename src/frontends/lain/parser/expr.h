#ifndef PARSER_EXPR_H
#define PARSER_EXPR_H

#include "../parser.h"

// expression entry
// A pattern binds a variant's fields by position (`Rect(w, h)`); a field name in one (`Rect(h: y)`)
// would be read by position and bind the wrong field, so it is refused (nc1).
static void pattern_refuse_names(Parser *parser, Expr *p) {
    if (!p) return;
    if (p->kind == EXPR_RANGE) { pattern_refuse_names(parser, p->as.range_expr.start); pattern_refuse_names(parser, p->as.range_expr.end); return; }
    if (p->kind != EXPR_CALL) return;
    for (ExprList *a = p->as.call_expr.args; a; a = a->next) {
        if (a->name) {
            fprintf(stderr, "[E100] Error Ln %li, Col %li: a pattern binds a variant's fields by position: "
                    "`%.*s:` names a field, which only a construction does. Write the bindings in the "
                    "fields' order.\n", (long)(a->expr ? a->expr->line : p->line),
                    (long)(a->expr ? a->expr->col : p->col), (int)a->name->length, a->name->name);
            parser_show_line((long)(a->expr ? a->expr->line : p->line), (long)(a->expr ? a->expr->col : p->col));
            exit(1);
        }
        pattern_refuse_names(parser, a->expr);
    }
}

Expr *parse_expr(Arena *arena, Parser *parser);

// sub‑levels
Expr *parse_binary_expr(Arena *arena, Parser *parser, int precedence);
Expr *parse_unary_expr(Arena *arena, Parser *parser);
Expr *parse_primary_expr(Arena *arena, Parser *parser);

// `x else panic(...)` detection — defined below parse_unary_expr, used by parse_expr.
static bool expr_is_panic_call(Expr *e);

Expr *parse_expr(Arena* arena, Parser* parser)
{
    isize expr_line = parser->line;
    isize expr_col  = parser->column;
    Expr *result = parse_binary_expr(arena, parser, 0);

    // Postfix `else <arm>` — the recoverable-error handler. Lowest precedence, so
    // `a + b else c` is `(a + b) else c`. A trailing `else` in expression position
    // always belongs to the expression: `if`/`else` statement attachment happens
    // in the statement parser after a brace block, never mid-expression.
    while (parser_match(TOKEN_KEYWORD_ELSE)) {
        parser_advance();
        // `else return X` — on failure, return X from the enclosing function.
        bool is_ret = false;
        if (parser_match(TOKEN_KEYWORD_RETURN)) { is_ret = true; parser_advance(); }
        // A bare `else return` leaves a function with no result, as a bare `return` does (er2): nothing that can
        // begin a value follows it. Sema owes the rest: E012 where the function has a result.
        TokenKind nk = parser->token.kind;
        bool bare = is_ret && (nk == TOKEN_EOL || nk == TOKEN_EOF || nk == TOKEN_R_BRACE || nk == TOKEN_L_BRACE ||
                               nk == TOKEN_R_PAREN || nk == TOKEN_R_BRACKET || nk == TOKEN_COMMA);
        Expr *arm = bare ? NULL : parse_binary_expr(arena, parser, 0);
        result = expr_else(arena, result, arm, !is_ret && expr_is_panic_call(arm));
        result->as.else_expr.arm_is_return = is_ret;
    }

    if (result) {
        result->line = expr_line;
        result->col  = expr_col;
    }
    return result;
}

// <expr> <op> <expr>
Expr *parse_binary_expr(Arena *arena, Parser *parser, int precedence) {
    Expr *left = parse_unary_expr(arena, parser);

    // Postfix `as` casts after the operand, left-associative (spec 08): `a as u16 as i32` is
    // `(a as u16) as i32`. This took ONE cast, so a second `as` ended the expression and was refused
    // as "Expected ';' or newline". Each cast here binds tighter than any binary operator, so the
    // operand of `+` in `a + b as u8` is `b as u8`.
    while (parser_match(TOKEN_KEYWORD_AS)) {
        parser_advance();
        // F3.5 tier marker immediately after `as` (before the type). `?T`/`|`-union
        // never start a type here (`?T` is retired; a union `|` only follows a type),
        // so this is unambiguous.
        CastKind ck = CAST_PROVEN;
        if      (parser_match(TOKEN_QUESTION)) { ck = CAST_CHECKED;    parser_advance(); }
        else if (parser_match(TOKEN_PERCENT))  { ck = CAST_WRAPPING;   parser_advance(); }
        else if (parser_match(TOKEN_PIPE))     { ck = CAST_SATURATING; parser_advance(); }
        bool owned = parser_match(TOKEN_KEYWORD_MOV);
        if (owned) parser_advance();
        Type *target = parse_type(arena, parser);
        if (owned) {
            if (target->kind != TYPE_POINTER && target->kind != TYPE_SLICE && target->kind != TYPE_SIMPLE &&
                !(target->kind == TYPE_ARRAY && target->array_len < 0))         // `T[]`, or a length the checker knows
                parser_error("`as mov` makes an owned value of a raw pointer (`p as mov *T`), of a slice (`s as mov T[]`) or of a scalar");
            target = type_move(arena, target);
        }
        Expr *operand = left;
        left = expr_cast(arena, left, target);
        left->as.cast_expr.kind = ck;
        // A cast is where its operand is. It had no position, and only the outermost node of an
        // expression gets one, so `x as u8[] + 100` reported its E012 at Ln 0 (M13), while
        // `(x as u8[]) + 100` and `x as u8[]` alone were placed.
        left->line = operand->line; left->col = operand->col;
    }

    while (true) {
        TokenKind op = parser->token.kind;

        // `&&` and `||` are C's spellings. Lain's are `and` and `or`, and the C ones used to
        // lex as TWO tokens — `a == 2 && b == 1` parsed as `(a == 2) & (&b == 1)`, an
        // address-of, and was refused as "incompatible operand types '*u8' and 'i32'" at
        // Ln 0. Say what was meant, where it was written.
        if (op == TOKEN_AMPERSAND_AMPERSAND)
            _parser_expect(parser, true, "`&&` is not an operator in Lain: logical AND is spelled `and`");
        if (op == TOKEN_PIPE_PIPE)
            _parser_expect(parser, true, "`||` is not an operator in Lain: logical OR is spelled `or`");

        int prec = get_precedence(op);
        if (prec < precedence) break;

        // The OPERATOR's position, as C compilers report it. A sub-expression had none: only
        // the whole expression and identifiers were stamped, so every diagnostic about an
        // inner operation said Ln 0.
        isize op_line = parser->line, op_col = parser->column;
        parser_advance();  // consume this operator
        // `in`'s right side, a range's bounds included, binds at the SHIFT level, as Annex A writes
        // it. That was prec(in) + 1 while `in` sat just below the shifts; with the bitwise
        // operators now between them, prec + 1 would let a bound swallow `&`, `^` and `|`.
        int rprec = op == TOKEN_KEYWORD_IN ? get_precedence(TOKEN_SHIFT_LEFT) : prec + 1;
        Expr *right = parse_binary_expr(arena, parser, rprec);
        // `x in lo..hi` / `x in lo..=hi`: membership in a RANGE (DECIDE-X, I.77). The range binds
        // tighter than the comparison, its bounds as tightly as an additive operand: `x in 0..n + 1`
        // is `x in 0..(n + 1)`. A range is not a value, so it exists only on the right of `in`
        // (and in `for` headers, slices and comprehensions).
        if (op == TOKEN_KEYWORD_IN && (parser_match(TOKEN_DOT_DOT) || parser_match(TOKEN_DOT_DOT_EQUAL))) {
            bool inclusive = parser->token.kind == TOKEN_DOT_DOT_EQUAL;
            isize r_line = right->line, r_col = right->col;
            parser_advance();
            Expr *hi = parse_binary_expr(arena, parser, rprec);
            right = expr_range(arena, right, hi, inclusive);
            right->line = r_line; right->col = r_col;
        }
        left = expr_binary(arena, op, left, right);
        left->line = op_line; left->col = op_col;
        // (A cast after a binary sub-expression was handled here too, without the `?`/`%`/`|` tier
        // marker. With the loop above, every `as` is taken by the operand before it, so this was
        // reached only when a SECOND cast had ended the right operand early: `a + b as u16 as i32`
        // became `(a + (b as u16)) as i32`.)
    }

    return left;
}


// <op> <expr>
static Expr *parse_unary_expr_inner(Arena* arena, Parser* parser);
Expr *parse_unary_expr(Arena* arena, Parser* parser)
{
    // A unary node takes the position of its first token (see the binary loop's note).
    isize u_line = parser->line, u_col = parser->column;
    if (parser_match(TOKEN_AMPERSAND_AMPERSAND))
        _parser_expect(parser, true, "`&&` is not an operator in Lain: logical AND is spelled `and`");
    Expr *e = parse_unary_expr_inner(arena, parser);
    if (e && e->line == 0) { e->line = u_line; e->col = u_col; }
    return e;
}
static Expr *parse_unary_expr_inner(Arena* arena, Parser* parser)
{
    // `old e` inside `ensures`: the entry value of e, binding as a unary operator (`old c.pos + 1`
    // is `(old c.pos) + 1`). Outside `ensures`, `old` is an ordinary identifier.
    if (parser->in_requires > 0 && parser_is_word(parser, "old")) {
        Lexer fork = *parser->lexer;
        Token nx = lexer_next(&fork);
        if (nx.kind == TOKEN_IDENTIFIER || nx.kind == TOKEN_L_PAREN) {
            fprintf(stderr, "[E142] Error Ln %li, Col %li: `old e` names a function's entry value, so it is written "
                    "only inside `ensures`; in `requires` every value is the entry value, and in an `invariant` a "
                    "local copy made before the loop names an earlier value\n", parser->line, parser->column);
            parser_show_line(parser->line, parser->column);
            exit(1);
        }
    }
    if (parser->in_ensures > 0 && parser_is_word(parser, "old")) {
        Lexer fork = *parser->lexer;
        Token nx = lexer_next(&fork);
        if (nx.kind == TOKEN_IDENTIFIER || nx.kind == TOKEN_L_PAREN) {
            parser_advance();
            Expr *right = parse_unary_expr(arena, parser);
            return expr_unary(arena, TOKEN_CONTRACT_OLD, right);
        }
    }
    // `forall k in lo..hi: P` (spec 12): a contract's quantifier. `forall` is a contextual word, read
    // so only before a name and `in`; anywhere else it is an ordinary name. P extends as far right
    // as it can. Where a quantifier may stand is sema's to decide (E141 outside a contract).
    if (parser_is_word(parser, "forall")) {
        Lexer fork = *parser->lexer;
        Token nm = lexer_next(&fork), kw = lexer_next(&fork);
        if (nm.kind == TOKEN_IDENTIFIER && kw.kind == TOKEN_KEYWORD_IN) {
            isize fl = parser->line, fc = parser->column;
            parser_advance();                                   // forall
            Id *var = id_bound(arena, name_id(arena, parser->token.length, parser->token.start));
            parser_advance();                                   // the name
            parser_advance();                                   // in
            Expr *lo = parse_expr(arena, parser);
            bool incl = parser_match(TOKEN_DOT_DOT_EQUAL);
            if (!incl && !parser_match(TOKEN_DOT_DOT)) {
                fprintf(stderr, "[E100] Error Ln %li, Col %li: a `forall` ranges over integers, `lo..hi` or `lo..=hi`\n",
                        parser->line, parser->column);
                parser_show_line(parser->line, parser->column);
                exit(1);
            }
            parser_advance();                                   // .. or ..=
            Expr *hi = parse_expr(arena, parser);
            parser_expect(TOKEN_COLON, "Expected ':' after a forall's range, as in `forall k in 0..n: a[k] > 0`");
            parser_advance();
            Expr *body = parse_expr(arena, parser);
            return expr_forall(arena, var, expr_range(arena, lo, hi, incl), body, fl, fc);
        }
    }
    // -, !, ~  (arithmetic/logic unary)
    if (parser_match(TOKEN_MINUS) || parser_match(TOKEN_BANG) || parser_match(TOKEN_TILDE)) {
        TokenKind op = parser->token.kind;
        parser_advance();
        Expr *right = parse_unary_expr(arena, parser);
        return expr_unary(arena, op, right);
    }

    // &expr — address-of (produces a pointer to an array element)
    if (parser_match(TOKEN_AMPERSAND)) {
        parser_advance();
        Expr *right = parse_unary_expr(arena, parser);
        return expr_addr(arena, right);
    }

    // *expr — pointer dereference (safe when ptr in arr proven via in-guard)
    if (parser_match(TOKEN_ASTERISK)) {
        parser_advance();
        Expr *right = parse_unary_expr(arena, parser);
        return expr_deref(arena, right);
    }

    // mov <expr>
    if (parser_match(TOKEN_KEYWORD_MOV)) {
        parser_advance();
        Expr *right = parse_unary_expr(arena, parser);
        return expr_move(arena, right);
    }

    if (parser_match(TOKEN_KEYWORD_VAR)) {
        parser_advance();
        Expr *right = parse_unary_expr(arena, parser);
        return expr_mut(arena, right);
    }

    // try <expr> — propagate a `T | markers` union's markers to the enclosing
    // return. Binds tighter than binary ops so `try f() + 1` is `(try f()) + 1`.
    if (parser_match(TOKEN_KEYWORD_TRY)) {
        parser_advance();
        Expr *right = parse_unary_expr(arena, parser);
        return expr_try(arena, right);
    }

    return parse_primary_expr(arena, parser);
}

// Is `e` a call to the `panic` builtin? Used to tag `x else panic(...)`, whose
// arm aborts and therefore need not yield a value of the payload type.
static bool expr_is_panic_call(Expr *e) {
    if (!e || e->kind != EXPR_CALL) return false;
    Expr *c = e->as.call_expr.callee;
    return c && c->kind == EXPR_IDENTIFIER &&
           c->as.identifier_expr.id->length == 5 &&
           strncmp(c->as.identifier_expr.id->name, "panic", 5) == 0;
}

// literals, identifiers, and parenthesized expressions
// The postfix chain: `.field`, `(call)` and `[index]` in any order, after a primary. It ran only
// after an identifier, so a parenthesized expression took none: `(s).v`, `(a).len`, `(a)[1]` and
// `(*p).v` were E100 "Expected ';'" (I.124, Documentation and Secondary Compiler Worker).
static Expr *parse_postfix_chain(Arena *arena, Parser *parser, Expr *expr, isize line, isize col) {
    // Single postfix loop: handles .field, (call), [index] in any order.
    // Supports chained expressions like p.data[i].val or f(x)[0].name.
    while (true) {
        if (parser_match(TOKEN_DOT)) {
            parser_advance();  // consume '.'
            parser_expect(TOKEN_IDENTIFIER, "Expected identifier after '.'");
            Id *field_id = expr->kind == EXPR_IDENTIFIER          // `m.name`, or a value's field
                         ? name_id_of(arena, expr->as.identifier_expr.id->name, expr->as.identifier_expr.id->length,
                                      parser->token.length, parser->token.start)
                         : id(arena, parser->token.length, parser->token.start);
            parser_advance();
            expr = expr_member(arena, expr, field_id);
            // Each link of a postfix chain takes the chain's first token, as a unary node does.
            // Only the outermost link got one (parse_unary_expr), so an error about an inner
            // one, `std.math` in `std.math.max(1, 2)`, said Ln 0.
            expr->line = line; expr->col = col;

        } else if (parser_match(TOKEN_L_PAREN)) {
            parser_advance(); // consume '('
            ExprList* args = NULL;
            ExprList** args_tail = &args;
            if (!parser_match(TOKEN_R_PAREN)) {
                int written = 0;
                do {
                    // `name: value` names a field (nc1): an identifier directly followed by `:`.
                    // No expression starts that way, so the reading is unambiguous.
                    Id *aname = NULL;
                    if (parser_match(TOKEN_IDENTIFIER)) {
                        Lexer fork = *parser->lexer;
                        Token nx = lexer_next(&fork);
                        while (nx.kind == TOKEN_LINE_COMMENT || nx.kind == TOKEN_MULTILINE_COMMENT) nx = lexer_next(&fork);
                        if (nx.kind == TOKEN_COLON) {
                            aname = id(arena, parser->token.length, parser->token.start);
                            parser_advance();   // the name
                            parser_advance();   // ':'
                        }
                    }
                    Expr *arg = parse_expr(arena, parser);
                    *args_tail = expr_list(arena, arg);
                    if (aname) { (*args_tail)->name = aname; (*args_tail)->order = -(written + 1); }
                    args_tail = &(*args_tail)->next;
                    written++;
                    if (parser_match(TOKEN_COMMA)) parser_advance();
                    else break;
                } while (true);
            }
            parser_expect(TOKEN_R_PAREN, "Expected ')' after function call arguments");
            parser_advance(); // consume ')'
            Expr *callee = expr;
            expr = expr_call(arena, expr, args);
            // A call inside a chain (`G(Quad).Has(x)`) had no position: its diagnostics
            // said "Ln 0, Col 0". It is where its callee is.
            if (callee) { expr->line = callee->line; expr->col = callee->col; }

        } else if (parser_match(TOKEN_L_BRACKET)) {
            parser_advance();  // consume '['
            Expr *idx_expr = NULL;
            Expr *start = NULL;
            Expr *end   = NULL;
            if (parser_match(TOKEN_DOT_DOT)) {
                // "[..end]" – empty start
                parser_advance();  // consume '..'
                end = parse_expr(arena, parser);
            } else {
                start = parse_expr(arena, parser);
                if (parser_match(TOKEN_DOT_DOT)) {
                    // slice: start .. [maybe end]
                    parser_advance();  // consume '..'
                    if (!parser_match(TOKEN_R_BRACKET)) {
                        end = parse_expr(arena, parser);
                    }
                } else {
                    // plain index
                    idx_expr = start;
                }
            }
            parser_expect(TOKEN_R_BRACKET, "Expected ']' after index or slice");
            parser_advance();  // consume ']'
            if (!idx_expr && (start || end)) {
                idx_expr = expr_range(arena, start, end, /*inclusive=*/false);
            }
            expr = expr_index(arena, expr, idx_expr);
            expr->line = line; expr->col = col;

        } else {
            break;
        }
    }
    return expr;
}

Expr *parse_primary_expr(Arena* arena, Parser* parser)
{
    // EXPR_MATCH (case expression)
    if (parser_match(TOKEN_KEYWORD_CASE)) {
        parser_advance();
        // Check for `case &expr` — non-consuming (borrowed) match
        bool is_borrowed = false;
        if (parser_match(TOKEN_AMPERSAND)) {
            is_borrowed = true;
            parser_advance();
        }
        Expr *value = parse_expr(arena, parser);
        
        parser_expect(TOKEN_L_BRACE, "Expected '{' after case expression");
        parser_advance();
        parser_skip_eol();

        ExprMatchCase *first = NULL, **tail = &first;
        ExprList *current_patterns = NULL, **pat_tail = &current_patterns;
        int pending_count = 0;
        isize else_line = 0;   // the `else:` arm's line, once one is seen (see parse_match_stmt)

        while (!parser_match(TOKEN_R_BRACE) && !parser_match(TOKEN_EOF)) {
            if (else_line) {
                char m[160];
                snprintf(m, sizeof m, "`else:` must be the last arm of a `case` (spec 15); the `else:` at "
                         "Ln %li is followed by this arm. Move it to the end.", (long)else_line);
                parser_error(m);
            }
            if (parser_match(TOKEN_KEYWORD_ELSE)) {
                else_line = parser->line;
                parser_advance();
                pending_count++;
            } else {
                do {
                    Expr *pattern = NULL;
                    Expr *left = parse_expr(arena, parser);
                    if (parser_match(TOKEN_DOT_DOT) || parser_match(TOKEN_DOT_DOT_EQUAL)) {
                        bool inclusive = parser->token.kind == TOKEN_DOT_DOT_EQUAL;
                        parser_advance();
                        Expr *right = parse_expr(arena, parser);
                        pattern = expr_range(arena, left, right, inclusive);
                    } else {
                        pattern = left;
                    }
                    pattern_refuse_names(parser, pattern);
                    *pat_tail = expr_list(arena, pattern);
                    pat_tail = &(*pat_tail)->next;
                    pending_count++;
                    if (parser_match(TOKEN_COMMA)) parser_advance();
                    else break;
                } while (true);
            }
            parser_expect(TOKEN_COLON, "Expected ':' after match pattern");
            parser_advance();
            
            Expr *body = parse_expr(arena, parser);
            
            *tail = expr_match_case(arena, current_patterns, body);
            tail = &(*tail)->next;
            
            current_patterns = NULL;
            pat_tail = &current_patterns;
            pending_count = 0;
            
            if (parser_match(TOKEN_COMMA)) parser_advance();
            parser_skip_eol();
        }
        
        if (pending_count > 0) {
            fprintf(stderr, "[E100] Error Ln %li, Col %li: a `case` pattern with no body ends the "
                    "block; give it an arm.\n", parser->line, parser->column);
            parser_show_line((long)(parser->line), (long)(parser->column));
            exit(1);
        }
        
        parser_expect(TOKEN_R_BRACE, "Expected '}' after case expression block");
        parser_advance();
        
        return expr_match(arena, value, first, is_borrowed);
    }

    // Boolean literals — values 1 and 0, but typed `bool` (see the EXPR_LITERAL typing)
    if (parser_match(TOKEN_KEYWORD_TRUE) || parser_match(TOKEN_KEYWORD_FALSE)) {
        bool v = parser_match(TOKEN_KEYWORD_TRUE);
        parser_advance();
        Expr *b = expr_literal(arena, v ? 1 : 0);
        b->as.literal_expr.is_bool = true;
        return b;
    }
    if (parser_match(TOKEN_KEYWORD_NIL)) {
        parser_error("`nil` is retired — write `none` (the marker) for the absent case of `T | none`.");
    }
    
    // Anonymous types: type { ... }
    if (parser_match(TOKEN_KEYWORD_TYPE)) {
        parser_advance(); // consume 'type'
        parser_expect(TOKEN_L_BRACE, "Expected '{' after 'type' expression");
        parser_advance();
        
        // We'll borrow parse_type_fields logic, we just need to declare it extern or include it
        // Wait, parser/expr.h is included after parser/decl.h normally? Not necessarily.
        // Actually, parse_type_fields is in decl.h. We need to call it.
        bool is_enum;
        Variant* adt_variants;
        DeclList* struct_fields = parse_type_fields(arena, parser, &is_enum, &adt_variants);
        
        parser_expect(TOKEN_R_BRACE, "Expected '}' at end of anonymous type definition");
        parser_advance();

        if (is_enum) {
            return expr_anon_enum(arena, adt_variants);
        } else {
            return expr_anon_struct(arena, struct_fields);
        }
    }

    if (parser_match(TOKEN_NUMBER)) {
        // ★ A u64 LITERAL ABOVE i64's RANGE (I.119). A literal is an i64 to the whole front end,
        // so `m u64 = 10000000000000000000` was E086 "too large to fit in a signed 64-bit
        // integer", and a u64 above 2^63 could be written only as `0x8AC7230489E80000 as% u64`.
        // That spelling is exactly what such a literal, of any base (hx1), is made into here, its bit pattern
        // wrapped to u64: typed u64, evaluated by the constant evaluator, and read by the range
        // analysis as a u64 above i64's range, as every value made that way already is.
        unsigned long long big;
        if (parse_literal_above_i64(parser->token.start, parser->token.length, &big)) {
            isize l = parser->line, cl = parser->column;
            long long bits; memcpy(&bits, &big, sizeof bits);
            parser_advance();
            Expr *lit = expr_literal(arena, bits);
            lit->line = l; lit->col = cl;
            Expr *c = expr_cast(arena, lit, type_simple(arena, id(arena, 3, "u64")));
            c->as.cast_expr.kind = CAST_WRAPPING;
            c->line = l; c->col = cl;
            return c;
        }
        long long value = parse_numeric_literal(parser->token.start, parser->token.length);
        parser_advance();
        return expr_literal(arena, value);
    }
    else if (parser_match(TOKEN_FLOAT_LITERAL)) {
        // ★ The separators go before strtod reads the digits. strtod stops at the first `_`,
        // so `1_000.5` became 1.0 and `var x f64 = 1_000.5` compiled with x == 1 — silently.
        char fb[128]; int fl = 0;
        for (isize k = 0; k < parser->token.length && fl < (int)sizeof fb - 1; k++)
            if (parser->token.start[k] != '_') fb[fl++] = parser->token.start[k];
        fb[fl] = 0;
        double value = strtod(fb, NULL);
        parser_advance();
        return expr_float_literal(arena, value);
    }   
    else if (parser_match(TOKEN_STRING_LITERAL)) {  // New branch for strings
        const char* str = parser->token.start;
        isize len = parser->token.length;
        // Validate escape sequences (spec §5.9.6): a backslash not followed by
        // one of the recognized escape characters is ill-formed. The token is the
        // text BETWEEN the quotes (lexer.h). This loop started at 1, as if it held
        // the opening quote, so an escape in the first position was never checked:
        // `"\q"` compiled, a raw backslash and a `q` (I.101).
        for (isize i = 0; i + 1 < len; i++) {
            if (str[i] == '\\') {
                char e = str[i + 1];
                if (e != 'n' && e != 't' && e != 'r' && e != '0' &&
                    e != '\\' && e != '"' && e != '\'' && e != 'x') {
                    parser_error("unknown escape sequence in string literal");
                }
                // `\xHH` takes exactly two hex digits, as in a character literal (spec 05). The
                // decoder below took what digits it found: `"\x4"` was one byte 4 and `"\xZZ"`
                // a NUL followed by "ZZ", both silently, while `'\x4'` was refused.
                if (e == 'x' && !(i + 3 < len && from_hex(str[i + 2]) >= 0 && from_hex(str[i + 3]) >= 0))
                    parser_error("a \\x escape takes exactly two hex digits");
                i++;  // consume the escaped character
            }
        }
        // DECODE the escapes into the bytes the string actually denotes. They were stored
        // RAW, so `"ok\n"` was nine bytes with a literal backslash in it: `.len` was wrong
        // for every string containing an escape, and the only reason the output looked right
        // is that the old emitter pastes the raw text into a C literal and lets the C
        // compiler decode it — which the new backend, correctly escaping what it is given,
        // does not do. The IR should hold the real bytes.
        { char *dec = arena_push_many(arena, char, len + 1); isize dn = 0;
          for (isize i = 0; i < len; i++) {
              if (str[i] != '\\' || i + 1 >= len) { dec[dn++] = str[i]; continue; }
              char e = str[++i];
              switch (e) {
                  case 'n':  dec[dn++] = '\n'; break;
                  case 't':  dec[dn++] = '\t'; break;
                  case 'r':  dec[dn++] = '\r'; break;
                  case '0':  dec[dn++] = '\0'; break;
                  case '\\': dec[dn++] = '\\'; break;
                  case '"':  dec[dn++] = '"';  break;
                  case '\'': dec[dn++] = '\''; break;
                  case 'x': {                    // \xHH
                      int v = 0, k = 0;
                      while (k < 2 && i + 1 < len) {
                          char h = str[i+1];
                          int d = (h>='0'&&h<='9') ? h-'0'
                                : (h>='a'&&h<='f') ? h-'a'+10
                                : (h>='A'&&h<='F') ? h-'A'+10 : -1;
                          if (d < 0) break;
                          v = v*16 + d; i++; k++;
                      }
                      dec[dn++] = (char)v; break;
                  }
                  default: dec[dn++] = '\\'; dec[dn++] = e; break;   // validated above
              }
          }
          dec[dn] = 0;
          parser_advance();
          return expr_string(arena, dec, dn);
        }
    }
    else if (parser_match(TOKEN_CHAR_LITERAL)) {
        // raw token looks like  'x'  or  '\n'  or  '\x1B'
        const char *s = parser->token.start;
        isize len    = parser->token.length;
        // must be at least 'a' → 3 chars, and start/end with '\''
        if (len < 3 || s[0] != '\'' || s[len-1] != '\'')
            parser_error("malformed character literal");

        unsigned char c;
        if (s[1] != '\\') {
            // simple: 'a'
            c = (unsigned char)s[1];
        } else {
            // escaped: \?
            char esc = s[2];
            switch (esc) {
                case 'n':  c = '\n'; break;
                case 'r':  c = '\r'; break;
                case 't':  c = '\t'; break;
                case '\\': c = '\\'; break;
                case '\'': c = '\''; break;
                case '0':  c = 0;    break;   // Annex A escape-sequence; strings had it,
                case '"':  c = '"';  break;   // character literals did not
                case 'x':
                    if (len < 6 || from_hex(s[3]) < 0 || from_hex(s[4]) < 0)
                        parser_error("a \\x escape takes exactly two hex digits");
                    c = (unsigned char)((from_hex(s[3]) << 4) | from_hex(s[4]));
                    break;
                default:
                    parser_error("unknown escape sequence in char literal");
            }
        }
        // ★ EXACTLY ONE character or one escape (spec 05; I.83, Documentation). Only the empty
        // literal was refused: `'ab'` compiled and was 97, the first character, and a
        // multi-byte UTF-8 character (`'é'`) was its first BYTE. The compiler changed what the
        // source said and printed nothing. The literal's length is fixed by its first character:
        // 3 for a plain one, 4 for `\n`, 6 for `\xHH`.
        {
            isize want = (s[1] != '\\') ? 3 : (s[2] == 'x' ? 6 : 4);
            if (len != want) {
                fprintf(stderr, "[E100] Error Ln %li, Col %li: a character literal holds exactly one "
                        "character or one escape; %.*s holds more, and would have been read as its "
                        "first. For several characters write a string, \"...\".\n",
                        (long)parser->line, (long)parser->column, (int)len, s);
                parser_show_line((long)((long)parser->line), (long)((long)parser->column));
                exit(1);
            }
        }

        parser_advance();
        return expr_char_literal(arena, c);
    }
    else if (parser_match(TOKEN_L_BRACKET)) {
        // Array literal: [expr, expr, ...]
        isize arr_line = parser->line;
        isize arr_col  = parser->column;
        parser_advance();  // consume '['
        parser_skip_eol();          // allow a multi-line array literal
        ExprList *elements = NULL;
        ExprList **tail = &elements;
        if (!parser_match(TOKEN_R_BRACKET)) {
            Expr *first = parse_expr(arena, parser);
            // Array comprehension: [ body for idx in start..end ]
            if (parser_match(TOKEN_KEYWORD_FOR)) {
                parser_advance();  // consume 'for'
                parser_expect(TOKEN_IDENTIFIER, "Expected loop variable after 'for' in comprehension");
                Id *idx = name_id(arena, parser->token.length, parser->token.start);
                parser_advance();
                parser_expect(TOKEN_KEYWORD_IN, "Expected 'in' after comprehension loop variable");
                parser_advance();
                Expr *start = parse_expr(arena, parser);
                Expr *range = start;
                if (parser_match(TOKEN_DOT_DOT)) {
                    parser_advance();
                    range = expr_range(arena, start, parse_expr(arena, parser), false);
                } else if (parser_match(TOKEN_DOT_DOT_EQUAL)) {
                    parser_advance();
                    range = expr_range(arena, start, parse_expr(arena, parser), true);
                } else {
                    parser_error("Expected a range `start..end` in array comprehension");
                }
                parser_expect(TOKEN_R_BRACKET, "Expected ']' after comprehension");
                parser_advance();
                Expr *comp = expr_array_comprehension(arena, first, idx, range);
                comp->line = arr_line;
                comp->col  = arr_col;
                return comp;
            }
            // Otherwise: array literal; `first` is the first element.
            *tail = expr_list(arena, first);
            tail = &(*tail)->next;
            parser_skip_eol();
            if (parser_match(TOKEN_COMMA)) {
                parser_advance();
                parser_skip_eol();
                while (!parser_match(TOKEN_R_BRACKET)) {
                    Expr *elem = parse_expr(arena, parser);
                    *tail = expr_list(arena, elem);
                    tail = &(*tail)->next;
                    parser_skip_eol();
                    if (parser_match(TOKEN_COMMA)) { parser_advance(); parser_skip_eol(); }
                    else break;
                }
            }
        }
        parser_skip_eol();
        parser_expect(TOKEN_R_BRACKET, "Expected ']' after array literal");
        parser_advance();
        Expr *arr = expr_array_literal(arena, elements);
        arr->line = arr_line;
        arr->col  = arr_col;
        return arr;
    }
    else if (parser_match(TOKEN_IDENTIFIER)) {
        // 1) get the base identifier
        isize id_line = parser->line, id_col = parser->column;
        Id *identifier = name_id(arena, parser->token.length, parser->token.start);
        parser_advance();
        Expr *expr = expr_identifier(arena, identifier);
        // Record the source location so diagnostics (e.g. E106 undeclared) can
        // point at the identifier; without this, operands of larger expressions
        // were left at line 0 and slipped past the real-location check.
        expr->line = id_line;
        expr->col  = id_col;
    
        expr = parse_postfix_chain(arena, parser, expr, id_line, id_col);
        return expr;
    }
    
    else if (parser_match(TOKEN_L_PAREN)) {
        isize p_line = parser->line, p_col = parser->column;
        parser_advance();
        Expr *expr = parse_expr(arena, parser);
        parser_expect(TOKEN_R_PAREN, "Expected closing ')'");
        parser_advance();
        // A parenthesized expression is a primary like any other: postfix operators apply.
        if (parser_match(TOKEN_DOT) || parser_match(TOKEN_L_BRACKET) || parser_match(TOKEN_L_PAREN))
            expr = parse_postfix_chain(arena, parser, expr, p_line, p_col);
        return expr;
    }
    else if (parser_match(TOKEN_AT)) {
        isize at_line = parser->line, at_col = parser->column;   // where the builtin is named
        parser_advance(); // consume '@'
        parser_expect(TOKEN_IDENTIFIER, "Expected builtin name after '@'");
        const char *name = parser->token.start;
        isize len = parser->token.length;
        parser_advance(); // consume identifier

        if (len == 2 && strncmp(name, "os", 2) == 0) {
            return expr_builtin(arena, BUILTIN_OS);
        } else if (len == 4 && strncmp(name, "arch", 4) == 0) {
            return expr_builtin(arena, BUILTIN_ARCH);
        } else if ((len == 6 && strncmp(name, "likely", 6) == 0) ||
                   (len == 8 && strncmp(name, "unlikely", 8) == 0)) {
            BuiltinKind bk = (len == 6) ? BUILTIN_LIKELY : BUILTIN_UNLIKELY;
            parser_expect(TOKEN_L_PAREN, "Expected '(' after '@likely'/'@unlikely'");
            parser_advance(); // consume '('
            Expr *arg = parse_expr(arena, parser);
            parser_expect(TOKEN_R_PAREN, "Expected ')' after @likely/@unlikely argument");
            parser_advance(); // consume ')'
            return expr_builtin_arg(arena, bk, arg);
        } else if (len == 14 && strncmp(name, "assume_aligned", 14) == 0) {
            // ★ REMOVED (bh1). It parsed and was typed, and lowering refused every use at code
            // generation ("simd-builtin"). An alignment the compiler cannot check is an assumption
            // every later step would trust, and nothing needs one: @load and @store copy bytes,
            // at any alignment.
            fprintf(stderr, "[E106] Error Ln %li, Col %li: `@assume_aligned` is not a builtin of Lain: an "
                    "alignment the compiler cannot check would be an assumption, and `@load` and `@store` "
                    "read and write at any alignment.\n", at_line, at_col);
            parser_show_line((long)(at_line), (long)(at_col));
            exit(1);
        } else if (len == 4 && strncmp(name, "load", 4) == 0) {
            // @load(T, ptr, off) → read sizeof(T) bytes at ptr+off into a vector T.
            parser_expect(TOKEN_L_PAREN, "Expected '(' after '@load'");
            parser_advance(); // consume '('
            Type *vt = parse_type(arena, parser);
            parser_expect(TOKEN_COMMA, "Expected ',' after the vector type in '@load'");
            parser_advance(); // consume ','
            Expr *ptr = parse_expr(arena, parser);
            parser_expect(TOKEN_COMMA, "Expected ',' after the pointer in '@load'");
            parser_advance(); // consume ','
            Expr *off = parse_expr(arena, parser);
            parser_expect(TOKEN_R_PAREN, "Expected ')' after '@load' arguments");
            parser_advance(); // consume ')'
            Expr *e = expr_builtin_arg(arena, BUILTIN_LOAD, ptr);
            e->as.builtin_expr.vec_type = vt;
            e->as.builtin_expr.arg2 = off;
            return e;
        } else if (len == 5 && strncmp(name, "splat", 5) == 0) {
            // @splat(T, x) → a vector T with every lane = x.
            parser_expect(TOKEN_L_PAREN, "Expected '(' after '@splat'");
            parser_advance();
            Type *vt = parse_type(arena, parser);
            parser_expect(TOKEN_COMMA, "Expected ',' after the vector type in '@splat'");
            parser_advance();
            Expr *x = parse_expr(arena, parser);
            parser_expect(TOKEN_R_PAREN, "Expected ')' after '@splat' arguments");
            parser_advance();
            Expr *e = expr_builtin_arg(arena, BUILTIN_SPLAT, x);
            e->as.builtin_expr.vec_type = vt;
            return e;
        } else if (len == 5 && strncmp(name, "store", 5) == 0) {
            // @store(ptr, off, v) → write vector v to ptr+off.
            parser_expect(TOKEN_L_PAREN, "Expected '(' after '@store'");
            parser_advance();
            Expr *ptr = parse_expr(arena, parser);
            parser_expect(TOKEN_COMMA, "Expected ',' after the pointer in '@store'");
            parser_advance();
            Expr *off = parse_expr(arena, parser);
            parser_expect(TOKEN_COMMA, "Expected ',' after the offset in '@store'");
            parser_advance();
            Expr *v = parse_expr(arena, parser);
            parser_expect(TOKEN_R_PAREN, "Expected ')' after '@store' arguments");
            parser_advance();
            Expr *e = expr_builtin_arg(arena, BUILTIN_STORE, ptr);
            e->as.builtin_expr.arg2 = off;
            e->as.builtin_expr.arg3 = v;
            return e;
        } else if (len == 7 && strncmp(name, "shuffle", 7) == 0) {
            // @shuffle(tbl, idx) → per-lane table lookup (pshufb).
            parser_expect(TOKEN_L_PAREN, "Expected '(' after '@shuffle'");
            parser_advance();
            Expr *tbl = parse_expr(arena, parser);
            parser_expect(TOKEN_COMMA, "Expected ',' after the table in '@shuffle'");
            parser_advance();
            Expr *idx = parse_expr(arena, parser);
            parser_expect(TOKEN_R_PAREN, "Expected ')' after '@shuffle' arguments");
            parser_advance();
            Expr *e = expr_builtin_arg(arena, BUILTIN_SHUFFLE, tbl);
            e->as.builtin_expr.arg2 = idx;
            return e;
        } else if ((len == 3 && strncmp(name, "ctz", 3) == 0) ||
                   (len == 3 && strncmp(name, "clz", 3) == 0) ||
                   (len == 8 && strncmp(name, "popcount", 8) == 0) ||
                   (len == 8 && strncmp(name, "movemask", 8) == 0)) {
            // Single-arg SIMD / bit-scan intrinsics: @ctz @clz @popcount @movemask.
            BuiltinKind bk = (len == 3 && name[1] == 't') ? BUILTIN_CTZ
                           : (len == 3 && name[1] == 'l') ? BUILTIN_CLZ
                           : (name[0] == 'p')             ? BUILTIN_POPCOUNT
                                                          : BUILTIN_MOVEMASK;
            parser_expect(TOKEN_L_PAREN, "Expected '(' after a SIMD/bit builtin");
            parser_advance(); // consume '('
            Expr *arg = parse_expr(arena, parser);
            parser_expect(TOKEN_R_PAREN, "Expected ')' after the builtin argument");
            parser_advance(); // consume ')'
            return expr_builtin_arg(arena, bk, arg);
        } else if ((len == 6 && strncmp(name, "sizeof", 6) == 0) ||
                   (len == 7 && strncmp(name, "alignof", 7) == 0)) {
            // @sizeof(T) / @alignof(T) — a TYPE's size and alignment, as the C backend lays it
            // out. A layout claim written as a comment (`// 8 bytes`) drifts silently; one
            // written as `@sizeof(Token)` in a test is checked every build.
            bool is_size = (len == 6);
            parser_expect(TOKEN_L_PAREN, is_size ? "Expected '(' after '@sizeof'" : "Expected '(' after '@alignof'");
            parser_advance();
            Type *t = parse_type(arena, parser);
            parser_expect(TOKEN_R_PAREN, "Expected ')' after the type");
            parser_advance();
            Expr *e = expr_builtin(arena, is_size ? BUILTIN_SIZEOF : BUILTIN_ALIGNOF);
            e->as.builtin_expr.vec_type = t;
            return e;
        } else {
            fprintf(stderr, "[E106] Error Ln %li, Col %li: unknown builtin '@%.*s'.\n",
                    at_line, at_col, (int)len, name);
            parser_show_line((long)(at_line), (long)(at_col));
            exit(1);
        }
    }

    {
        char tb[96]; const char *what = parser_token_desc(&parser->token, tb, sizeof tb);
        fprintf(stderr, "[E100] Error Ln %li, Col %li: unexpected %s where an expression starts\n",
                parser->line, parser->column, what);
        parser_show_line(parser->line, parser->column);
    }
    exit(1);
    return NULL;
}

#endif // PARSER_EXPR_H
 
