/* lir_emit.c -- a method of typed steps as text: the C the program is
   compiled from, and a dump for whoever reads the compiler's work. What is
   printed where is the plan's answer (src/lir.c); this file only spells it. */
#include "lir.h"
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- the dump ---- */

static const char *lir_type_text(const LirFunc *fn, int type) {
  return type == LIR_VOID ? "void" : fn->types[type].c_name;
}
static void lir_dump_values(const int *list, int n, Buf *out) {
  for (int i = 0; i < n; i++) buf_printf(out, "%sv%d", i ? ", " : " ", list[i]);
}
/* What the step's kind leaves open. */
static void lir_dump_detail(const LirFunc *fn, const LirStep *step, Buf *out) {
  switch (step->op) {
    case LIR_CONST_INT: buf_printf(out, " %lld", step->u.i); break;
    case LIR_CONST_FLOAT: buf_printf(out, " %.17g", step->u.f); break;
    case LIR_CONST_BOOL: buf_puts(out, step->u.i ? " true" : " false"); break;
    case LIR_CONST_STR:
      buf_puts(out, " \"");
      for (int i = 0; i < step->u.str.len; i++) {
        unsigned char ch = (unsigned char)step->u.str.bytes[i];
        if (ch < 32 || ch > 126 || ch == '"' || ch == '\\') buf_printf(out, "\\x%02x", ch);
        else buf_putn(out, (const char *)&ch, 1);
      }
      buf_puts(out, "\"");
      break;
    case LIR_LOAD: case LIR_STORE: buf_printf(out, " %s", fn->locals[step->u.local].c_name); break;
    case LIR_BINOP: buf_printf(out, " %s", lir_binop_info(step->u.binop)->name); break;
    case LIR_UNOP: buf_puts(out, step->u.unop == LIR_NEG ? " neg" : " not"); break;
    case LIR_CALL: buf_printf(out, " %s", fn->callees[step->u.callee].c_name); break;
    case LIR_CONST_NIL: case LIR_INT_TO_FLOAT: case LIR_IS_NIL: case LIR_POLL: case LIR_NOPS: break;
  }
}
static void lir_dump_place(const LirPlan *plan, int v, Buf *out) {
  if (!plan) return;
  if (plan->place[v] == LIR_HELD) buf_printf(out, " in _lt%d", plan->home[v]);
  else buf_puts(out, plan->place[v] == LIR_INLINE ? " inline" : " unread");
}
static void lir_dump_term(const LirFunc *fn, const LirTerm *term, Buf *out) {
  static const char *const names[] = {
    [LIR_OPEN] = "open", [LIR_JUMP] = "jump", [LIR_BRANCH] = "branch", [LIR_RETURN] = "return",
    [LIR_RETURN_VOID] = "return", [LIR_UNREACHABLE] = "unreachable",
  };
  buf_printf(out, "    %s", names[term->kind]);
  if (term->value >= 0) lir_dump_values(&term->value, 1, out);
  const LirEdge *edges[2];
  for (int i = 0, n = lir_edges(term, edges); i < n; i++) {
    buf_printf(out, "%s b%d", i ? " else" : "", edges[i]->target);
    if (!edges[i]->nargs) continue;
    buf_puts(out, " with");
    lir_dump_values(lir_edge_args(fn, edges[i]), edges[i]->nargs, out);
  }
  buf_puts(out, "\n");
}
void lir_dump(const LirFunc *fn, const LirPlan *plan, Buf *out) {
  buf_printf(out, "%s: %s\n", fn->name, lir_type_text(fn, fn->ret));
  for (int i = 0; i < fn->nlocals; i++)
    buf_printf(out, "  %s %s: %s\n", fn->locals[i].is_param ? "param" : "local", fn->locals[i].c_name, lir_type_text(fn, fn->locals[i].type));
  if (plan && plan->nframe) {
    buf_puts(out, "  frame");
    if (plan->frame_block) buf_printf(out, " in b%d", plan->frame_block);
    buf_puts(out, ":");
    for (int i = 0; i < plan->nframe; i++) {
      if (plan->frame[i] < fn->nlocals) buf_printf(out, " %s", fn->locals[plan->frame[i]].c_name);
      else buf_printf(out, " _lt%d", plan->frame[i] - fn->nlocals);
    }
    buf_puts(out, "\n");
  }
  for (int b = 0; b < fn->nblocks; b++) {
    const LirBlock *bb = &fn->blocks[b];
    buf_printf(out, "  b%d:\n", b);
    for (int i = 0; i < bb->nparams; i++) {
      buf_printf(out, "    v%d: %s = param", bb->first_param + i, lir_type_text(fn, fn->value_types[bb->first_param + i]));
      lir_dump_place(plan, bb->first_param + i, out);
      buf_puts(out, "\n");
    }
    for (int i = 0; i < bb->nsteps; i++) {
      const LirStep *step = &bb->steps[i];
      buf_puts(out, "    ");
      if (step->value >= 0) buf_printf(out, "v%d: %s = ", step->value, lir_type_text(fn, fn->value_types[step->value]));
      buf_puts(out, lir_op_info(step->op)->name);
      lir_dump_detail(fn, step, out);
      lir_dump_values(lir_operands(fn, step), step->noperands, out);
      if (step->value >= 0) lir_dump_place(plan, step->value, out);
      if (lir_collects(fn, step)) buf_puts(out, " collects");
      buf_puts(out, "\n");
    }
    lir_dump_term(fn, &bb->term, out);
  }
}

/* ---- the C ---- */

typedef struct {
  const LirFunc *fn;
  const LirPlan *plan;
  LirLineFn *line;
  void *context;
  Buf *out;
  const LirStep **step_of;   /* by value: the step that defines it, NULL for a parameter */
  unsigned char *labelled;   /* by block: a goto names it */
  unsigned char *framed;     /* by holder: the frame names it, and clears it where it is set up */
  int *source;               /* by C local: the one an edge's copies still have to fill it from, or -1 */
  int *readers;              /* by C local: how many of those copies read it */
  int *work;
  const char *err;
} LirPrinter;

static void lir_print_name(LirPrinter *pr, int holder) {
  if (holder < pr->fn->nlocals) buf_puts(pr->out, pr->fn->locals[holder].c_name);
  else buf_printf(pr->out, "_lt%d", holder - pr->fn->nlocals);
}
static void lir_print_int(long long i, Buf *out) {
  if (i == LLONG_MIN) buf_puts(out, "(-9223372036854775807LL - 1)");   /* its digits alone are past the type */
  else buf_printf(out, i < 0 ? "(%lldLL)" : "%lldLL", i);
}
/* SP_FLT is the runtime's Float type, which a build may narrow: the fewest
   digits that read back as the value are the ones the program wrote. */
static void lir_print_float(double f, Buf *out) {
  char digits[40];
  if (isnan(f)) { buf_puts(out, "((double)NAN)"); return; }
  if (isinf(f)) { buf_puts(out, f < 0 ? "(-(double)INFINITY)" : "((double)INFINITY)"); return; }
  for (int n = 15; n <= 17; n++) {
    snprintf(digits, sizeof digits, "%.*g", n, fabs(f));
    if (strtod(digits, NULL) == fabs(f)) break;
  }
  const char *point = strpbrk(digits, ".e") ? "" : ".0";
  buf_printf(out, signbit(f) ? "(-SP_FLT(%s%s))" : "SP_FLT(%s%s)", digits, point);
}
static void lir_print_value(LirPrinter *pr, int v);
static void lir_print_args(LirPrinter *pr, const LirStep *step) {
  for (int i = 0; i < step->noperands; i++) {
    if (i) buf_puts(pr->out, ", ");
    lir_print_value(pr, lir_operands(pr->fn, step)[i]);
  }
  buf_puts(pr->out, ")");
}
/* The step's value as an expression, in brackets wherever something around
   it could bind to a part of it. */
static void lir_print_expr(LirPrinter *pr, const LirStep *step) {
  Buf *out = pr->out;
  const int *operands = lir_operands(pr->fn, step);
  const char *runtime = lir_runtime_fn(pr->fn, step);
  if (step->text && !lir_takes_text(pr->fn, step)) pr->err = "a step that takes no text has one";
  if (runtime) {
    /* a division told where it stands names itself in the backtrace */
    if (step->text) buf_printf(out, "%s_at(%s, ", runtime, step->text);
    else buf_printf(out, "%s(", runtime);
    lir_print_args(pr, step);
    return;
  }
  switch (step->op) {
    case LIR_CONST_INT: lir_print_int(step->u.i, out); break;
    case LIR_CONST_FLOAT: lir_print_float(step->u.f, out); break;
    case LIR_CONST_BOOL: buf_puts(out, step->u.i ? "true" : "false"); break;
    case LIR_CONST_NIL: buf_puts(out, "NULL"); break;
    case LIR_CONST_STR:
      if (step->text) buf_puts(out, step->text);
      else pr->err = "a String literal has no text";
      break;
    case LIR_LOAD: buf_puts(out, pr->fn->locals[step->u.local].c_name); break;
    case LIR_BINOP:
      buf_puts(out, "(");
      lir_print_value(pr, operands[0]);
      buf_printf(out, " %s ", lir_binop_info(step->u.binop)->c_op);
      lir_print_value(pr, operands[1]);
      buf_puts(out, ")");
      break;
    case LIR_UNOP:
      buf_puts(out, step->u.unop == LIR_NEG ? "(-" : "(!");
      lir_print_value(pr, operands[0]);
      buf_puts(out, ")");
      break;
    case LIR_INT_TO_FLOAT:
      buf_puts(out, "((sp_float)");
      lir_print_value(pr, operands[0]);
      buf_puts(out, ")");
      break;
    case LIR_IS_NIL:
      buf_puts(out, "(");
      lir_print_value(pr, operands[0]);
      buf_puts(out, " == NULL)");
      break;
    case LIR_CALL:
      buf_printf(out, "%s(", pr->fn->callees[step->u.callee].c_name);
      lir_print_args(pr, step);
      break;
    case LIR_STORE: case LIR_POLL: case LIR_NOPS: break;   /* no value */
  }
}
static void lir_print_value(LirPrinter *pr, int v) {
  if (pr->plan->place[v] == LIR_HELD) buf_printf(pr->out, "_lt%d", pr->plan->home[v]);
  else lir_print_expr(pr, pr->step_of[v]);
}
static void lir_print_line(LirPrinter *pr, int node) {
  if (pr->line && node >= 0) pr->line(pr->context, node, pr->out);
}
/* A step that stands on its own; any other is printed by its readers, or not
   at all. */
static void lir_print_step(LirPrinter *pr, const LirStep *step) {
  int held = step->value >= 0 && pr->plan->place[step->value] == LIR_HELD;
  if (!held && lir_placing(pr->fn, step) != LIR_STAYS) return;
  lir_print_line(pr, step->node);
  buf_puts(pr->out, "    ");
  if (held) buf_printf(pr->out, "_lt%d = ", pr->plan->home[step->value]);
  if (step->op == LIR_STORE) {
    buf_printf(pr->out, "%s = ", pr->fn->locals[step->u.local].c_name);
    lir_print_value(pr, lir_operands(pr->fn, step)[0]);
  }
  else if (step->op == LIR_POLL) buf_puts(pr->out, step->text);
  else lir_print_expr(pr, step);
  buf_puts(pr->out, ";\n");
}

/* Fill C local `to` from the one it waits for, and queue that one if it
   waits too and nothing else has to read it first. */
static int lir_print_copy(LirPrinter *pr, int to, int nwork) {
  int from = pr->source[to];
  buf_printf(pr->out, "    _lt%d = _lt%d;\n", to, from);
  pr->source[to] = -1;
  if (!--pr->readers[from] && pr->source[from] >= 0) pr->work[nwork++] = from;
  return nwork;
}
/* An edge gives its block's parameters all their values at once. Each is
   written once nothing has to read its old value any more; where that never
   comes, the ones left form rings, and a ring is opened by putting one
   aside. Constants read nothing and come last. */
static void lir_print_edge_args(LirPrinter *pr, const LirEdge *e) {
  const LirPlan *plan = pr->plan;
  const int *args = lir_edge_args(pr->fn, e);
  int first = pr->fn->blocks[e->target].first_param, nwork = 0;
  for (int i = 0; i < e->nargs; i++) {
    if (plan->place[first + i] != LIR_HELD || plan->place[args[i]] != LIR_HELD || first + i == args[i]) continue;
    pr->source[plan->home[first + i]] = plan->home[args[i]];
    pr->readers[plan->home[args[i]]]++;
  }
  for (int i = 0; i < e->nargs; i++) {
    int to = plan->home[first + i];
    if (to >= 0 && pr->source[to] >= 0 && !pr->readers[to]) pr->work[nwork++] = to;
  }
  while (nwork) { int to = pr->work[--nwork]; nwork = lir_print_copy(pr, to, nwork); }
  for (int i = 0; i < e->nargs; i++) {
    int aside = plan->home[first + i];
    if (aside < 0 || pr->source[aside] < 0) continue;
    buf_printf(pr->out, "    { %s _lc = _lt%d;\n", pr->fn->types[plan->home_types[aside]].c_name, aside);
    int to = aside;
    for (; pr->source[to] != aside; to = pr->work[0]) lir_print_copy(pr, to, 0);
    buf_printf(pr->out, "    _lt%d = _lc; }\n", to);
    pr->source[to] = -1;
    pr->readers[aside] = 0;
  }
  for (int i = 0; i < e->nargs; i++) {
    if (plan->place[first + i] != LIR_HELD || plan->place[args[i]] == LIR_HELD) continue;
    buf_printf(pr->out, "    _lt%d = ", plan->home[first + i]);
    lir_print_value(pr, args[i]);
    buf_puts(pr->out, ";\n");
  }
}
/* Is there something to write on the way along an edge? */
static int lir_edge_writes(const LirPrinter *pr, const LirEdge *e) {
  int first = pr->fn->blocks[e->target].first_param;
  for (int i = 0; i < e->nargs; i++)
    if (pr->plan->place[first + i] == LIR_HELD && lir_edge_args(pr->fn, e)[i] != first + i) return 1;
  return 0;
}
/* A branch goes away on one edge and on to what is printed next on the
   other: where the block for a true condition comes next, it leaves on the
   opposite one. */
static int lir_leaves_on_false(const LirTerm *term, int b) {
  return term->edge.target == b + 1 && term->other.target != b + 1;
}
static void lir_print_goto(LirPrinter *pr, int target) { buf_printf(pr->out, "goto _lb%d;", target); }
static void lir_print_end(LirPrinter *pr, int b) {
  const LirTerm *term = &pr->fn->blocks[b].term;
  const LirEdge *stays = &term->edge;
  Buf *out = pr->out;
  if (term->kind != LIR_JUMP) lir_print_line(pr, term->node);
  switch (term->kind) {
    case LIR_RETURN:
      buf_puts(out, "    return ");
      lir_print_value(pr, term->value);
      buf_puts(out, ";\n");
      return;
    case LIR_RETURN_VOID: buf_puts(out, "    return;\n"); return;
    case LIR_UNREACHABLE: buf_puts(out, "    SP_UNREACHABLE();\n"); return;
    case LIR_OPEN: return;
    case LIR_BRANCH: {
      int flip = lir_leaves_on_false(term, b);
      const LirEdge *leaves = flip ? &term->other : &term->edge;
      if (!flip) stays = &term->other;
      buf_puts(out, flip ? "    if (!(" : "    if (");
      lir_print_value(pr, term->value);
      buf_puts(out, flip ? ")) " : ") ");
      if (lir_edge_writes(pr, leaves)) {
        buf_puts(out, "{\n");
        lir_print_edge_args(pr, leaves);
        buf_puts(out, "    ");
        lir_print_goto(pr, leaves->target);
        buf_puts(out, "\n    }\n");
      }
      else { lir_print_goto(pr, leaves->target); buf_puts(out, "\n"); }
      break;
    }
    case LIR_JUMP: break;
  }
  lir_print_edge_args(pr, stays);
  if (stays->target == b + 1) return;
  buf_puts(out, "    ");
  lir_print_goto(pr, stays->target);
  buf_puts(out, "\n");
}
static void lir_find_labels(LirPrinter *pr) {
  for (int b = 0; b < pr->fn->nblocks; b++) {
    const LirTerm *term = &pr->fn->blocks[b].term;
    const LirEdge *edges[2];
    int n = lir_edges(term, edges);
    if (n == 2) pr->labelled[(lir_leaves_on_false(term, b) ? &term->other : &term->edge)->target] = 1;
    for (int i = 0; i < n; i++) if (edges[i]->target != b + 1) pr->labelled[edges[i]->target] = 1;
  }
}

static const char *lir_zero(int type) {
  return type == LIR_INT ? "0" : type == LIR_FLOAT ? "0.0" : type == LIR_BOOL ? "false" : "NULL";
}
static int lir_holder_type(const LirPrinter *pr, int h) {
  return h < pr->fn->nlocals ? pr->fn->locals[h].type : pr->plan->home_types[h - pr->fn->nlocals];
}
/* Every C local is declared ahead of the steps, so that no goto passes a
   declaration, and holds nil or zero from there. Those the frame names get
   it where the frame is set up, before which nothing reads them: they stay
   in memory, and a way round the frame would pay for the write. */
static void lir_print_declarations(LirPrinter *pr) {
  const LirFunc *fn = pr->fn;
  for (int h = 0; h < fn->nlocals + pr->plan->nhomes; h++) {
    int type = lir_holder_type(pr, h);
    if (h < fn->nlocals && fn->locals[h].is_param) continue;
    buf_printf(pr->out, "    %s ", fn->types[type].c_name);
    lir_print_name(pr, h);
    if (pr->framed[h]) buf_puts(pr->out, ";\n");
    else buf_printf(pr->out, " = %s;\n", lir_zero(type));
  }
}
static void lir_print_frame(LirPrinter *pr) {
  const LirPlan *plan = pr->plan;
  buf_printf(pr->out, "    _gcf.h = (sp_gc_frame_hdr){0, %d};\n", plan->nframe);
  for (int i = 0; i < plan->nframe; i++) {
    if (pr->framed[plan->frame[i]]) {
      buf_puts(pr->out, "    ");
      lir_print_name(pr, plan->frame[i]);
      buf_puts(pr->out, " = NULL;\n");
    }
    buf_printf(pr->out, "    _gcf.p[%d] = SP_GC_ENTRY_PTR(", i);
    lir_print_name(pr, plan->frame[i]);
    buf_puts(pr->out, ");\n");
  }
  buf_puts(pr->out, "    SP_GC_ROOT_FRAME(_gcf);\n");
}
const char *lir_print(const LirFunc *fn, const LirPlan *plan, LirLineFn *line, void *context, Buf *out) {
  size_t nhomes = (size_t)plan->nhomes + 1;
  LirPrinter pr = { .fn = fn, .plan = plan, .line = line, .context = context, .out = out };
  pr.step_of = sp_xcalloc((size_t)fn->nvalues + 1, sizeof *pr.step_of);
  pr.labelled = sp_xcalloc((size_t)fn->nblocks + 1, 1);
  pr.source = sp_xmalloc(sizeof(int) * nhomes);
  pr.readers = sp_xcalloc(nhomes, sizeof(int));
  pr.work = sp_xcalloc(nhomes, sizeof(int));
  for (int i = 0; i < plan->nhomes; i++) pr.source[i] = -1;
  for (int b = 0; b < fn->nblocks; b++)
    for (int i = 0; i < fn->blocks[b].nsteps; i++)
      if (fn->blocks[b].steps[i].value >= 0) pr.step_of[fn->blocks[b].steps[i].value] = &fn->blocks[b].steps[i];
  pr.framed = sp_xcalloc((size_t)fn->nlocals + nhomes, 1);
  for (int i = 0; i < plan->nframe; i++) {
    int h = plan->frame[i];
    pr.framed[h] = h >= fn->nlocals || !fn->locals[h].is_param;
  }
  lir_find_labels(&pr);
  buf_puts(out, " {\n");
  if (plan->nframe) {
    buf_puts(out, "    SP_GC_SAVE();\n");
    buf_printf(out, "    struct { sp_gc_frame_hdr h; void **p[%d]; } _gcf;\n", plan->nframe);
  }
  lir_print_declarations(&pr);
  for (int b = 0; b < fn->nblocks; b++) {
    if (pr.labelled[b]) buf_printf(out, "  _lb%d:;\n", b);
    if (plan->nframe && b == plan->frame_block) lir_print_frame(&pr);
    for (int i = 0; i < fn->blocks[b].nsteps; i++) lir_print_step(&pr, &fn->blocks[b].steps[i]);
    lir_print_end(&pr, b);
  }
  buf_puts(out, "}\n");
  free(pr.step_of); free(pr.framed); free(pr.labelled); free(pr.source); free(pr.readers); free(pr.work);
  return pr.err;
}
