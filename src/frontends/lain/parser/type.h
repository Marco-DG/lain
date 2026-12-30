#ifndef PARSER_TYPE_H
#define PARSER_TYPE_H

// The arrow's effect row is parsed by the same function that parses a declaration's, which lives
// in decl.h — included after this file. Declared here so the ONE spelling has ONE parser: a
// second copy would be a second grammar for the same clause, which is the defect Part 7B removes.
static bool parse_effects_clause(Parser *parser, EffectSet *out);

#include "../parser.h"

// Forward declaration: defined in parser/expr.h (included after this file in parser.h)
Expr *parse_expr(Arena *arena, Parser *parser);

static Type *parse_type_core(Arena *arena, Parser *parser);

// SIMD vector sugar `<prim>x<N>` (u8x32, i32x4, f32x8) = Vec(N, prim). Returns a
// TYPE_VECTOR on a match, or NULL if `name` is not the sugar form (then it is an
// ordinary type name). The element must be a scalar primitive iN/uN (N=1..64) or
// f32/f64 — no primitive contains an 'x', so splitting at the first 'x' is safe,
// and a user type like `foox3` fails the primitive check and stays a plain name.
// A vector is a C `vector_size` type, which gcc and clang accept only at a POWER-OF-TWO size:
// `u8x3` compiled and emitted C neither compiler builds ("number of vector components 3 not a
// power of two"), and a 3-bit lane (`u3x4`) computed `vector_size(0)`. The lane count must be a
// power of two, at most 64, and a lane an 8/16/32/64-bit integer or f32/f64.
static void vector_shape_check(Parser *parser, Type *elem, isize lanes) {
    const char *why = NULL;
    if (lanes < 1 || lanes > 64 || (lanes & (lanes - 1)) != 0)
        why = "a vector's lane count must be a power of two, from 1 to 64";
    else if (!elem || elem->kind != TYPE_SIMPLE || !elem->base_type)
        why = "a vector's lane must be an integer or float type";
    else {
        short w = 0; bool sg = false;
        const char *n = elem->base_type->name; isize ln = elem->base_type->length;
        bool fl = ln == 3 && (strncmp(n, "f32", 3) == 0 || strncmp(n, "f64", 3) == 0);
        ast_parse_int_width(n, ln, &w, &sg);
        if (!fl && !(w == 8 || w == 16 || w == 32 || w == 64))
            why = "a vector's lane must be an 8, 16, 32 or 64-bit integer, or f32/f64";
    }
    if (why) _parser_error(parser, why);
}

static Type *try_parse_vector_sugar(Arena *arena, const char *name, isize len) {
    isize xp = -1;
    for (isize k = 1; k < len - 1; k++) if (name[k] == 'x') { xp = k; break; }
    if (xp < 0) return NULL;

    // element = name[0 .. xp)
    isize elen = xp;
    bool ok_elem = false;
    if ((name[0] == 'i' || name[0] == 'u') && elen >= 2) {
        bool digits = true; int v = 0;
        for (isize k = 1; k < elen; k++) {
            if (name[k] < '0' || name[k] > '9') { digits = false; break; }
            v = v * 10 + (name[k] - '0');
        }
        if (digits && v >= 1 && v <= 64) ok_elem = true;
    } else if (elen == 3 && (strncmp(name, "f32", 3) == 0 || strncmp(name, "f64", 3) == 0)) {
        ok_elem = true;
    }
    if (!ok_elem) return NULL;

    // lanes = name[xp+1 .. len), all digits, > 0
    long lanes = 0; bool ld = false;
    for (isize k = xp + 1; k < len; k++) {
        if (name[k] < '0' || name[k] > '9') return NULL;
        lanes = lanes * 10 + (name[k] - '0'); ld = true;
    }
    if (!ld || lanes <= 0) return NULL;

    Id *eid = id(arena, elen, name);
    return type_vector(arena, (isize)lanes, type_simple(arena, eid));
}

// `var` and `mov` are passing MODES: how a parameter is taken, a result given, a binding held. They
// are not part of a type. Read as one, `v var i32` in a variant and `u var T | none` held an ADDRESS
// where the value was expected, `y var i32 = x` used 5 as a pointer, and a cast or @sizeof dropped the
// mode. So a mode is read only by parse_moded_type, which the parameters and results call, and a type
// anywhere else refuses it, at any depth. `help` is the spelling that is meant.
static void parser_refuse_mode(Parser *parser, const char *help) {
  bool mv = parser_match(TOKEN_KEYWORD_MOV);
  fprintf(stderr, "[E100] Error Ln %li, Col %li: `%s` is a passing mode, not part of a type: a parameter, "
          "a result or a binding has one, and a type does not.\n", (long)parser->line, (long)parser->column,
          mv ? "mov" : "var");
  parser_show_line((long)parser->line, (long)parser->column);
  if (help) fprintf(stderr, "   = help: %s\n", help);
  exit(1);
}
// `name var T` / `name mov T` where only the prefix form is a declaration
static void parser_refuse_named_mode(Parser *parser, const Id *name, bool binding) {
  char h[256];
  int n = (int)(name->length > 60 ? 60 : name->length);
  if (parser_match(TOKEN_KEYWORD_VAR))
    snprintf(h, sizeof h, "a reference to a place is bound with no type: `var %.*s = var place`", n, name->name);
  else if (parser_match(TOKEN_KEYWORD_MOV))
    snprintf(h, sizeof h, binding ? "the mode goes before the name: `mov %.*s T = value`"
                                  : "the mode goes before the name: `mov %.*s T`", n, name->name);
  else return;
  parser_refuse_mode(parser, h);
}
static Type *parse_union_tail(Arena *arena, Parser *parser, Type *t);
// A length written where nothing keeps it (kl1; lower.h, ir_refuse_len, says where one is kept).
static void diagnostic_show_line(isize line, isize col);   // sema.h
static void parser_refuse_len(Parser *parser, const Type *t, const char *where) {
  if (!t || t->kind != TYPE_ARRAY || t->array_len >= 0 || !t->size_expr) return;
  fprintf(stderr, "[E132] Error Ln %li, Col %li: the length written in the type of %s would be silently ignored. A slice's length is "
          "kept on a parameter (`s u8[<= 4]`), on a function's result and on a field of a struct. Here, write `u8[]` and test "
          "`.len` where it matters.\n", (long)parser->line, (long)parser->column, where);
  diagnostic_show_line(parser->line, parser->column);
  exit(1);
}
// `mov name T`: T owned. A union owns its value, as a result `mov T | none` does.
static Type *type_prefix_move(Arena *arena, Type *t) {
  if (!t || t->kind != TYPE_UNION || !t->element_type) return type_move(arena, t);
  t->element_type = type_move(arena, t->element_type);     // t was just parsed: no other use has it
  return type_move(arena, t);
}
static Type *parse_moded_core(Arena *arena, Parser *parser) {
  bool mv = parser_match(TOKEN_KEYWORD_MOV), vr = parser_match(TOKEN_KEYWORD_VAR);
  if (mv || vr) parser_advance();
  Type *t = parse_type_core(arena, parser);
  return mv ? type_move(arena, t) : vr ? type_mut(arena, t) : t;
}
// A parameter's or a result's type, with the mode that may stand before it: `mov *u8 | none`.
Type *parse_moded_type(Arena *arena, Parser *parser) {
  return parse_union_tail(arena, parser, parse_moded_core(arena, parser));
}

// A type is a core type optionally followed by union markers: `T | m1 | m2`.
// `|` binds looser than every prefix/suffix, so `*File | none` = `(*File) | none`
// and `T[] | A` = `(T[]) | A`. This is the one construct for optionality
// (`T | none`) and errors (`T | NotFound | Denied`).
Type *parse_type(Arena *arena, Parser *parser) {
  return parse_union_tail(arena, parser, parse_type_core(arena, parser));
}
static Type *parse_union_tail(Arena *arena, Parser *parser, Type *t) {
  if (parser_match(TOKEN_PIPE)) {
    IdList *markers = NULL, **mt = &markers;
    while (parser_match(TOKEN_PIPE)) {
      parser_advance();  // consume '|'
      parser_expect(TOKEN_IDENTIFIER, "Expected a marker name after '|' in a union type");
      Id *m = id(arena, parser->token.length, parser->token.start);
      parser_advance();
      IdList *node = arena_push_aligned(arena, IdList);
      node->id = m; node->next = NULL; node->fields = NULL;
      // F3.4 payload marker: `Marker(field type, ...)` — data-carrying error.
      // Parens (not braces) avoid ambiguity with a following block `{`, and match
      // the construction syntax `Marker(v)`.
      if (parser_match(TOKEN_L_PAREN)) {
        parser_advance();  // consume '('
        DeclList **ft = &node->fields;
        while (!parser_match(TOKEN_R_PAREN) && !parser_match(TOKEN_EOF)) {
          parser_skip_eol();
          if (parser_match(TOKEN_R_PAREN)) break;
          bool fmov = parser_match(TOKEN_KEYWORD_MOV);   // `mov h T`, as a variant's field
          if (fmov) parser_advance();
          parser_expect(TOKEN_IDENTIFIER, "Expected marker field name");
          Id *fname = id(arena, parser->token.length, parser->token.start);
          parser_advance();
          if (parser_match(TOKEN_KEYWORD_MOV)) parser_refuse_named_mode(parser, fname, false);
          Type *ftype = parse_type(arena, parser);
          parser_refuse_len(parser, ftype, "a marker's field");
          if (fmov) ftype = type_prefix_move(arena, ftype);
          *ft = decl_list(arena, decl_variable(arena, fname, ftype));
          ft = &(*ft)->next;
          if (parser_match(TOKEN_COMMA)) parser_advance();
          else if (!parser_match(TOKEN_R_PAREN)) parser_skip_eol();
        }
        parser_expect(TOKEN_R_PAREN, "Expected ')' after marker fields");
        parser_advance();
      }
      *mt = node; mt = &node->next;
    }
    parser_refuse_len(parser, t, "a union's value");
    // `mov T | m` owns the union as `mov q T | m` does (ou1): the mode goes on the union too, so a
    // use carries its ownership past sema's shared enum (see union_lower).
    bool owned_value = t->mode == MODE_OWNED;
    t = type_union(arena, t, markers);
    if (owned_value) t->mode = MODE_OWNED;
  }
  return t;
}

// parse any (possibly nested) type e.g. `Foo[][]`, `Bar:[3]`, and `mov Foo`
static Type *parse_type_core(Arena *arena, Parser *parser) {
  Type *base_type = NULL;



  // 1) prefixes: pointers, etc.

  if (parser_match(TOKEN_ASTERISK)) {
    parser_advance();

    // `*var T` — a WRITABLE raw pointer (pointer to a MUTABLE T), reusing `var`,
    // Lain's mutability keyword. `*T` is const-pointee (emits `const T*`, read-only);
    // `*var T` is mutable-pointee (emits `T*`), so `*p = …` is allowed in `unsafe`.
    // Consume `var` HERE so the pointee parsed below is plain T, not a mutable-borrow
    // wrapper (which used to mis-lower `*var i32` to a `const int32_t**` double ptr).
    // `*volatile T`, `*volatile var T`: every access through the pointer is kept (a device
    // register). `volatile` is a word here, not a reserved one: it qualifies only when a type
    // follows it, so a type named `volatile` still parses as `*volatile`.
    bool ptr_volatile = false;
    if (parser_is_word(parser, "volatile")) {
        Token nx = lexer_peek(parser->lexer);
        if (nx.kind == TOKEN_IDENTIFIER || nx.kind == TOKEN_KEYWORD_VAR || nx.kind == TOKEN_ASTERISK ||
            nx.kind == TOKEN_KEYWORD_FUNC) {
            parser_advance();
            ptr_volatile = true;
        }
    }
    bool ptr_mutable = false;
    if (parser_match(TOKEN_KEYWORD_VAR)) {
        parser_advance();
        ptr_mutable = true;
    }

    // *func(P..)R [effects ...] — non-capturing function-pointer type. The trailing row is the
    // arrow's effect bound, in the same position and spelling as on a declaration: silence means
    // ∅ (total and pure). `*proc(P..)R` was the two-point version of this and is gone.
    if (parser_match(TOKEN_KEYWORD_PROC)) {
      parser_error("`*proc(...)` was removed: a function-pointer type carries an effect ROW. "
                   "Write `*func(...) RET effects io` — or the full `effects io, diverge, raises, "
                   "alloc` for what `*proc` used to mean");
    }
    if (parser_match(TOKEN_KEYWORD_FUNC) && ptr_volatile) {
      parser_error("a function pointer cannot be `volatile`: a call is not a memory access. "
                   "Write `*func(...)`");
    }
    if (parser_match(TOKEN_KEYWORD_FUNC)) {
      parser_advance(); // consume func
      parser_expect(TOKEN_L_PAREN, "Expected '(' after 'func' in function-pointer type");
      parser_advance(); // consume '('
      TypeList *params = NULL, *tail = NULL;
      if (!parser_match(TOKEN_R_PAREN)) {
        for (;;) {
          Type *pt = parse_moded_core(arena, parser);
          parser_refuse_len(parser, pt, "a function type's parameter");
          TypeList *node = type_list(arena, pt);
          if (!params) params = node; else tail->next = node;
          tail = node;
          if (parser_match(TOKEN_COMMA)) { parser_advance(); continue; }
          break;
        }
      }
      parser_expect(TOKEN_R_PAREN, "Expected ')' after function-pointer parameter types");
      parser_advance(); // consume ')'
      // Optional return type: present iff the next token can start a type.
      Type *ret = NULL;
      if (parser_match(TOKEN_IDENTIFIER) || parser_match(TOKEN_ASTERISK) ||
          parser_match(TOKEN_KEYWORD_MOV) || parser_match(TOKEN_KEYWORD_VAR) ||
          parser_match(TOKEN_QUESTION)) {
        ret = parse_moded_core(arena, parser);
        parser_refuse_len(parser, ret, "a function type's result");
      }
      EffectSet row = 0; (void)parse_effects_clause(parser, &row);
      return type_func(arena, params, ret, row);
    }

    Type *inner = parse_type_core(arena, parser);
    // `*` is a RAW POINTER, and only that. Arrays and slices are always passed
    // by reference, so they never take a `*`: a fixed array is `T[N]`, a slice
    // `T[]` / `T[n]` / `T[>= n]`, a sentinel string `T[:S]`. The `*` belongs
    // solely to raw pointers: `*T`, `**T`, `*void`, and function pointers
    // (handled above). Reject `*` before any array or slice type.
    if (inner->kind == TYPE_ARRAY || inner->kind == TYPE_SLICE) {
        parser_error("'*' is not allowed before an array or slice type. "
                     "Arrays and slices are always by reference: write 'T[N]', "
                     "'T[]', or 'T[:S]' without '*'. '*' is only for raw pointers "
                     "('*T', '*void', function pointers).");
    }
    {
        Type *pt = type_pointer(arena, inner);
        if (ptr_mutable) pt->pointee_mutable = true;   // `*var T` → writable pointee (non-const)
        if (ptr_volatile) pt->pointee_volatile = true; // `*volatile T` → every access kept
        return pt;
    }
  }
  
  if (parser_match(TOKEN_KEYWORD_MOV) || parser_match(TOKEN_KEYWORD_VAR)) parser_refuse_mode(parser, NULL);

  // `?T` is retired: there is one construct, `T | markers`. Write `T | none`.
  if (parser_match(TOKEN_QUESTION)) {
    parser_error("`?T` is not a type — write `T | none` (a value, or the `none` marker). "
                 "Optionality and errors are the one construct `T | markers`.");
  }

  // The meta-type `type` — the type of a type parameter (`T type`). A parameter
  // of this type is a generic type parameter.
  if (parser_match(TOKEN_KEYWORD_TYPE)) {
    parser_advance();
    return type_meta(arena);
  }

  // 2) parse a simple identifier type (e.g. "Foo", "int", "std.sub.Type")
  parser_expect(TOKEN_IDENTIFIER, "Expected type name");
  Token start = parser->token;
  isize tn_line = parser->line, tn_col = parser->column;
  parser_advance();

  Token end = start;
  while (parser_match(TOKEN_DOT)) {
      parser_advance(); // .
      parser_expect(TOKEN_IDENTIFIER, "Expected identifier after dot");
      end = parser->token;
      parser_advance();
  }

  // A dotted type name is module-qualified (`dep.Widget`) — the real type is the
  // LAST segment, which the glob binds by its bare name (there are no nested
  // types, so a dot here always means module qualification).
  if (start.start == end.start) names_note_type(end.start, end.length, tn_line, tn_col);
  Id *type_name = start.start == end.start ? name_id(arena, end.length, end.start)
                : name_id_of(arena, start.start, (isize)(end.start - start.start) - 1, end.length, end.start);

  base_type = type_simple(arena, type_name);

  // Builtin SIMD vector sugar `<prim>x<N>` (u8x32, i32x4, …) = Vec(N, prim).
  // Only a bare, unqualified name (start.start == end.start ⇒ no dotted qualifier).
  if (start.start == end.start) {
    Type *sugar = try_parse_vector_sugar(arena, end.start, end.length);
    if (sugar) { vector_shape_check(parser, sugar->element_type, sugar->array_len); return sugar; }
  }

  // Builtin SIMD vector `Vec(N, T)` — N lanes of element type T. Recognized here,
  // before generic type-application, because N is a NUMBER (not a type), so the
  // generic-arg path (which parses every argument as a type) cannot express it.
  // Only the bare, unqualified `Vec` is the builtin (start.start == end.start ⇒
  // no dotted qualifier); `mymod.Vec` stays a user type.
  if (start.start == end.start && end.length == 3 && strncmp(end.start, "Vec", 3) == 0
      && parser_match(TOKEN_L_PAREN)) {
    parser_advance(); // '('
    parser_expect(TOKEN_NUMBER, "Vec(N, T): expected a lane count N");
    isize lanes = (isize)parse_numeric_literal(parser->token.start, parser->token.length);
    parser_advance();
    parser_expect(TOKEN_COMMA, "Vec(N, T): expected ',' after the lane count");
    parser_advance();
    Type *elem = parse_type_core(arena, parser);
    parser_expect(TOKEN_R_PAREN, "Vec(N, T): expected ')' after the element type");
    parser_advance();
    vector_shape_check(parser, elem, lanes);
    return type_vector(arena, lanes, elem);
  }

  // Generic type-application in type position: `Name(T1, T2, …)` (e.g. Vec(i32)).
  if (parser_match(TOKEN_L_PAREN)) {
    parser_advance(); // '('
    TypeList *targs = NULL, *tt = NULL;
    if (!parser_match(TOKEN_R_PAREN)) {
      for (;;) {
        // A const-generic argument is a VALUE: `Buf(4)` for `type Buf(N usize)`. A number is
        // one unambiguously; a name (`Buf(SIZE)`) parses as a type and is told apart from one
        // when the template's parameter says which it wants (mono_resolve_type_apps).
        Type *arg;
        if (parser_match(TOKEN_NUMBER)) {
          long long v = parse_numeric_literal(parser->token.start, parser->token.length);
          parser_advance();
          arg = arena_push_aligned(arena, Type);
          memset(arg, 0, sizeof *arg);
          arg->kind = TYPE_CONST;
          arg->size_expr = expr_literal(arena, v);
          arg->array_len = -1;
        } else {
          arg = parse_type_core(arena, parser);
        }
        TypeList *node = type_list(arena, arg);
        if (!targs) targs = node; else tt->next = node;
        tt = node;
        if (parser_match(TOKEN_COMMA)) { parser_advance(); continue; }
        break;
      }
    }
    parser_expect(TOKEN_R_PAREN, "Expected ')' after type arguments");
    parser_advance();
    base_type = type_application(arena, type_name, targs);
  }

  // 3) allow array/slice suffixes
  while (parser_match(TOKEN_L_BRACKET)) {
    parser_advance(); // consume '['

    if (parser_match(TOKEN_COLON)) {
      parser_advance(); // consume ':'
      // ★ A SENTINEL IS 0, SPELLED `0`. The type kept the sentinel's TEXT and compared it, and
      // nothing else read it: the IR has no sentinel, and a string literal is terminated by the
      // NUL C writes. So `u8[:'a']` accepted "hello" and promised an 'a' nothing wrote, and
      // `u8[:'\0']` was refused where `u8[:0]` was expected. A string sentinel lost its quotes
      // twice, so `u8[:"ab"]` and `u8[:"cd"]` were one type. One spelling keeps the rule trivial.
      if (!(parser_match(TOKEN_NUMBER) && parser->token.length == 1 && parser->token.start[0] == '0')) {
        const char *tx = parser->token.start;
        int tl = (int)parser->token.length;
        bool lit = parser_match(TOKEN_NUMBER) || parser_match(TOKEN_CHAR_LITERAL) ||
                   parser_match(TOKEN_STRING_LITERAL);
        bool is_str = parser_match(TOKEN_STRING_LITERAL);
        // the same value spelled another way: '\0', '\x00', "\0", 0x0, 0b00
        const char *v = tx; int vl = tl;
        if (parser_match(TOKEN_CHAR_LITERAL) && vl >= 2) { v++; vl -= 2; }
        bool zero = false;
        if (!parser_match(TOKEN_NUMBER))
          zero = (vl == 2 && v[0] == '\\' && v[1] == '0') ||
                 (vl == 4 && v[0] == '\\' && v[1] == 'x' && v[2] == '0' && v[3] == '0');
        else {
          int i = (vl > 2 && v[0] == '0' && strchr("xXbBoO", v[1])) ? 2 : 0;
          zero = i < vl;
          for (; i < vl; i++) if (v[i] != '0' && v[i] != '_') zero = false;
        }
        char et[64] = "T";
        if (base_type && base_type->kind == TYPE_SIMPLE && base_type->base_type)
          snprintf(et, sizeof et, "%.*s", (int)base_type->base_type->length, base_type->base_type->name);
        char m[384];
        int o = snprintf(m, sizeof m, "a slice's sentinel is 0, written `%s[:0]`: it is the terminator "
                         "the emitted C writes and a C API scans for", et);
        const char *q = is_str ? "\"" : "";
        if (lit && zero)
          snprintf(m + o, sizeof m - (size_t)o, "; `%s[:%s%.*s%s]` is that value spelled another way.",
                   et, q, tl, tx, q);
        else if (lit)
          snprintf(m + o, sizeof m - (size_t)o, "; `%s[:%s%.*s%s]` would be a terminator nothing writes.",
                   et, q, tl, tx, q);
        else
          snprintf(m + o, sizeof m - (size_t)o, ".");
        parser_error(m);
      }
      parser_advance(); // consume the 0
      parser_expect(TOKEN_R_BRACKET, "Expected ']' after slice sentinel");
      parser_advance(); // consume ']'
      base_type = type_slice(arena, base_type);

    } else {
      // [N] fixed, [] plain dynamic, or [expr]/[relop expr] sized slice
      isize array_len = -1;
      Expr *size_expr = NULL;
      TokenKind size_relop = TOKEN_EQUAL_EQUAL; // default: equality

      if (parser_match(TOKEN_NUMBER)) {
        // F-004: use numeric-literal parser to support hex/bin/oct/underscore
        array_len = (isize)parse_numeric_literal(parser->token.start,
                                                  parser->token.length);
        // Spec 07: N is a compile-time constant GREATER THAN ZERO (I.84). `i32[0]` was accepted.
        if (array_len <= 0) {
            fprintf(stderr, "[E100] Error Ln %li, Col %li: an array's length is a constant greater "
                    "than zero, and this one is %lld. For no elements, use an empty slice.\n",
                    (long)parser->line, (long)parser->column, (long long)array_len);
            parser_show_line((long)((long)parser->line), (long)((long)parser->column));
            exit(1);
        }
        parser_advance(); // consume the number
      } else if (!parser_match(TOKEN_R_BRACKET)) {
        // Anything before ']' that is not a number is a size constraint.
        // Optional leading relational operator: i32[>= n], i32[< n]
        TokenKind tok = parser->token.kind;
        if (tok == TOKEN_ANGLE_BRACKET_LEFT         ||
            tok == TOKEN_ANGLE_BRACKET_LEFT_EQUAL   ||
            tok == TOKEN_ANGLE_BRACKET_RIGHT        ||
            tok == TOKEN_ANGLE_BRACKET_RIGHT_EQUAL  ||
            tok == TOKEN_BANG_EQUAL                 ||
            tok == TOKEN_EQUAL_EQUAL) {
          size_relop = tok;
          parser_advance();
        }
        size_expr = parse_expr(arena, parser);
      }

      parser_expect(TOKEN_R_BRACKET, "Expected ']' after '[' in array type");
      parser_advance(); // consume ']'

      if (size_expr) {
        base_type = type_sized_array(arena, base_type, size_expr, size_relop);
      } else {
        base_type = type_array(arena, base_type, array_len);
      }
    }
  }

  return base_type;
}

#endif // PARSER_TYPE_H