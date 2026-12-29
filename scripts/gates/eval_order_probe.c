// eval_order_probe.c: what eval_order.py must report (bad_*) and must not (good_*). Read by eval_order_gate.sh, never compiled.
typedef struct Block { int id; } Block;
typedef struct Low { Block *cur; int next, other; int pos[4]; } Low;
Block other_block; int counter;
void store(Block *b, int v); void two(int a, int b); int pure(int a);
static int lower(Low *c, int e) { if (e) c->cur = &other_block; return c->next++; }
static int deep(Low *c, int e) { return e > 3 ? deep(c, e - 1) : lower(c, e); }
static void out(int *p) { *p = 1; }
static int out2(int *p) { out(p); return 2; }
static int tick(void) { return ++counter; }
static int say(int c) { if (c) { store(0, 1); exit(70); } return c; }
static int (*slot)(Low *, int) = lower;
static int here(Low *c, int v) { store(c->cur, v); return v; }

void bad_argument(Low *c) { store(c->cur, lower(c, 1)); }
void bad_argument_deep(Low *c) { store(c->cur, pure(1 + deep(c, 5))); }
void bad_two_calls(Low *c) { two(lower(c, 0), lower(c, 0)); }
int  bad_operands(Low *c) { return lower(c, 0) - lower(c, 0); }
int  bad_read_operand(Low *c) { return c->next + lower(c, 0); }
void bad_global(void) { two(counter, tick()); }
void bad_out_parameter(void) { int x = 0; two(x, out2(&x)); }
void bad_index(Low *c, int *a) { a[c->next] = lower(c, 0); }
void bad_compound(Low *c) { c->next += lower(c, 0); }
void bad_initialiser(Low *c) { int a[2] = { lower(c, 0), lower(c, 0) }; two(a[0], a[1]); }
void bad_step(int *a, int i) { two(a[i++], i); }
void bad_value(Low *c, int (*f)(Low *, int)) { store(c->cur, f(c, 1)); }
void bad_in_branch(Low *c, int e) { store(c->cur, e ? lower(c, e) : 0); }

void good_statements(Low *c) { int v = lower(c, 1); store(c->cur, v); }
void good_nested(Low *c) { here(c, lower(c, 1)); }
void good_and(Low *c) { if (lower(c, 1) && c->cur) store(c->cur, 1); }
int  good_choice(Low *c) { return lower(c, 1) ? c->next : c->other; }
void good_other_field(Low *c) { two(c->other, tick()); }
void good_fields_of_a_local(void) { Low a; two(a.other, out2(&a.next)); }
void good_chain(Low *c) { Low a; a.next = a.other = c->next; two(a.next, 0); }
void good_array_name(Low *c) { two(c->pos != 0, out2(&c->pos[1])); }
void good_message(int a) { two(say(a), say(a)); }
int  good_assignment(Low *c) { c->next = lower(c, 0); return c->next; }
