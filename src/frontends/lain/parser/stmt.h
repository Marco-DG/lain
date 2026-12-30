#ifndef PARSER_STMT_H
#define PARSER_STMT_H

#include "../parser.h"

// lists and statements
StmtList* parse_stmt_list(Arena *arena, Parser *parser);
Stmt *    parse_stmt(Arena *arena, Parser *parser);

// specific statement forms
Stmt *parse_var_stmt(Arena *arena, Parser *parser);
Stmt *parse_assign_stmt(Arena *arena, Parser *parser);
Stmt *parse_expr_stmt(Arena *arena, Parser *parser);
Stmt *parse_if_stmt(Arena *arena, Parser *parser);
static ExprList *parse_loop_invariants(Arena *arena, Parser *parser);   // below

// ★ A BODY'S `{` MAY BEGIN THE NEXT LINE (spec 9). No statement begins with `{` (there is no block
// statement), so a `{` after line ends can only open the body of the header above it. Each header
// had its own rule: a `while` body's `{` could start a line only without `decreasing`, a `for`
// body's only after invariants, an `if` body's never, and a function body's since pl2.
static void parser_body_brace(Parser *parser) {
    if (!parser_match(TOKEN_EOL)) return;
    Lexer fork = *parser->lexer; Token t;
    do t = lexer_next(&fork); while (t.kind == TOKEN_NEWLINE || t.kind == TOKEN_LINE_COMMENT || t.kind == TOKEN_MULTILINE_COMMENT);
    if (t.kind == TOKEN_L_BRACE) parser_skip_eol();
}
Stmt *parse_for_stmt(Arena *arena, Parser *parser);
Stmt *parse_continue_stmt(Arena *arena, Parser *parser);
Stmt *parse_break_stmt(Arena *arena, Parser *parser);
Stmt *parse_match_stmt(Arena *arena, Parser *parser);
Stmt *parse_use_stmt(Arena *arena, Parser *parser);
Stmt *parse_comptime_stmt(Arena *arena, Parser *parser);
Stmt *parse_unsafe_stmt(Arena *arena, Parser *parser);
Stmt *parse_while_stmt(Arena *arena, Parser *parser);
Stmt *parse_defer_stmt(Arena *arena, Parser *parser);

Stmt *parse_decl_stmt(Arena *arena, Parser *parser);

// -----------------------------------------------------------------------------
// NEW: parse a declaration when source looks like:
//    name <type> [= <expr>]
// This mirrors parse_var_stmt but without the leading 'var' token.
// Example it must handle:
//    fixed_len_slice   u8[5]   = "hello"
//    zero_terminated   u8[:0]  = "hello\0"
//    variable_len      u8[]    = "Hi"
// -----------------------------------------------------------------------------
Stmt *parse_decl_stmt(Arena *arena, Parser *parser) {
    // current token must be the identifier of the variable name
    parser_expect(TOKEN_IDENTIFIER, "Expected identifier for declaration");
    Id *var_name = name_id(arena, parser->token.length, parser->token.start);
    parser_advance(); // consume the name

    // optional type annotation: expect an IDENT (type name) or 'mov' prefix
    Type *type_annotation = NULL;
    parser_refuse_named_mode(parser, var_name, true);
    if (parser_match(TOKEN_IDENTIFIER) || parser_match(TOKEN_KEYWORD_COMPTIME) || parser_match(TOKEN_ASTERISK) || parser_match(TOKEN_QUESTION)) {
        type_annotation = parse_type(arena, parser);
    }

    // optional initializer
    Expr *assigned_expr = NULL;
    if (parser_match(TOKEN_EQUAL)) {
        parser_advance();
        assigned_expr = parse_expr(arena, parser);
    } else {
        parser_error("Uninitialized Declaration: immutable declarations must be initialized. "
                     "Use `var name T` for an uninitialized mutable variable.");
    }

    return stmt_var(arena, id_bound(arena, var_name), type_annotation, assigned_expr);
}

// ★ `name *T = expr` IS A DECLARATION (I.189). An immutable declaration is recognised AFTER its
// name is parsed as an expression: a bare identifier followed by a type. `*` is the one type
// start that is also a binary operator, so `p *i32 = &x` was parsed as `p * i32` and refused
// ("the left side of `=` must be a variable"), and `g *func() i32 = two` as `g * func` ("unexpected
// `func`"), though spec 09 gives `name [Type] = expr` for every type. A product is never a place,
// so `a * b = c` can never assign: an identifier, a `*`, and an `=` at the top level of the same
// line is a declaration of a pointer type. `==` is its own token, and `p *= 2` is `*=`.
static bool ident_star_declares(Parser *parser) {
    Lexer fork = *parser->lexer;
    Token t = lexer_next(&fork);
    if (t.kind != TOKEN_ASTERISK) return false;
    int depth = 0;
    for (int guard = 0; guard < 4096; guard++) {
        t = lexer_next(&fork);
        switch (t.kind) {
            // a forked lexer returns raw tokens: a line end is TOKEN_NEWLINE (only the parser
            // folds it into TOKEN_EOL), and inside brackets it does not end the statement
            case TOKEN_NEWLINE: if (depth > 0) break; return false;
            case TOKEN_EOL: case TOKEN_EOF: case TOKEN_L_BRACE: case TOKEN_R_BRACE: case TOKEN_SEMICOLON:
                return false;
            case TOKEN_L_PAREN: case TOKEN_L_BRACKET: depth++; break;
            case TOKEN_R_PAREN: case TOKEN_R_BRACKET: if (depth > 0) depth--; break;
            case TOKEN_EQUAL: if (depth == 0) return true; break;
            default: break;
        }
    }
    return false;
}

Stmt *parse_defer_stmt(Arena *arena, Parser *parser) {
    // Parse the inner statement that should be executed later
    // The 'defer' keyword has already been consumed by parse_stmt
    Stmt *inner_stmt = parse_stmt(arena, parser);
    return stmt_defer(arena, inner_stmt);
}

StmtList* parse_stmt_list(Arena* arena, Parser* parser) {
    // Salta eventuali blank lines (newline o semicolon) iniziali
    parser_skip_eol();

    StmtList* list = NULL;
    StmtList** tail = &list;

    // Continua finché non troviamo '}' o EOF
    while (!parser_match(TOKEN_R_BRACE) && !parser_match(TOKEN_EOF)) {
        // Parsifica la singola istruzione
        Stmt* stmt = parse_stmt(arena, parser);

        // Aggiungila alla lista
        *tail = stmt_list(arena, stmt);
        tail  = &(*tail)->next;

        // Check for '}' before expecting EOL
        if (parser_match(TOKEN_R_BRACE)) {
             break;
        }

        // If the just-parsed if-stmt has no else branch yet, the `else` may be on
        // the next line (when `;` is used as separator inside the if-body).
        // Consume EOLs and attach the else branch if found.
        if (stmt && stmt->kind == STMT_IF && !stmt->as.if_stmt.else_branch &&
            parser_match(TOKEN_EOL)) {
            while (parser_match(TOKEN_EOL)) parser_advance();
            if (parser_match(TOKEN_KEYWORD_ELSE)) {
                parser_advance(); // consume `else`
                if (parser_match(TOKEN_KEYWORD_IF)) {
                    Stmt *nested = parse_if_stmt(arena, parser);
                    stmt->as.if_stmt.else_branch = stmt_list(arena, nested);
                } else {
                    parser_body_brace(parser);
                    parser_expect(TOKEN_L_BRACE, "Expected '{' after else");
                    parser_advance();
                    stmt->as.if_stmt.else_branch = parse_stmt_list(arena, parser);
                    parser_expect(TOKEN_R_BRACE, "Expected '}' after else block");
                    parser_advance();
                }
            }
            // EOLs already consumed; jump to next loop iteration directly
            if (parser_match(TOKEN_R_BRACE)) break;
            parser_skip_eol();
            continue;
        }

        // Deve esserci un terminatore (newline o semicolon)
        parser_expect_eol("Expected ';' or newline after statement");
        parser_advance();

        // Salta eventuali blank lines successive
        parser_skip_eol();
    }

    return list;
}


Stmt *parse_stmt(Arena* arena, Parser* parser)
{
    // Capture source location for error reporting
    isize stmt_line = parser->line;
    isize stmt_col  = parser->column;

    Stmt *result = NULL;

    if (parser_match(TOKEN_KEYWORD_RETURN)) {
        parser_advance();                 // consume `return`
        Expr *value = NULL;
        if (!parser_match(TOKEN_EOL) && !parser_match(TOKEN_EOF) && !parser_match(TOKEN_R_BRACE)) {
            value = parse_expr(arena, parser);
        }
        result = stmt_return(arena, value);
    }
    else if (parser_match(TOKEN_KEYWORD_COMPTIME)) {
        // keep consistent with other keywords (we consume keyword in caller)
        parser_advance(); // consume 'comptime'
        result = parse_comptime_stmt(arena, parser);
    }
    else if (parser_match(TOKEN_KEYWORD_VAR)) {
        parser_advance();
        result = parse_var_stmt(arena, parser);
    }
    else if (parser_match(TOKEN_KEYWORD_MOV)) {
        // Owned-local declaration: `mov x T = expr`. Parse like `var`, then mark
        // it non-mutable and give the annotated type MODE_OWNED so linearity
        // tracks it as must-consume. Without this, a leading `mov` fell through
        // to expression parsing — `mov p *u8` mis-parsed as `(mov p) * u8` and
        // crashed at type_move(NULL).
        parser_advance(); // consume 'mov'
        result = parse_var_stmt(arena, parser);
        if (result && result->kind == STMT_VAR) {
            // ...unless it has no value yet: `mov y T`, then `y = acquire()` on each path
            result->as.var_stmt.is_mutable = result->as.var_stmt.expr == NULL;
            if (result->as.var_stmt.type)
                result->as.var_stmt.type = type_prefix_move(arena, result->as.var_stmt.type);
        }
    }
    else if (parser_match(TOKEN_KEYWORD_IF)) {
        result = parse_if_stmt(arena, parser);
    }
    else if (parser_match(TOKEN_KEYWORD_FOR)) {
        parser_advance();                  // consume 'for'
        result = parse_for_stmt(arena, parser);
    }
    else if (parser_match(TOKEN_KEYWORD_WHILE)) {
        parser_advance();
        result = parse_while_stmt(arena, parser);
    }
    else if (parser_match(TOKEN_KEYWORD_CONTINUE)) {
        result = parse_continue_stmt(arena, parser);
    }
    else if (parser_match(TOKEN_KEYWORD_BREAK)) {
        result = parse_break_stmt(arena, parser);
    }
    else if (parser_match(TOKEN_KEYWORD_CASE)) {
        parser_advance();
        result = parse_match_stmt(arena, parser);
    }
    else if (parser_match(TOKEN_KEYWORD_USE)) {
        parser_advance();
        result = parse_use_stmt(arena, parser);
    }
    else if (parser_match(TOKEN_KEYWORD_UNSAFE)) {
        parser_advance();
        result = parse_unsafe_stmt(arena, parser);
    }
    else if (parser_match(TOKEN_KEYWORD_ASSERT) || parser_match(TOKEN_KEYWORD_ASSUME)) {
        bool is_assume = parser_match(TOKEN_KEYWORD_ASSUME);
        parser_advance();
        // The predicate is an expression, as at module scope (`assert @sizeof(T) == 8`): the
        // parentheses are optional, since a parenthesised expression is one. This demanded
        // them, so `assert x == y` was refused inside a function and accepted outside it.
        Expr *cond = parse_expr(arena, parser);
        result = stmt_assert(arena, cond, is_assume);
    }
    else if (parser_match(TOKEN_KEYWORD_DEFER)) {
        parser_advance(); // consume 'defer'
        result = parse_defer_stmt(arena, parser);
    }
    else if (parser_match(TOKEN_IDENTIFIER) && ident_star_declares(parser)) {
        result = parse_decl_stmt(arena, parser);
    }
    else {
    Expr *lhs = parse_expr(arena, parser);

    // Immutable declaration: name Type = expr
    // parse_expr consumed only the bare identifier; the current token starts the type.
    if (lhs->kind == EXPR_IDENTIFIER
        && !parser_match(TOKEN_EQUAL) && !parser_match(TOKEN_PLUS_EQUAL)
        && !parser_match(TOKEN_MINUS_EQUAL) && !parser_match(TOKEN_ASTERISK_EQUAL)
        && !parser_match(TOKEN_SLASH_EQUAL) && !parser_match(TOKEN_PERCENT_EQUAL)
        && !parser_match(TOKEN_AMPERSAND_EQUAL) && !parser_match(TOKEN_PIPE_EQUAL)
        && !parser_match(TOKEN_CARET_EQUAL)
        && !parser_match(TOKEN_SHIFT_LEFT_EQUAL) && !parser_match(TOKEN_SHIFT_RIGHT_EQUAL)
        && !parser_match(TOKEN_EOL) && !parser_match(TOKEN_EOF)
        && !parser_match(TOKEN_R_BRACE) && !parser_match(TOKEN_SEMICOLON)) {
        Id *name = lhs->as.identifier_expr.id;
        parser_refuse_named_mode(parser, name, true);
        Type *type_annotation = parse_type(arena, parser);
        if (!parser_match(TOKEN_EQUAL)) {
            parser_error("Expected '=' in immutable declaration. Use 'var' for uninitialized mutable variables.");
        }
        parser_advance();
        Expr *init = parse_expr(arena, parser);
        result = stmt_var(arena, id_bound(arena, name), type_annotation, init);
    } else {

    // Check for assignment operator
    TokenKind op = parser->token.kind;
    isize op_line = parser->line, op_col = parser->column;   // a compound op's binary node is placed here
    bool is_assign = false;
    switch (op) {
        case TOKEN_EQUAL:
        case TOKEN_PLUS_EQUAL:
        case TOKEN_MINUS_EQUAL:
        case TOKEN_ASTERISK_EQUAL:
        case TOKEN_SLASH_EQUAL:
        case TOKEN_PERCENT_EQUAL:
        case TOKEN_AMPERSAND_EQUAL:
        case TOKEN_PIPE_EQUAL:
        case TOKEN_CARET_EQUAL:
        case TOKEN_SHIFT_LEFT_EQUAL:
        case TOKEN_SHIFT_RIGHT_EQUAL:
            is_assign = true;
            break;
        default:
            is_assign = false;
    }

    if (is_assign) {
        parser_advance(); // consume operator
        Expr *rhs = parse_expr(arena, parser);

        if (op == TOKEN_EQUAL && lhs->kind == EXPR_IDENTIFIER)         // `_ = e` (ds1)
            lhs->as.identifier_expr.id = id_bound(arena, lhs->as.identifier_expr.id);
        // desugar compound-assign
        if (op != TOKEN_EQUAL) {
            TokenKind binop;
            switch (op) {
                case TOKEN_PLUS_EQUAL:      binop = TOKEN_PLUS;      break;
                case TOKEN_MINUS_EQUAL:     binop = TOKEN_MINUS;     break;
                case TOKEN_ASTERISK_EQUAL:  binop = TOKEN_ASTERISK;  break;
                case TOKEN_SLASH_EQUAL:     binop = TOKEN_SLASH;     break;
                case TOKEN_PERCENT_EQUAL:   binop = TOKEN_PERCENT;   break;
                case TOKEN_AMPERSAND_EQUAL: binop = TOKEN_AMPERSAND; break;
                case TOKEN_PIPE_EQUAL:      binop = TOKEN_PIPE;      break;
                case TOKEN_CARET_EQUAL:     binop = TOKEN_CARET;     break;
                case TOKEN_SHIFT_LEFT_EQUAL:  binop = TOKEN_SHIFT_LEFT;  break;
                case TOKEN_SHIFT_RIGHT_EQUAL: binop = TOKEN_SHIFT_RIGHT; break;
                default:                    binop = TOKEN_PLUS;      break;
            }
            rhs = expr_binary(arena, binop, lhs, rhs);
            // The operation `i += 1` desugars to is placed at its operator, as every binary node
            // is: it had no position, and an error about it (E012 for `+=` on a bool) said Ln 0
            // while `i = i + 1` was placed (M13, Handwriting).
            rhs->line = op_line; rhs->col = op_col;
        }
        result = stmt_assign(arena, lhs, rhs);
    } else {
        result = stmt_expr(arena, lhs);
    }

    } // close immutable-vs-assign check
    } // close else from parse_stmt

    // Set source location on the result
    if (result) {
        result->line = stmt_line;
        result->col  = stmt_col;
    }
    return result;
}

/* ---------- implement parse_comptime_stmt ----------
//
// Grammar we support here:
//   comptime if <expr> { <stmts> } [else { <stmts> }]
//   comptime <ident> [ <type> ] [ = <expr> ]
//
// We consume the 'comptime' keyword *before* this function is called.
//
----------------------------------------------------*/

Stmt *parse_comptime_if_stmt(Arena *arena, Parser *parser) {
    // 'comptime' already consumed, 'if' is current token
    parser_advance(); // consume 'if'

    // 1) condition
    Expr *cond = parse_expr(arena, parser);

    // 2) then-block
    parser_body_brace(parser);
    parser_expect(TOKEN_L_BRACE, "Expected '{' after comptime if condition");
    parser_advance();
    StmtList *then_branch = parse_stmt_list(arena, parser);
    parser_expect(TOKEN_R_BRACE, "Expected '}' after comptime if block");
    parser_advance();

    // 3) optional else
    StmtList *else_branch = NULL;
    if (parser_match(TOKEN_KEYWORD_ELSE)) {
        parser_advance(); // consume 'else'
        parser_body_brace(parser);
        parser_expect(TOKEN_L_BRACE, "Expected '{' after else in comptime if");
        parser_advance();
        else_branch = parse_stmt_list(arena, parser);
        parser_expect(TOKEN_R_BRACE, "Expected '}' after else block");
        parser_advance();
    }

    return stmt_comptime_if(arena, cond, then_branch, else_branch);
}

Stmt *parse_comptime_stmt(Arena* arena, Parser* parser)
{
    // Check if this is `comptime if` (conditional compilation)
    if (parser_match(TOKEN_KEYWORD_IF)) {
        return parse_comptime_if_stmt(arena, parser);
    }

    // Otherwise it's a comptime variable declaration: comptime <ident> <type> = <expr>
    parser_expect(TOKEN_IDENTIFIER, "Expected variable name or 'if' after 'comptime'");
    Id* var_name = name_id(arena, parser->token.length, parser->token.start);
    parser_advance(); // consume the name

    // optional type annotation (an identifier or nested 'comptime' if parse_type handles it)
    Type *type_annotation = NULL;
    parser_refuse_named_mode(parser, var_name, true);
    if (parser_match(TOKEN_IDENTIFIER) || parser_match(TOKEN_KEYWORD_COMPTIME) || parser_match(TOKEN_ASTERISK) || parser_match(TOKEN_QUESTION)) {
        type_annotation = parse_type(arena, parser);
        // wrap with comptime type so later passes know it's compile-time
        if (type_annotation) {
            type_annotation = type_comptime(arena, type_annotation);
        }
    }

    // optional initializer
    Expr *assigned_expr = NULL;
    if (parser_match(TOKEN_EQUAL)) {
        parser_advance();
        assigned_expr = parse_expr(arena, parser);
    } else {
        parser_error("Uninitialized Declaration: immutable declarations must be initialized. "
                     "Use `var name T` for an uninitialized mutable variable.");
    }

    // NOTE: reuse stmt_var node (semantic passes should look for TYPE_COMPTIME
    // on the declared type or special marker). If you prefer a distinct AST node
    // for comptime-decls, change this to build that node instead.
    return stmt_var(arena, var_name, type_annotation, assigned_expr);
}




Stmt *parse_var_stmt(Arena* arena, Parser* parser)
{
    parser_expect(TOKEN_IDENTIFIER, "Expected variable name after 'var'");
    Id* var_name = name_id(arena, parser->token.length, parser->token.start);
    if (id_is_discard(var_name)) parser_error("a discard binds nothing; write `_ = e`");
    parser_advance();

    // optional type annotation
    Type *type_annotation = NULL;
    parser_refuse_named_mode(parser, var_name, true);
    if (parser_match(TOKEN_IDENTIFIER) ||
        parser_match(TOKEN_ASTERISK) || parser_match(TOKEN_QUESTION)) {
        type_annotation = parse_type(arena, parser);
    }

    // optional `in <expr>` — local pointer invariant: var p *T in arr = &arr[k]
    Expr *in_expr = NULL;
    if (parser_match(TOKEN_KEYWORD_IN)) {
        parser_advance();
        in_expr = parse_expr(arena, parser);
    }

    // Optional initializer. A bare `var x T` (no `=`) is uninitialized — its
    // initializer is simply NULL. Reads of unset scalars/fields are then caught
    // by definite-assignment (E005/E019). The bare form is the one and only way.
    Expr *assigned_expr = NULL;
    if (parser_match(TOKEN_EQUAL)) {
        parser_advance();
        assigned_expr = parse_expr(arena, parser);
    } else if (!type_annotation) {
        parser_error("Uninitialized Declaration: cannot infer type without initializer.");
    }

    // var creates a MUTABLE variable
    Stmt *s = stmt_var(arena, var_name, type_annotation, assigned_expr);
    s->as.var_stmt.is_mutable = true;
    s->as.var_stmt.in_expr = in_expr;
    return s;
}


// <name> (= | += | -= | ... ) <expr>
Stmt *parse_assign_stmt(Arena *arena, Parser *parser) {
    // 1) LHS name
    parser_expect(TOKEN_IDENTIFIER, "Expected an identifier (variable name)");
    Id *var_name = name_id(arena, parser->token.length, parser->token.start);
    parser_advance();  // consume the identifier

    // Wrap the LHS identifier into an ExprIdentifier for sema
    Expr *lhs_expr = expr_identifier(arena, var_name);

    // 2) operator: =, +=, -=, etc.
    TokenKind op = parser->token.kind;
    switch (op) {
        case TOKEN_EQUAL:
        case TOKEN_PLUS_EQUAL:
        case TOKEN_MINUS_EQUAL:
        case TOKEN_ASTERISK_EQUAL:
        case TOKEN_SLASH_EQUAL:
        case TOKEN_PERCENT_EQUAL:
        case TOKEN_AMPERSAND_EQUAL:
        case TOKEN_PIPE_EQUAL:
        case TOKEN_CARET_EQUAL:
        case TOKEN_SHIFT_LEFT_EQUAL:
        case TOKEN_SHIFT_RIGHT_EQUAL:
            break;
        default:
            parser_error("Expected assignment operator (=, +=, -=, ...)");
    }
    parser_advance();  // consume the operator

    // 3) RHS expression
    Expr *rhs = parse_expr(arena, parser);

    // 4) desugar compound-assign into a binary op if needed
    if (op != TOKEN_EQUAL) {
        // build `lhs_expr op= rhs` → `lhs_expr = lhs_expr op rhs`
        TokenKind binop;
        switch (op) {
            case TOKEN_PLUS_EQUAL:      binop = TOKEN_PLUS;      break;
            case TOKEN_MINUS_EQUAL:     binop = TOKEN_MINUS;     break;
            case TOKEN_ASTERISK_EQUAL:  binop = TOKEN_ASTERISK;  break;
            case TOKEN_SLASH_EQUAL:     binop = TOKEN_SLASH;     break;
            case TOKEN_PERCENT_EQUAL:   binop = TOKEN_PERCENT;   break;
            case TOKEN_AMPERSAND_EQUAL: binop = TOKEN_AMPERSAND; break;
            case TOKEN_PIPE_EQUAL:      binop = TOKEN_PIPE;      break;
            case TOKEN_CARET_EQUAL:     binop = TOKEN_CARET;     break;
            case TOKEN_SHIFT_LEFT_EQUAL:  binop = TOKEN_SHIFT_LEFT;  break;
            case TOKEN_SHIFT_RIGHT_EQUAL: binop = TOKEN_SHIFT_RIGHT; break;
            default:                    binop = TOKEN_PLUS;      break; // never here
        }
        rhs = expr_binary(arena, binop, lhs_expr, rhs);
    }

    // 5) produce the AST node
    return stmt_assign(arena, lhs_expr, rhs);
}



Stmt *parse_expr_stmt(Arena* arena, Parser* parser) {
    Expr *expr = parse_expr(arena, parser);

    return stmt_expr(arena, expr);
}

/// parse_if_stmt: parses
///    if <expr> { <stmts> }
///    [ else if <expr> { <stmts> } ]*
///    [ else { <stmts> } ]
Stmt *parse_if_stmt(Arena *arena, Parser *parser) {
    // we know parser->token.kind == TOKEN_KEYWORD_IF
    parser_advance();  // consume 'if'

    // 1) condition
    Expr *cond = parse_expr(arena, parser);

    // 2) then‐block
    parser_body_brace(parser);
    parser_expect(TOKEN_L_BRACE, "Expected '{' after if");
    parser_advance();
    StmtList *then_branch = parse_stmt_list(arena, parser);
    parser_expect(TOKEN_R_BRACE, "Expected '}' after if‐then block");
    parser_advance();

    // 3) optional else / else‐if
    StmtList *else_branch = NULL;
    if (parser_match(TOKEN_KEYWORD_ELSE)) {
        parser_advance();  // consume 'else'
        if (parser_match(TOKEN_KEYWORD_IF)) {
            // parse an `else if` as a nested if-stmt
            Stmt *nested = parse_if_stmt(arena, parser);
            else_branch   = stmt_list(arena, nested);
        } else {
            // plain else‐block
            parser_body_brace(parser);
            parser_expect(TOKEN_L_BRACE, "Expected '{' after else");
            parser_advance();
            else_branch = parse_stmt_list(arena, parser);
            parser_expect(TOKEN_R_BRACE, "Expected '}' after else block");
            parser_advance();
        }
    }

    return stmt_if(arena, cond, then_branch, else_branch);
}


// for <ident> in <expr> { <stmts> }
Stmt *parse_for_stmt(Arena* arena, Parser* parser) {
    // 1) read first identifier
    parser_expect(TOKEN_IDENTIFIER,
                  "Expected loop variable after 'for'");
    Id *first = name_id(arena,
                   parser->token.length,
                   parser->token.start);
    parser_advance();

    // 2) maybe a comma + second identifier
    Id *index_name = NULL;
    Id *value_name = first;
    if (parser_match(TOKEN_COMMA)) {
        parser_advance();  // consume ','
        parser_expect(TOKEN_IDENTIFIER,
                      "Expected second loop variable");
        value_name = name_id(arena,
                        parser->token.length,
                        parser->token.start);
        parser_advance();
        index_name = first;
    }

    // 3) the 'in'
    parser_expect(TOKEN_KEYWORD_IN,
                  "Expected 'in' after loop variables");
    parser_advance();

    // 4) the iterable expression
    Expr *iterable = parse_expr(arena, parser);
    
    // Handle range syntax: start..end or start..=end
    if (parser_match(TOKEN_DOT_DOT)) {
        parser_advance(); // consume '..'
        Expr *end = parse_expr(arena, parser);
        iterable = expr_range(arena, iterable, end, false);
    } else if (parser_match(TOKEN_DOT_DOT_EQUAL)) {
        parser_advance(); // consume '..='
        Expr *end = parse_expr(arena, parser);
        iterable = expr_range(arena, iterable, end, true);
    }
    ExprList *invs = parse_loop_invariants(arena, parser);

    // 5) the body
    parser_body_brace(parser);
    parser_expect(TOKEN_L_BRACE,
                  "Expected '{' to start for‐body");
    parser_advance();
    StmtList *body = parse_stmt_list(arena, parser);
    parser_expect(TOKEN_R_BRACE,
                  "Expected '}' after for‐body");
    parser_advance();

    // 6) build the new node
    Stmt *fs = stmt_for(arena,
                    index_name,
                    value_name,
                    iterable,
                    body);
    fs->as.for_stmt.invariants = invs;
    return fs;
}

// `invariant P` clauses of a loop (spec 09), each usually on its own line, before `decreasing` and
// the body. `invariant` is a contextual word: anywhere else it is an ordinary name.
static ExprList *parse_loop_invariants(Arena *arena, Parser *parser) {
    ExprList *list = NULL, **tail = &list;
    for (;;) {
        if (parser_match(TOKEN_EOL)) {           // a clause may start a line of its own
            Lexer fork = *parser->lexer; Token t;
            do t = lexer_next(&fork); while (t.kind == TOKEN_NEWLINE || t.kind == TOKEN_LINE_COMMENT || t.kind == TOKEN_MULTILINE_COMMENT);
            bool inv = t.kind == TOKEN_IDENTIFIER && t.length == 9 && strncmp(t.start, "invariant", 9) == 0;
            if (!inv) return list;
            parser_skip_eol();
        }
        if (!parser_is_word(parser, "invariant")) return list;
        isize cl = parser->line, cc = parser->column;
        parser_advance();
        parser->in_requires++;                   // `old` is refused here, as in `requires`
        Expr *e = parse_expr(arena, parser);
        parser->in_requires--;
        if (e && e->line == 0) { e->line = cl; e->col = cc; }
        *tail = expr_list(arena, e); tail = &(*tail)->next;
    }
}

// while <expr> [invariant <P>]* [decreasing <measure>] { <body> }
Stmt *parse_while_stmt(Arena *arena, Parser *parser) {
    // 'while' keyword already consumed

    // 1) condition
    Expr *cond = parse_expr(arena, parser);
    ExprList *invs = parse_loop_invariants(arena, parser);

    // 2) optional termination measure: `decreasing measure_expr`
    // Skip EOLs before `decreasing` to allow multi-line while conditions.
    parser_skip_eol();
    Expr *measure = NULL;
    if (parser_match(TOKEN_KEYWORD_DECREASING)) {
        parser_advance();
        measure = parse_expr(arena, parser);
    }

    // 3) body
    parser_body_brace(parser);
    parser_expect(TOKEN_L_BRACE, "Expected '{' to start while-body");
    parser_advance();
    StmtList *body = parse_stmt_list(arena, parser);
    parser_expect(TOKEN_R_BRACE, "Expected '}' after while-body");
    parser_advance();

    Stmt *ws = stmt_while(arena, cond, measure, body);
    ws->as.while_stmt.invariants = invs;
    return ws;
}

// parse a standalone `continue` statement
Stmt *parse_continue_stmt(Arena *arena, Parser *parser) {
    // we know parser->token.kind == TOKEN_KEYWORD_CONTINUE
    parser_advance();  
    return stmt_continue(arena);
}

// parse a standalone `break` statement
Stmt *parse_break_stmt(Arena *arena, Parser *parser) {
    // we know parser->token.kind == TOKEN_KEYWORD_BREAK
    parser_advance();  
    return stmt_break(arena);
}


Stmt *parse_match_stmt(Arena *arena, Parser *parser) {
    // 'match' keyword already consumed
    // Check for `case &expr` — non-consuming (borrowed) match
    bool is_borrowed = false;
    if (parser_match(TOKEN_AMPERSAND)) {
        is_borrowed = true;
        parser_advance();
    }
    Expr *value = parse_expr(arena, parser);

    // expect and consume '{'
    parser_body_brace(parser);
    parser_expect(TOKEN_L_BRACE, "Expected '{' after match expression");
    parser_advance();
    // skip any blank lines/comments
    parser_skip_eol();

    StmtMatchCase *first = NULL, **tail = &first;
    ExprList *current_patterns = NULL, **pat_tail = &current_patterns;
    int pending_count = 0;
    isize else_line = 0;   // the `else:` arm's line, once one is seen

    while (!parser_match(TOKEN_R_BRACE) && !parser_match(TOKEN_EOF)) {
        // `else:` is the last arm (spec 15, Annex A). It was accepted anywhere, as the default
        // wherever it stood, so a reader of `else: 0` then `1: 1` could not tell what f(1) is.
        if (else_line) {
            char m[160];
            snprintf(m, sizeof m, "`else:` must be the last arm of a `case` (spec 15); the `else:` at "
                     "Ln %li is followed by this arm. Move it to the end.", (long)else_line);
            parser_error(m);
        }
        // —— parse the pattern header ——
        if (parser_match(TOKEN_KEYWORD_ELSE)) {
            else_line = parser->line;
            parser_advance();
            pending_count++;
            // For else, we leave current_patterns as NULL if it's uniquely `else`.
            // But if there's fall-through like `case 1: \n else:`, it's messy.
            // Lain treats `else` as the default catch-all, so having patterns for it doesn't make sense.
            // Let's assume `else` is standalone.
        } else {
            // Parse comma-separated patterns
            do {
                Expr *pattern = NULL;
                // parse a sub‑expression, then see if it's followed by '..' for a range
                Expr *left = parse_expr(arena, parser);
                if (parser_match(TOKEN_DOT_DOT) || parser_match(TOKEN_DOT_DOT_EQUAL)) {
                    bool inclusive = parser->token.kind == TOKEN_DOT_DOT_EQUAL;
                    parser_advance(); // consume '..' or '..='
                
                    // RHS of the range must be a literal or identifier in patterns
                    Expr *right = parse_expr(arena, parser);
                    pattern = expr_range(arena, left, right, inclusive);
                } else {
                    pattern = left;
                }
                
                pattern_refuse_names(parser, pattern);
                *pat_tail = expr_list(arena, pattern);
                pat_tail = &(*pat_tail)->next;
                pending_count++;
                
                if (parser_match(TOKEN_COMMA)) {
                    parser_advance();
                } else {
                    break;
                }
            } while (true);
        }
        parser_expect(TOKEN_COLON, "Expected ':' after match pattern");
        parser_advance();
        parser_skip_eol();

        // —— parse the body of this case ——
        StmtList *body = NULL, **body_tail = &body;
        while (true) {
            // break if we hit the end of the match block
            if (parser_match(TOKEN_R_BRACE) || parser_match(TOKEN_EOF))
                break;

            bool stop_for_header = false;
            TokenKind cur = parser->token.kind;

            // A NEGATIVE literal pattern, `-1:`, `-1, 2:` or `-5..-1:`: a `-`, a number, then what
            // follows a pattern. `-` was not among the header starts below, so `-1:` after a
            // statement arm was parsed as a statement of that arm and refused ("Expected
            // end-of-line after statement in match case"); the expression form had no such gap.
            // No statement begins with `-N:` or `-N,`, so this cannot take a statement for a header.
            if (cur == TOKEN_MINUS) {
                Lexer fork = *parser->lexer;
                Token n = lexer_next(&fork);
                if (n.kind == TOKEN_NUMBER) {
                    Token t1 = lexer_next(&fork);
                    if (t1.kind == TOKEN_COLON || t1.kind == TOKEN_COMMA) stop_for_header = true;
                    else if (t1.kind == TOKEN_DOT_DOT || t1.kind == TOKEN_DOT_DOT_EQUAL) {
                        Token t2 = lexer_next(&fork);
                        if (t2.kind == TOKEN_MINUS) t2 = lexer_next(&fork);
                        if (t2.kind == TOKEN_NUMBER || t2.kind == TOKEN_IDENTIFIER) {
                            Token t3 = lexer_next(&fork);
                            if (t3.kind == TOKEN_COLON || t3.kind == TOKEN_COMMA) stop_for_header = true;
                        }
                    }
                }
            }

            // allow numeric literals, char/string, bool literals, identifiers or `else`
            if (cur == TOKEN_NUMBER
            || cur == TOKEN_CHAR_LITERAL
            || cur == TOKEN_STRING_LITERAL
            || cur == TOKEN_KEYWORD_TRUE
            || cur == TOKEN_KEYWORD_FALSE
            || cur == TOKEN_IDENTIFIER
            || cur == TOKEN_KEYWORD_ELSE)
            {
                // fork the lexer so we don't consume anything
                Lexer fork = *parser->lexer;
                Token t1 = lexer_next(&fork);

                // Handle qualified names: Enum.Variant :
                while (t1.kind == TOKEN_DOT) {
                     Token t2 = lexer_next(&fork);
                     if (t2.kind == TOKEN_IDENTIFIER) {
                         t1 = lexer_next(&fork);
                     } else {
                         break;
                     }
                }

                if (t1.kind == TOKEN_COLON || t1.kind == TOKEN_COMMA) {
                    // single‐value header: X : or X , Y :
                    stop_for_header = true;
                }
                else if (t1.kind == TOKEN_DOT_DOT
                    || t1.kind == TOKEN_DOT_DOT_EQUAL)
                {
                    // maybe a range: X .. Y :
                    Token t2 = lexer_next(&fork);
                    if (t2.kind == TOKEN_CHAR_LITERAL
                    || t2.kind == TOKEN_STRING_LITERAL
                    || t2.kind == TOKEN_IDENTIFIER
                    || t2.kind == TOKEN_NUMBER)
                    {
                        Token t3 = lexer_next(&fork);
                        if (t3.kind == TOKEN_COLON || t3.kind == TOKEN_COMMA) {
                            stop_for_header = true;
                        }
                    }
                }
                else if (t1.kind == TOKEN_L_PAREN) {
                    // Constructor pattern: Variant(...) : — and a variant qualified by a generic
                    // INSTANCE, `Opt(i32).Some(v) :`, whose type arguments come first. Skip each
                    // balanced group and each `.name` after it; only `:` or `,` makes a header.
                    // The instance spelling was parsed as a statement of the previous arm and
                    // refused as "Expected end-of-line" (I.49).
                    Token t_after = t1;
                    while (t_after.kind == TOKEN_L_PAREN) {
                        int depth = 1;
                        while (depth > 0) {
                            Token t = lexer_next(&fork);
                            if (t.kind == TOKEN_EOF) break;
                            if (t.kind == TOKEN_L_PAREN) depth++;
                            else if (t.kind == TOKEN_R_PAREN) depth--;
                        }
                        if (depth != 0) break;
                        t_after = lexer_next(&fork);
                        while (t_after.kind == TOKEN_DOT) {
                            Token tn = lexer_next(&fork);
                            if (tn.kind != TOKEN_IDENTIFIER) break;
                            t_after = lexer_next(&fork);
                        }
                    }
                    if (t_after.kind == TOKEN_COLON || t_after.kind == TOKEN_COMMA) {
                        stop_for_header = true;
                    }
                }
            }

            if (stop_for_header) {
                break;
            }

            // otherwise it's a real statement inside this case
            Stmt *st = parse_stmt(arena, parser);
            *body_tail = stmt_list(arena, st);
            body_tail  = &(*body_tail)->next;

            parser_expect_eol("Expected end‐of‐line after statement in match case");
            parser_advance();
            parser_skip_eol();
        }

        // if we actually saw any statements, flush all buffered patterns with that body
        if (body) {
            *tail = stmt_match_case(arena, current_patterns, body);
            tail = &(*tail)->next;
            
            // reset for the next block
            current_patterns = NULL;
            pat_tail = &current_patterns;
            pending_count = 0;
        }

        // skip blank lines before the next pattern
        parser_skip_eol();
    }

    if (pending_count > 0) {
        // trailing patterns with no body → error
        fprintf(stderr, "[E100] Error Ln %li, Col %li: a `case` pattern with no body ends the "
                "block; give it an arm.\n", parser->line, parser->column);
        parser_show_line((long)(parser->line), (long)(parser->column));
        exit(1);
    }

    parser_expect(TOKEN_R_BRACE, "Expected '}' after match block");
    parser_advance();

    return stmt_match(arena, value, first, is_borrowed);
}



Stmt *parse_use_stmt(Arena* arena, Parser* parser) {
    // 1) target path — MUST call parse_path_expr, not parse_expr
    Expr *target = parse_path_expr(arena, parser);

    // 2) then the `as` keyword
    parser_expect(TOKEN_KEYWORD_AS, "Expected 'as' after use target");
    parser_advance();  // consume 'as'

    // 3) then the alias identifier
    parser_expect(TOKEN_IDENTIFIER,
                  "Expected alias name after 'as'");
    Id *alias = name_id(arena,
                  parser->token.length,
                  parser->token.start);
    parser_advance();  // consume the alias

    return stmt_use(arena, target, alias);
}

// unsafe { stmts... }
Stmt *parse_unsafe_stmt(Arena *arena, Parser *parser) {
    // 'unsafe' keyword already consumed
    parser_body_brace(parser);
    parser_expect(TOKEN_L_BRACE, "Expected '{' after unsafe");
    parser_advance(); // consume '{'
    
    StmtList *body = parse_stmt_list(arena, parser);
    
    parser_expect(TOKEN_R_BRACE, "Expected '}' after unsafe block");
    parser_advance(); // consume '}'
    
    return stmt_unsafe(arena, body);
}


#endif // PARSER_STMT_H 
