/* lir_emit.c -- a method of typed steps as text, for whoever reads the
   compiler's work. */
#include "lir.h"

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
    buf_printf(out, "  frame in b%d:", plan->frame_block);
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
