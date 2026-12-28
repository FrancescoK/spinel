/* lir.c -- typed steps in basic blocks: building a method, what each kind of
   step does, and the checks and plans made over it. See lir.h.

   Nothing here reads the program's source or the analysis: a method is
   built from answers its caller already has. */
#include "lir.h"
#include "builtin_ops.h"
#include <stdlib.h>
#include <string.h>

/* ---- building ---- */

static void *lir_grow(void *items, int need, int *cap, size_t size) {
  if (need <= *cap) return items;
  int n = *cap ? *cap * 2 : 8;
  while (n < need) n *= 2;
  *cap = n;
  return sp_xrealloc(items, (size_t)n * size);
}
static void lir_misuse(LirFunc *fn, const char *what) {
  if (!fn->misuse) fn->misuse = what;
}
static const char *lir_keep(LirFunc *fn, const char *s) {
  fn->strings = lir_grow(fn->strings, fn->nstrings + 1, &fn->cap_strings, sizeof *fn->strings);
  return fn->strings[fn->nstrings++] = sp_xstrdup(s);
}
static int lir_add_type(LirFunc *fn, TyKind ty, const char *c_name) {
  fn->types = lir_grow(fn->types, fn->ntypes + 1, &fn->cap_types, sizeof *fn->types);
  fn->types[fn->ntypes] = (LirType){ ty, lir_keep(fn, c_name) };
  return fn->ntypes++;
}
LirFunc *lir_func_new(const char *name) {
  LirFunc *fn = sp_xcalloc(1, sizeof *fn);
  fn->name = lir_keep(fn, name);
  fn->ret = LIR_VOID;
  lir_add_type(fn, TY_INT, "sp_int");       /* LIR_INT, LIR_FLOAT, LIR_BOOL */
  lir_add_type(fn, TY_FLOAT, "sp_float");
  lir_add_type(fn, TY_BOOL, "sp_bool");
  return fn;
}
void lir_func_free(LirFunc *fn) {
  if (!fn) return;
  for (int i = 0; i < fn->nblocks; i++) free(fn->blocks[i].steps);
  for (int i = 0; i < fn->nstrings; i++) free(fn->strings[i]);
  free(fn->types); free(fn->locals); free(fn->callees); free(fn->blocks);
  free(fn->value_types); free(fn->operands); free(fn->strings);
  free(fn);
}

static int lir_type_ok(LirFunc *fn, int type, int void_ok) {
  if ((type >= 0 && type < fn->ntypes) || (void_ok && type == LIR_VOID)) return 1;
  lir_misuse(fn, "a type is not one of the method's");
  return 0;
}
void lir_set_ret_type(LirFunc *fn, int type) {
  if (lir_type_ok(fn, type, 1)) fn->ret = type;
}
/* A user object's subclasses are types of their own, as in C: a value goes
   from one to another through a cast, which no step makes. The search is
   over the kinds of pointer one method names, which are few. */
int lir_type(LirFunc *fn, Repr r, const char *c_name) {
  if (r.big || r.cell == RC_HEAP) return LIR_NO_TYPE;
  if (r.kind == RK_SCALAR)
    return r.as_ty == TY_INT ? LIR_INT : r.as_ty == TY_FLOAT ? LIR_FLOAT : r.as_ty == TY_BOOL ? LIR_BOOL : LIR_NO_TYPE;
  if (r.kind != RK_PTR || r.exc) return LIR_NO_TYPE;
  if (r.as_ty == TY_STRING ? !r.handle : !ty_is_object(r.as_ty)) return LIR_NO_TYPE;
  for (int i = LIR_FIRST_POINTER; i < fn->ntypes; i++)
    if (fn->types[i].ty == r.as_ty) return i;
  return lir_add_type(fn, r.as_ty, c_name);
}
int lir_local(LirFunc *fn, int type, const char *c_name, int is_param) {
  if (!lir_type_ok(fn, type, 0)) return -1;
  fn->locals = lir_grow(fn->locals, fn->nlocals + 1, &fn->cap_locals, sizeof *fn->locals);
  fn->locals[fn->nlocals] = (LirLocal){ type, lir_keep(fn, c_name), is_param != 0 };
  return fn->nlocals++;
}
/* The list is copied into fn->operands; answers where it starts. */
static int lir_add_operands(LirFunc *fn, const int *list, int n) {
  int first = fn->noperands;
  fn->operands = lir_grow(fn->operands, first + n, &fn->cap_operands, sizeof *fn->operands);
  for (int i = 0; i < n; i++) fn->operands[first + i] = list[i];
  fn->noperands += n;
  return first;
}
int lir_callee(LirFunc *fn, const char *c_name, int ret, const int *param_types, int nparams, int cannot_collect) {
  if (!lir_type_ok(fn, ret, 1)) return -1;
  for (int i = 0; i < nparams; i++) if (!lir_type_ok(fn, param_types[i], 0)) return -1;
  fn->callees = lir_grow(fn->callees, fn->ncallees + 1, &fn->cap_callees, sizeof *fn->callees);
  fn->callees[fn->ncallees] =
    (LirCallee){ lir_keep(fn, c_name), ret, lir_add_operands(fn, param_types, nparams), nparams, cannot_collect != 0 };
  return fn->ncallees++;
}

static int lir_new_value(LirFunc *fn, int type) {
  fn->value_types = lir_grow(fn->value_types, fn->nvalues + 1, &fn->cap_values, sizeof *fn->value_types);
  fn->value_types[fn->nvalues] = type;
  return fn->nvalues++;
}
int lir_block(LirFunc *fn, const int *param_types, int nparams) {
  for (int i = 0; i < nparams; i++) if (!lir_type_ok(fn, param_types[i], 0)) return -1;
  LirBlock bb = { .first_param = fn->nvalues, .nparams = nparams,
                  .term = { .kind = LIR_OPEN, .value = -1, .node = -1 } };
  for (int i = 0; i < nparams; i++) lir_new_value(fn, param_types[i]);
  fn->blocks = lir_grow(fn->blocks, fn->nblocks + 1, &fn->cap_blocks, sizeof *fn->blocks);
  fn->blocks[fn->nblocks] = bb;
  return fn->nblocks++;
}
int lir_block_param(const LirFunc *fn, int block, int i) {
  if (block < 0 || block >= fn->nblocks || i < 0 || i >= fn->blocks[block].nparams) return -1;
  return fn->blocks[block].first_param + i;
}

/* The block, if it is still open to a step or a terminator. */
static LirBlock *lir_open_block(LirFunc *fn, int block) {
  if (block < 0 || block >= fn->nblocks) { lir_misuse(fn, "a step is put in a block that does not exist"); return NULL; }
  if (fn->blocks[block].term.kind == LIR_OPEN) return &fn->blocks[block];
  lir_misuse(fn, "a step is put after the end of its block");
  return NULL;
}
static int lir_values_ok(LirFunc *fn, const int *list, int n) {
  for (int i = 0; i < n; i++)
    if (list[i] < 0 || list[i] >= fn->nvalues) { lir_misuse(fn, "a step is given an operand that is no value"); return 0; }
  return 1;
}
/* Append a step, with a new value of type `type` unless that is LIR_VOID.
   The step is returned for its caller to fill in, and is good until the next
   is added; NULL where it cannot be built. */
static LirStep *lir_add_step(LirFunc *fn, int block, LirOp op, int type, const int *operands, int n, int node) {
  LirBlock *bb = lir_open_block(fn, block);
  if (!bb || !lir_type_ok(fn, type, 1) || !lir_values_ok(fn, operands, n)) return NULL;
  bb->steps = lir_grow(bb->steps, bb->nsteps + 1, &bb->cap_steps, sizeof *bb->steps);
  LirStep *step = &bb->steps[bb->nsteps++];
  *step = (LirStep){ .op = op, .value = type == LIR_VOID ? -1 : lir_new_value(fn, type),
                     .first = lir_add_operands(fn, operands, n), .noperands = n, .node = node };
  return step;
}
int lir_const_int(LirFunc *fn, int block, long long i, int node) {
  LirStep *step = lir_add_step(fn, block, LIR_CONST_INT, LIR_INT, NULL, 0, node);
  if (!step) return -1;
  step->u.i = i;
  return step->value;
}
int lir_const_float(LirFunc *fn, int block, double f, int node) {
  LirStep *step = lir_add_step(fn, block, LIR_CONST_FLOAT, LIR_FLOAT, NULL, 0, node);
  if (!step) return -1;
  step->u.f = f;
  return step->value;
}
int lir_const_bool(LirFunc *fn, int block, int truth, int node) {
  LirStep *step = lir_add_step(fn, block, LIR_CONST_BOOL, LIR_BOOL, NULL, 0, node);
  if (!step) return -1;
  step->u.i = truth != 0;
  return step->value;
}
int lir_const_nil(LirFunc *fn, int block, int type, int node) {
  LirStep *step = lir_add_step(fn, block, LIR_CONST_NIL, type, NULL, 0, node);
  return step ? step->value : -1;
}
int lir_const_str(LirFunc *fn, int block, int type, const char *bytes, int len, int node) {
  LirStep *step = lir_add_step(fn, block, LIR_CONST_STR, type, NULL, 0, node);
  if (!step) return -1;
  step->u.str.bytes = bytes;
  step->u.str.len = len;
  return step->value;
}
static int lir_local_ok(LirFunc *fn, int local) {
  if (local >= 0 && local < fn->nlocals) return 1;
  lir_misuse(fn, "a step names a local that does not exist");
  return 0;
}
int lir_load(LirFunc *fn, int block, int local, int node) {
  if (!lir_local_ok(fn, local)) return -1;
  LirStep *step = lir_add_step(fn, block, LIR_LOAD, fn->locals[local].type, NULL, 0, node);
  if (!step) return -1;
  step->u.local = local;
  return step->value;
}
void lir_store(LirFunc *fn, int block, int local, int value, int node) {
  if (!lir_local_ok(fn, local)) return;
  LirStep *step = lir_add_step(fn, block, LIR_STORE, LIR_VOID, &value, 1, node);
  if (step) step->u.local = local;
}
int lir_binop(LirFunc *fn, int block, LirBinop op, int a, int b, int node) {
  int pair[2] = { a, b };
  if (!lir_values_ok(fn, pair, 2)) return -1;
  int type = lir_binop_info(op)->compares ? LIR_BOOL : fn->value_types[a];
  LirStep *step = lir_add_step(fn, block, LIR_BINOP, type, pair, 2, node);
  if (!step) return -1;
  step->u.binop = op;
  return step->value;
}
int lir_unop(LirFunc *fn, int block, LirUnop op, int a, int node) {
  if (!lir_values_ok(fn, &a, 1)) return -1;
  LirStep *step = lir_add_step(fn, block, LIR_UNOP, fn->value_types[a], &a, 1, node);
  if (!step) return -1;
  step->u.unop = op;
  return step->value;
}
int lir_int_to_float(LirFunc *fn, int block, int a, int node) {
  LirStep *step = lir_add_step(fn, block, LIR_INT_TO_FLOAT, LIR_FLOAT, &a, 1, node);
  return step ? step->value : -1;
}
int lir_is_nil(LirFunc *fn, int block, int a, int node) {
  LirStep *step = lir_add_step(fn, block, LIR_IS_NIL, LIR_BOOL, &a, 1, node);
  return step ? step->value : -1;
}
int lir_call(LirFunc *fn, int block, int callee, const int *args, int nargs, int node) {
  if (callee < 0 || callee >= fn->ncallees) { lir_misuse(fn, "a call names a function that does not exist"); return -1; }
  LirStep *step = lir_add_step(fn, block, LIR_CALL, fn->callees[callee].ret, args, nargs, node);
  if (!step) return -1;
  step->u.callee = callee;
  return step->value;
}
void lir_poll(LirFunc *fn, int block, const char *c_stmt, int node) {
  LirStep *step = lir_add_step(fn, block, LIR_POLL, LIR_VOID, NULL, 0, node);
  if (step) step->text = lir_keep(fn, c_stmt);
}
int lir_takes_text(const LirFunc *fn, const LirStep *step) {
  if (step->op == LIR_CONST_STR) return 1;
  return step->op == LIR_BINOP && (step->u.binop == LIR_DIV || step->u.binop == LIR_MOD) &&
         fn->value_types[lir_operands(fn, step)[0]] == LIR_INT;
}
void lir_set_text(LirFunc *fn, LirStep *step, const char *text) { step->text = lir_keep(fn, text); }

static void lir_end(LirFunc *fn, int block, LirTerm term) {
  LirBlock *bb = lir_open_block(fn, block);
  if (bb) bb->term = term;
}
void lir_jump(LirFunc *fn, int block, int target, const int *args, int nargs) {
  if (!lir_values_ok(fn, args, nargs)) return;
  lir_end(fn, block, (LirTerm){ .kind = LIR_JUMP, .value = -1, .node = -1,
                                .edge = { target, lir_add_operands(fn, args, nargs), nargs } });
}
void lir_branch(LirFunc *fn, int block, int cond, int target, int other, int node) {
  if (!lir_values_ok(fn, &cond, 1)) return;
  lir_end(fn, block, (LirTerm){ .kind = LIR_BRANCH, .value = cond, .node = node,
                                .edge = { .target = target }, .other = { .target = other } });
}
void lir_return(LirFunc *fn, int block, int value, int node) {
  if (!lir_values_ok(fn, &value, 1)) return;
  lir_end(fn, block, (LirTerm){ .kind = LIR_RETURN, .value = value, .node = node });
}
void lir_return_void(LirFunc *fn, int block, int node) {
  lir_end(fn, block, (LirTerm){ .kind = LIR_RETURN_VOID, .value = -1, .node = node });
}

/* ---- what each kind of step does ---- */

/* A poll takes a pending signal, which may run a trap's block. Whether a
   call collects is its callee's answer. No other step allocates, short of
   raising, and a raise leaves the method. */
const LirOpInfo *lir_op_info(LirOp op) {
  static const LirOpInfo rows[LIR_NOPS] = {
    [LIR_CONST_INT]    = { "int",          0, 1, LIR_COPIES,      LIR_NEVER },
    [LIR_CONST_FLOAT]  = { "float",        0, 1, LIR_COPIES,      LIR_NEVER },
    [LIR_CONST_BOOL]   = { "bool",         0, 1, LIR_COPIES,      LIR_NEVER },
    [LIR_CONST_NIL]    = { "nil",          0, 1, LIR_COPIES,      LIR_NEVER },
    [LIR_CONST_STR]    = { "str",          0, 1, LIR_COPIES,      LIR_NEVER },
    [LIR_LOAD]         = { "load",         0, 1, LIR_READS_LOCAL, LIR_NEVER },
    [LIR_STORE]        = { "store",        1, 0, LIR_STAYS,       LIR_NEVER },
    [LIR_BINOP]        = { "binop",        2, 1, LIR_PURE,        LIR_NEVER },
    [LIR_UNOP]         = { "unop",         1, 1, LIR_PURE,        LIR_NEVER },
    [LIR_INT_TO_FLOAT] = { "int_to_float", 1, 1, LIR_PURE,        LIR_NEVER },
    [LIR_IS_NIL]       = { "is_nil",       1, 1, LIR_PURE,        LIR_NEVER },
    [LIR_CALL]         = { "call",        -1, 1, LIR_STAYS,       LIR_AS_CALLEE },
    [LIR_POLL]         = { "poll",         0, 0, LIR_STAYS,       LIR_ALWAYS },
  };
  return &rows[op];
}
const LirBinopInfo *lir_binop_info(LirBinop op) {
  static const LirBinopInfo rows[LIR_NBINOPS] = {
    [LIR_ADD] = { "add", "+",  0 },
    [LIR_SUB] = { "sub", "-",  0 },
    [LIR_MUL] = { "mul", "*",  0 },
    [LIR_DIV] = { "div", "/",  0 },
    [LIR_MOD] = { "mod", "%",  0 },
    [LIR_EQ] = { "eq", "==", 1 },
    [LIR_NE] = { "ne", "!=", 1 },
    [LIR_LT] = { "lt", "<",  1 },
    [LIR_LE] = { "le", "<=", 1 },
    [LIR_GT] = { "gt", ">",  1 },
    [LIR_GE] = { "ge", ">=", 1 },
  };
  return &rows[op];
}
const char *lir_runtime_fn(const LirFunc *fn, const LirStep *step) {
  if (step->op != LIR_BINOP && step->op != LIR_UNOP) return NULL;
  int type = fn->value_types[lir_operands(fn, step)[0]];
  if (step->op == LIR_UNOP) return step->u.unop == LIR_NEG && type == LIR_INT ? "sp_int_neg" : NULL;
  if (type != LIR_INT && type != LIR_FLOAT) return NULL;
  TyKind kind = type == LIR_INT ? TY_INT : TY_FLOAT;
  return bop_arith_c_fn(bop_arith_lookup(kind, kind, lir_binop_info(step->u.binop)->c_op));
}
/* An operation the runtime does may raise (an overflow, a zero divisor), so
   it keeps its place among the steps with an effect. */
LirPlacing lir_placing(const LirFunc *fn, const LirStep *step) {
  return lir_runtime_fn(fn, step) ? LIR_STAYS : (LirPlacing)lir_op_info(step->op)->placing;
}
int lir_collects(const LirFunc *fn, const LirStep *step) {
  LirCollects how = (LirCollects)lir_op_info(step->op)->collects;
  return how == LIR_AS_CALLEE ? !fn->callees[step->u.callee].cannot_collect : how == LIR_ALWAYS;
}
int lir_edges(const LirTerm *term, const LirEdge *edges[2]) {
  if (term->kind != LIR_JUMP && term->kind != LIR_BRANCH) return 0;
  edges[0] = &term->edge;
  edges[1] = &term->other;
  return term->kind == LIR_BRANCH ? 2 : 1;
}

/* ---- the structure ---- */

static int lir_listed(const LirFunc *fn, int first, int n) {
  return first >= 0 && n >= 0 && first <= fn->noperands && n <= fn->noperands - first;
}
static int lir_all_values(const LirFunc *fn, const int *list, int n) {
  for (int i = 0; i < n; i++) if (list[i] < 0 || list[i] >= fn->nvalues) return 0;
  return 1;
}
static const char *lir_verify_step_structure(const LirFunc *fn, const LirStep *step) {
  int want = lir_op_info(step->op)->noperands, has_value = lir_op_info(step->op)->has_value;
  if (step->op == LIR_CALL) {
    if (step->u.callee < 0 || step->u.callee >= fn->ncallees) return "a call names a function that does not exist";
    want = fn->callees[step->u.callee].nparams;
    has_value = fn->callees[step->u.callee].ret != LIR_VOID;
  }
  if ((step->op == LIR_LOAD || step->op == LIR_STORE) && (step->u.local < 0 || step->u.local >= fn->nlocals))
    return "a step names a local that does not exist";
  if (!lir_listed(fn, step->first, step->noperands) || step->noperands != want)
    return step->op == LIR_CALL ? "a call has not one argument for each parameter" : "a step has the wrong number of operands";
  if (!lir_all_values(fn, lir_operands(fn, step), step->noperands)) return "a step reads a value that does not exist";
  if ((step->value != -1) != has_value)
    return has_value ? "a step with a value defines none" : "a step without a value defines one";
  if (step->value < -1 || step->value >= fn->nvalues) return "a step defines a value that does not exist";
  if (step->op == LIR_POLL && !step->text) return "a safe point has no text";
  return NULL;
}
static const char *lir_verify_term_structure(const LirFunc *fn, const LirTerm *term) {
  if (term->kind == LIR_OPEN) return "a block has no end";
  if ((term->kind == LIR_BRANCH || term->kind == LIR_RETURN) && !lir_all_values(fn, &term->value, 1))
    return "a block's end reads a value that does not exist";
  const LirEdge *edges[2];
  for (int i = 0, n = lir_edges(term, edges); i < n; i++) {
    const LirEdge *e = edges[i];
    if (e->target < 0 || e->target >= fn->nblocks) return "an edge leads to a block that does not exist";
    if (e->target == 0) return "an edge leads back to the first block";
    if (e->nargs != fn->blocks[e->target].nparams || !lir_listed(fn, e->first, e->nargs))
      return "an edge has not one argument for each parameter";
    if (!lir_all_values(fn, lir_edge_args(fn, e), e->nargs)) return "an edge passes a value that does not exist";
  }
  return NULL;
}
const char *lir_verify_structure(const LirFunc *fn) {
  if (fn->misuse) return fn->misuse;
  if (fn->nblocks == 0) return "a method has no block";
  if (fn->blocks[0].nparams != 0) return "the first block has parameters";
  unsigned char *defined = sp_xcalloc((size_t)fn->nvalues + 1, 1);
  const char *err = NULL;
  for (int b = 0; b < fn->nblocks && !err; b++) {
    int first = fn->blocks[b].first_param, n = fn->blocks[b].nparams;
    if (n < 0 || (n && (first < 0 || first > fn->nvalues || n > fn->nvalues - first)))
      err = "a block has a parameter that does not exist";
    for (int i = 0; i < n && !err; i++) if (defined[first + i]++) err = "a value is defined twice";
  }
  for (int b = 0; b < fn->nblocks && !err; b++) {
    const LirBlock *bb = &fn->blocks[b];
    for (int i = 0; i < bb->nsteps && !err; i++) {
      err = lir_verify_step_structure(fn, &bb->steps[i]);
      if (!err && bb->steps[i].value >= 0 && defined[bb->steps[i].value]++) err = "a value is defined twice";
    }
    if (!err) err = lir_verify_term_structure(fn, &bb->term);
  }
  free(defined);
  return err;
}

/* ---- order of the blocks ---- */

/* The blocks the first one reaches, each ahead of the blocks it leads to
   but for a loop's way back, and a branch's block where the condition holds
   ahead of the other. Answers how many; the list is the caller's to free. */
static int *lir_block_order(const LirFunc *fn, int *n) {
  int *order = sp_xmalloc(sizeof(int) * (size_t)fn->nblocks);
  int *stack = sp_xmalloc(sizeof(int) * (size_t)fn->nblocks);
  unsigned char *left = sp_xcalloc((size_t)fn->nblocks, 1);   /* edges still to follow */
  unsigned char *seen = sp_xcalloc((size_t)fn->nblocks, 1);
  const LirEdge *edges[2];
  int depth = 0, at = fn->nblocks;
  seen[0] = 1;
  left[0] = (unsigned char)lir_edges(&fn->blocks[0].term, edges);
  stack[depth++] = 0;
  while (depth) {
    int b = stack[depth - 1];
    if (!left[b]) { order[--at] = b; depth--; continue; }
    lir_edges(&fn->blocks[b].term, edges);
    int to = edges[--left[b]]->target;
    if (seen[to]) continue;
    seen[to] = 1;
    const LirEdge *next[2];
    left[to] = (unsigned char)lir_edges(&fn->blocks[to].term, next);
    stack[depth++] = to;
  }
  *n = fn->nblocks - at;
  memmove(order, order + at, sizeof(int) * (size_t)*n);
  free(stack); free(left); free(seen);
  return order;
}

/* ---- where a value is defined, and what that place rules over ----
   Block a dominates block b when every way from the first block to b goes
   through a. The blocks form a tree by it, numbered so that a's subtree is
   the numbers from a's own on. */
typedef struct {
  int *number, *size;        /* by block */
  int *block, *at;           /* by value: where it is defined, -1 for a block's parameter; block -1: nowhere */
} LirPlaces;

static int lir_common_dominator(int a, int b, const int *idom, const int *rank) {
  while (a != b) {
    while (rank[a] > rank[b]) a = idom[a];
    while (rank[b] > rank[a]) b = idom[b];
  }
  return a;
}
/* Each block's parent in that tree (the first block's is itself), and in rank
   its place in the order.
   The method by repeated intersection (Cooper, Harvey, Kennedy). One pass
   settles a method whose loops have one entry, as every loop of the source
   has, and a second one sees that nothing changes. An intersection climbs
   the tree, so the cost is the number of edges times the tree's depth at
   the worst, which takes a join of many blocks at each of many depths. */
static int *lir_find_dominators(const LirFunc *fn, const int *order, int n, int *rank) {
  int *idom = sp_xmalloc(sizeof(int) * (size_t)fn->nblocks);
  for (int b = 0; b < fn->nblocks; b++) idom[b] = -1;
  for (int i = 0; i < n; i++) rank[order[i]] = i;
  idom[0] = 0;
  for (int changed = 1; changed; ) {
    changed = 0;
    for (int i = 0; i < n; i++) {
      const LirEdge *edges[2];
      for (int e = lir_edges(&fn->blocks[order[i]].term, edges) - 1; e >= 0; e--) {
        int to = edges[e]->target;
        int d = idom[to] < 0 ? order[i] : lir_common_dominator(idom[to], order[i], idom, rank);
        if (d != idom[to]) { idom[to] = d; changed = 1; }
      }
    }
  }
  return idom;
}
static void lir_find_places(const LirFunc *fn, const int *order, int n, LirPlaces *pl) {
  size_t nb = (size_t)fn->nblocks;
  int *rank = sp_xcalloc(nb, sizeof(int)), *next = sp_xcalloc(nb, sizeof(int));
  int *idom = lir_find_dominators(fn, order, n, rank);
  pl->number = sp_xcalloc(nb, sizeof(int));
  pl->size = sp_xcalloc(nb, sizeof(int));
  for (int i = n - 1; i >= 0; i--) {
    int b = order[i];
    pl->size[b]++;
    if (b) pl->size[idom[b]] += pl->size[b];
  }
  for (int i = 0; i < n; i++) {
    int b = order[i];
    if (b) { pl->number[b] = next[idom[b]]; next[idom[b]] += pl->size[b]; }
    next[b] = pl->number[b] + 1;
  }
  free(idom); free(rank); free(next);

  pl->block = sp_xmalloc(sizeof(int) * ((size_t)fn->nvalues + 1));
  pl->at = sp_xmalloc(sizeof(int) * ((size_t)fn->nvalues + 1));
  for (int v = 0; v < fn->nvalues; v++) pl->block[v] = -1;
  for (int b = 0; b < fn->nblocks; b++) {
    const LirBlock *bb = &fn->blocks[b];
    for (int i = 0; i < bb->nparams; i++) { pl->block[bb->first_param + i] = b; pl->at[bb->first_param + i] = -1; }
    for (int i = 0; i < bb->nsteps; i++)
      if (bb->steps[i].value >= 0) { pl->block[bb->steps[i].value] = b; pl->at[bb->steps[i].value] = i; }
  }
}
static void lir_free_places(LirPlaces *pl) {
  free(pl->number); free(pl->size); free(pl->block); free(pl->at);
}
static int lir_dominates(const LirPlaces *pl, int a, int b) {
  return pl->number[b] >= pl->number[a] && pl->number[b] < pl->number[a] + pl->size[a];
}
/* Has each value of the list been computed on every way to step `at` of block b? */
static const char *lir_verify_reads(const LirPlaces *pl, const int *list, int n, int b, int at) {
  for (int i = 0; i < n; i++) {
    int d = pl->block[list[i]];
    if (d < 0) return "a value is read that nothing defines";
    if (d == b ? pl->at[list[i]] >= at : !lir_dominates(pl, d, b)) return "a value is read where it may not have been computed";
  }
  return NULL;
}

/* ---- the types ---- */

static const char *lir_verify_call_types(const LirFunc *fn, const LirStep *step) {
  const LirCallee *callee = &fn->callees[step->u.callee];
  for (int i = 0; i < callee->nparams; i++)
    if (fn->value_types[lir_operands(fn, step)[i]] != fn->operands[callee->first_param + i])
      return "a call passes an argument of another type than its parameter";
  if (step->value >= 0 && fn->value_types[step->value] != callee->ret) return "a call's value has another type than its function returns";
  return NULL;
}
static const char *lir_verify_step_types(const LirFunc *fn, const LirStep *step) {
  const int *operands = lir_operands(fn, step);
  int type = step->value >= 0 ? fn->value_types[step->value] : LIR_VOID;
  int a = step->noperands > 0 ? fn->value_types[operands[0]] : LIR_VOID;
  int want = type;           /* the type the step's kind gives its value */
  switch (step->op) {
    case LIR_CONST_INT: want = LIR_INT; break;
    case LIR_CONST_FLOAT: want = LIR_FLOAT; break;
    case LIR_CONST_BOOL: want = LIR_BOOL; break;
    case LIR_CONST_NIL:
      if (!lir_is_pointer(type)) return "a nil has a type that holds none";
      break;
    case LIR_CONST_STR:
      if (fn->types[type].ty != TY_STRING) return "a String literal has another type";
      break;
    case LIR_LOAD: want = fn->locals[step->u.local].type; break;
    case LIR_STORE:
      if (a != fn->locals[step->u.local].type) return "a store's value has another type than its local";
      break;
    case LIR_BINOP: {
      const LirBinopInfo *op = lir_binop_info(step->u.binop);
      int equality = step->u.binop == LIR_EQ || step->u.binop == LIR_NE;
      if (a != fn->value_types[operands[1]]) return "an operator's operands have different types";
      if (a != LIR_INT && a != LIR_FLOAT && !(a == LIR_BOOL && equality)) return "an operator does not take its operands' type";
      want = op->compares ? LIR_BOOL : a;
      break;
    }
    case LIR_UNOP:
      if (step->u.unop == LIR_NOT ? a != LIR_BOOL : a != LIR_INT && a != LIR_FLOAT) return "an operator does not take its operands' type";
      want = a;
      break;
    case LIR_INT_TO_FLOAT:
      if (a != LIR_INT) return "a conversion to Float is given no Integer";
      want = LIR_FLOAT;
      break;
    case LIR_IS_NIL:
      if (!lir_is_pointer(a)) return "a nil test is given a type that holds none";
      want = LIR_BOOL;
      break;
    case LIR_CALL: return lir_verify_call_types(fn, step);
    case LIR_POLL: case LIR_NOPS: break;
  }
  return want == type ? NULL : "a step's value has another type than its kind gives";
}
static const char *lir_verify_term_types(const LirFunc *fn, const LirTerm *term) {
  if (term->kind == LIR_BRANCH && fn->value_types[term->value] != LIR_BOOL) return "a branch's condition is not true or false";
  if (term->kind == LIR_RETURN && fn->ret == LIR_VOID) return "a method without a value returns one";
  if (term->kind == LIR_RETURN && fn->value_types[term->value] != fn->ret) return "a method returns a value of another type than its own";
  if (term->kind == LIR_RETURN_VOID && fn->ret != LIR_VOID) return "a method with a value returns none";
  const LirEdge *edges[2];
  for (int i = 0, n = lir_edges(term, edges); i < n; i++)
    for (int k = 0; k < edges[i]->nargs; k++)
      if (fn->value_types[lir_edge_args(fn, edges[i])[k]] != fn->value_types[fn->blocks[edges[i]->target].first_param + k])
        return "an edge passes an argument of another type than its parameter";
  return NULL;
}

static const char *lir_verify_block(const LirFunc *fn, const LirPlaces *pl, int b) {
  const LirBlock *bb = &fn->blocks[b];
  for (int i = 0; i < bb->nsteps; i++) {
    const LirStep *step = &bb->steps[i];
    const char *err = lir_verify_reads(pl, lir_operands(fn, step), step->noperands, b, i);
    if (!err) err = lir_verify_step_types(fn, step);
    if (err) return err;
  }
  const char *err = bb->term.value >= 0 ? lir_verify_reads(pl, &bb->term.value, 1, b, bb->nsteps) : NULL;
  const LirEdge *edges[2];
  for (int i = 0, n = lir_edges(&bb->term, edges); i < n && !err; i++)
    err = lir_verify_reads(pl, lir_edge_args(fn, edges[i]), edges[i]->nargs, b, bb->nsteps);
  return err ? err : lir_verify_term_types(fn, &bb->term);
}
const char *lir_verify(const LirFunc *fn) {
  const char *err = lir_verify_structure(fn);
  if (err) return err;
  int n;
  int *order = lir_block_order(fn, &n);
  if (n != fn->nblocks) { free(order); return "a block is never reached"; }
  LirPlaces pl;
  lir_find_places(fn, order, n, &pl);
  for (int b = 0; b < n && !err; b++) err = lir_verify_block(fn, &pl, b);
  lir_free_places(&pl);
  free(order);
  return err;
}

/* ---- simplification ---- */

/* A block that only leads on: whoever comes to it can go where it goes, with
   the values it passes on, which it did not compute and so were there before
   it on every way to it. */
static int lir_leads_on(const LirFunc *fn, int b) {
  const LirBlock *bb = &fn->blocks[b];
  return b != 0 && !bb->nsteps && !bb->nparams && bb->term.kind == LIR_JUMP;
}
/* For each block that only leads on, the last such block on the way from it,
   whose edge an edge to it can be replaced by; for any other, -1. Each block
   is walked once. A ring of such blocks is an empty endless loop: the walk
   stops at the block that closes it. */
static int *lir_find_lasts(const LirFunc *fn) {
  int *last = sp_xmalloc(sizeof(int) * (size_t)fn->nblocks);
  int *way = sp_xmalloc(sizeof(int) * (size_t)fn->nblocks);
  enum { UNKNOWN = -2, ON_THE_WAY = -3 };
  for (int b = 0; b < fn->nblocks; b++) last[b] = lir_leads_on(fn, b) ? UNKNOWN : -1;
  for (int b = 0; b < fn->nblocks; b++) {
    int n = 0, at = b;
    while (last[at] == UNKNOWN) {
      last[at] = ON_THE_WAY;
      way[n++] = at;
      at = fn->blocks[at].term.edge.target;
    }
    if (!n) continue;
    int end = last[at] >= 0 ? last[at] : way[n - 1];
    while (n) last[way[--n]] = end;
  }
  free(way);
  return last;
}
/* `jump b(v)` to a block that only returns is the return itself. */
static void lir_fold_return(const LirFunc *fn, LirTerm *term) {
  if (term->kind != LIR_JUMP) return;
  const LirBlock *to = &fn->blocks[term->edge.target];
  if (to->nsteps || (to->term.kind != LIR_RETURN && to->term.kind != LIR_RETURN_VOID)) return;
  int value = to->term.value, i = value - to->first_param;
  if (value >= 0 && i >= 0 && i < to->nparams) value = lir_edge_args(fn, &term->edge)[i];
  *term = (LirTerm){ .kind = to->term.kind, .value = value, .node = to->term.node };
}
/* Keep the reached blocks alone, in lir_block_order's order. */
static void lir_reorder(LirFunc *fn) {
  int n;
  int *order = lir_block_order(fn, &n);
  int *moved = sp_xmalloc(sizeof(int) * (size_t)fn->nblocks);
  LirBlock *blocks = sp_xmalloc(sizeof(LirBlock) * (size_t)n);
  for (int b = 0; b < fn->nblocks; b++) moved[b] = -1;
  for (int i = 0; i < n; i++) { moved[order[i]] = i; blocks[i] = fn->blocks[order[i]]; }
  for (int b = 0; b < fn->nblocks; b++) if (moved[b] < 0) free(fn->blocks[b].steps);
  for (int i = 0; i < n; i++) {
    LirTerm *term = &blocks[i].term;
    if (term->kind == LIR_JUMP || term->kind == LIR_BRANCH) term->edge.target = moved[term->edge.target];
    if (term->kind == LIR_BRANCH) term->other.target = moved[term->other.target];
  }
  free(fn->blocks); free(order); free(moved);
  fn->blocks = blocks;
  fn->nblocks = fn->cap_blocks = n;
}
void lir_simplify(LirFunc *fn) {
  int *last = lir_find_lasts(fn);
  for (int b = 0; b < fn->nblocks; b++) {
    LirTerm *term = &fn->blocks[b].term;
    if (term->kind != LIR_JUMP && term->kind != LIR_BRANCH) continue;
    if (last[term->edge.target] >= 0) term->edge = fn->blocks[last[term->edge.target]].term.edge;
    if (term->kind == LIR_BRANCH && last[term->other.target] >= 0) term->other = fn->blocks[last[term->other.target]].term.edge;
  }
  free(last);
  /* (from the last block back: a join whose own jump became a return is one its jumps fold into) */
  int n, *order = lir_block_order(fn, &n);
  while (n) lir_fold_return(fn, &fn->blocks[order[--n]].term);
  free(order);
  lir_reorder(fn);
}

/* ---- the plan ----
   What a method reads later and a collection could free in between has to be
   named by the method's root frame, and the frame names C locals. So the
   plan settles both together: which values get a C local, which locals of
   the method and which of those are in the frame.

   Below, a holder is a local of the method, by its number, or a value kept
   in a C local, by its number past the locals'. */

/* One read or write of a holder, `at` the step that makes it and `read_at`
   the step a read is printed in, which is later where the step was moved
   into its reader. A block's end counts as a step after its last. */
typedef struct { int holder, block, at, read_at; unsigned char writes; } LirTouch;
typedef struct {
  const LirFunc *fn;
  LirPlan *plan;
  int *order, norder;
  int *nreads;               /* by value: how many printed steps and ends read it */
  int *read_block, *read_at; /* by value: the block of its readers, -2 if several; the last of them */
  unsigned char *on_edge;    /* by value: a block's parameter is given it */
  unsigned char *nesting;    /* by value: how deep in an expression its reader prints it */
  unsigned char *placed;     /* by block: its values are */
  unsigned char *passed;     /* by value: a pointer handed to a call that may collect, which the caller keeps */
  int *next_store, *store_block;   /* by local: its next store below the current step, and the block that was in */
  int next_collect, collect_block;  /* the next step below that may collect, and its block */
  LirTouch *touches; int ntouches, cap_touches;
  unsigned char *rooted;     /* by holder */
} LirPlanner;

static void lir_touch(LirPlanner *pn, int holder, int block, int at, int read_at, int writes) {
  int type = holder < pn->fn->nlocals ? pn->fn->locals[holder].type : pn->fn->value_types[holder - pn->fn->nlocals];
  if (!lir_is_pointer(type)) return;
  pn->touches = lir_grow(pn->touches, pn->ntouches + 1, &pn->cap_touches, sizeof *pn->touches);
  pn->touches[pn->ntouches++] = (LirTouch){ holder, block, at, read_at, writes != 0 };
}
static void lir_note_reads(LirPlanner *pn, const int *list, int n, int block, int at, int nesting) {
  for (int i = 0; i < n; i++) {
    int v = list[i];
    if (!pn->nreads[v]++) { pn->read_block[v] = block; pn->read_at[v] = at; }
    else if (pn->read_block[v] != block) pn->read_block[v] = -2;
    else if (pn->read_at[v] < at) pn->read_at[v] = at;
    pn->nesting[v] = (unsigned char)nesting;
    lir_touch(pn, pn->fn->nlocals + v, block, at, at, 0);
  }
}
/* May the value of a step of block b be computed inside its one reader? */
static int lir_moves_to_reader(const LirPlanner *pn, const LirStep *step, LirPlacing how, int b) {
  int v = step->value;
  if (pn->nreads[v] != 1 || pn->read_block[v] != b || pn->on_edge[v] || pn->nesting[v] >= LIR_MAX_NESTING) return 0;
  /* (past a collection it would read a pointer the frame then has to hold, for a truth value that needs no root) */
  if (step->op == LIR_IS_NIL && pn->collect_block == b && pn->next_collect < pn->read_at[v]) return 0;
  /* (the store itself may be the reader: `x = x + 1` reads before it writes) */
  return how != LIR_READS_LOCAL || pn->store_block[step->u.local] != b || pn->next_store[step->u.local] >= pn->read_at[v];
}
/* Where a step's value goes, its readers being settled already. */
static void lir_place_step(LirPlanner *pn, const LirStep *step, int b, int at) {
  const LirFunc *fn = pn->fn;
  LirPlacing how = lir_placing(fn, step);
  int v = step->value, printed_at = at, nesting = 0;
  if (v >= 0) {
    LirPlace place = LIR_HELD;
    if (!pn->nreads[v]) place = LIR_UNREAD;
    else if (how == LIR_COPIES || (how != LIR_STAYS && lir_moves_to_reader(pn, step, how, b))) place = LIR_INLINE;
    pn->plan->place[v] = (unsigned char)place;
    if (place == LIR_UNREAD && how != LIR_STAYS) return;
    if (place == LIR_HELD) lir_touch(pn, fn->nlocals + v, b, at, at, 1);
    if (place == LIR_INLINE && how != LIR_COPIES) { printed_at = pn->read_at[v]; nesting = pn->nesting[v] + 1; }
  }
  if (step->op == LIR_STORE) {
    pn->next_store[step->u.local] = at;
    pn->store_block[step->u.local] = b;
    lir_touch(pn, step->u.local, b, at, at, 1);
  }
  if (step->op == LIR_LOAD) {
    lir_touch(pn, step->u.local, b, at, printed_at, 0);
    if (pn->passed[v] && pn->plan->place[v] == LIR_INLINE) pn->rooted[step->u.local] = 1;
  }
  lir_note_reads(pn, lir_operands(fn, step), step->noperands, b, printed_at, nesting);
  if (!lir_collects(fn, step)) return;
  pn->next_collect = at; pn->collect_block = b;
  for (int i = 0; i < step->noperands; i++) {
    int arg = lir_operands(fn, step)[i];
    pn->passed[arg] = lir_is_pointer(fn->value_types[arg]);
  }
}
/* From the last block to the first and from a block's end to its start, so
   that a value's readers are placed before it: a definition comes ahead of
   every read in that order. */
static void lir_place_values(LirPlanner *pn) {
  const LirFunc *fn = pn->fn;
  for (int i = pn->norder - 1; i >= 0; i--) {
    int b = pn->order[i];
    const LirBlock *bb = &fn->blocks[b];
    if (bb->term.value >= 0) lir_note_reads(pn, &bb->term.value, 1, b, bb->nsteps, 0);
    const LirEdge *edges[2];
    for (int e = lir_edges(&bb->term, edges) - 1; e >= 0; e--) {
      const int *args = lir_edge_args(fn, edges[e]);
      const LirBlock *to = &fn->blocks[edges[e]->target];
      for (int k = 0; k < edges[e]->nargs; k++) {
        /* (a block already placed says which of its parameters are read; an edge back to one that is not has them all) */
        if (pn->placed[edges[e]->target] && pn->plan->place[to->first_param + k] == LIR_UNREAD) continue;
        lir_note_reads(pn, &args[k], 1, b, bb->nsteps, 0);
        pn->on_edge[args[k]] = 1;
      }
    }
    for (int at = bb->nsteps - 1; at >= 0; at--) lir_place_step(pn, &bb->steps[at], b, at);
    for (int k = 0; k < bb->nparams; k++) {
      int v = bb->first_param + k;
      pn->plan->place[v] = pn->nreads[v] ? LIR_HELD : LIR_UNREAD;
      pn->read_block[v] = -2;   /* it is written at the end of other blocks */
      lir_touch(pn, fn->nlocals + v, b, -1, -1, 1);
    }
    pn->placed[b] = 1;
  }
}

/* The blocks that lead to each block, and how many collecting steps lie
   ahead of each step, the blocks laid end to end. */
typedef struct {
  int *first_from, *from;
  int *start, *collects;
  int *written_in, *last_write;   /* by block: the holder last seen written there, and its last write */
  int *passed_by;                 /* by block: the holder last found live past its end */
  int *work;
} LirFlow;
static void lir_open_flow(const LirFunc *fn, LirFlow *fl) {
  size_t nb = (size_t)fn->nblocks;
  const LirEdge *edges[2];
  fl->first_from = sp_xcalloc(nb + 1, sizeof(int));
  fl->start = sp_xmalloc(sizeof(int) * (nb + 1));
  fl->start[0] = 0;
  for (int b = 0; b < fn->nblocks; b++) {
    fl->start[b + 1] = fl->start[b] + fn->blocks[b].nsteps;
    for (int e = lir_edges(&fn->blocks[b].term, edges) - 1; e >= 0; e--) fl->first_from[edges[e]->target]++;
  }
  for (int b = 0; b < fn->nblocks; b++) fl->first_from[b + 1] += fl->first_from[b];
  fl->from = sp_xmalloc(sizeof(int) * ((size_t)fl->first_from[nb] + 1));
  fl->collects = sp_xmalloc(sizeof(int) * ((size_t)fl->start[nb] + 1));
  int sum = 0;
  for (int b = 0; b < fn->nblocks; b++) {
    for (int e = lir_edges(&fn->blocks[b].term, edges) - 1; e >= 0; e--) fl->from[--fl->first_from[edges[e]->target]] = b;
    for (int i = 0; i < fn->blocks[b].nsteps; i++) {
      fl->collects[fl->start[b] + i] = sum;
      sum += lir_collects(fn, &fn->blocks[b].steps[i]);
    }
  }
  fl->collects[fl->start[nb]] = sum;
  fl->written_in = sp_xmalloc(sizeof(int) * nb);
  fl->last_write = sp_xmalloc(sizeof(int) * nb);
  fl->passed_by = sp_xmalloc(sizeof(int) * nb);
  fl->work = sp_xmalloc(sizeof(int) * nb);
  for (int b = 0; b < fn->nblocks; b++) fl->written_in[b] = fl->passed_by[b] = -1;
}
static void lir_free_flow(LirFlow *fl) {
  free(fl->first_from); free(fl->from); free(fl->start); free(fl->collects);
  free(fl->written_in); free(fl->last_write); free(fl->passed_by); free(fl->work);
}
/* Does a step after `after` and ahead of `before` in block b collect? */
static int lir_collects_between(const LirFlow *fl, int b, int after, int before) {
  return fl->collects[fl->start[b] + before] > fl->collects[fl->start[b] + after + 1];
}
/* Queue the blocks that lead to b, the holder being read on from there. */
static int lir_look_before(LirFlow *fl, int holder, int b, int nwork) {
  for (int i = fl->first_from[b]; i < fl->first_from[b + 1]; i++) {
    int p = fl->from[i];
    if (fl->passed_by[p] == holder) continue;
    fl->passed_by[p] = holder;
    fl->work[nwork++] = p;
  }
  return nwork;
}
/* May a collection run between a write of the holder and a read of what it
   wrote? The holder's touches are in the order lir_place_values made them,
   from a block's end to its start. From each read the walk goes back to the
   writes it may read, and it stops at the first collection. So it goes over
   the blocks a holder is needed in without one, once each. That is blocks by
   pointers at the worst, in a method that keeps many pointers over many
   blocks none of which allocates; a collection on the way ends the walk. */
static int lir_needs_root(const LirFunc *fn, LirFlow *fl, const LirTouch *t, const int *mine, int n) {
  int holder = t[mine[0]].holder, nwork = 0;
  for (int i = 0; i < n; i++) {
    const LirTouch *w = &t[mine[i]];
    if (!w->writes || fl->written_in[w->block] == holder) continue;
    fl->written_in[w->block] = holder;
    fl->last_write[w->block] = w->at;
  }
  for (int i = 0; i < n; ) {
    int b = t[mine[i]].block, last_read = -1;
    for (; i < n && t[mine[i]].block == b; i++) {
      const LirTouch *x = &t[mine[i]];
      if (!x->writes) { if (x->read_at > last_read) last_read = x->read_at; continue; }
      if (last_read >= 0 && lir_collects_between(fl, b, x->at, last_read)) return 1;
      last_read = -1;
    }
    if (last_read < 0) continue;
    if (lir_collects_between(fl, b, -1, last_read)) return 1;
    nwork = lir_look_before(fl, holder, b, nwork);
  }
  while (nwork) {
    int b = fl->work[--nwork], end = fn->blocks[b].nsteps;
    if (fl->written_in[b] == holder) {
      if (lir_collects_between(fl, b, fl->last_write[b], end)) return 1;
      continue;
    }
    if (lir_collects_between(fl, b, -1, end)) return 1;
    nwork = lir_look_before(fl, holder, b, nwork);
  }
  return 0;
}
static void lir_find_roots(LirPlanner *pn) {
  const LirFunc *fn = pn->fn;
  int nholders = fn->nlocals + fn->nvalues;
  int *first = sp_xcalloc((size_t)nholders + 2, sizeof(int)), *mine = sp_xmalloc(sizeof(int) * ((size_t)pn->ntouches + 1));
  for (int i = 0; i < pn->ntouches; i++) first[pn->touches[i].holder + 2]++;
  for (int h = 0; h < nholders; h++) first[h + 2] += first[h + 1];
  for (int i = 0; i < pn->ntouches; i++) mine[first[pn->touches[i].holder + 1]++] = i;
  LirFlow fl;
  lir_open_flow(fn, &fl);
  if (!fl.collects[fl.start[fn->nblocks]]) nholders = 0;   /* nothing collects */
  for (int h = 0; h < nholders; h++) {
    int v = h - fn->nlocals;
    if (first[h] == first[h + 1] || (v >= 0 && pn->plan->place[v] != LIR_HELD)) continue;
    pn->rooted[h] |= (v >= 0 && pn->passed[v]) || lir_needs_root(fn, &fl, pn->touches, mine + first[h], first[h + 1] - first[h]);
  }
  lir_free_flow(&fl);
  free(first); free(mine);
}

static int lir_new_home(LirPlan *plan, int type, int *cap) {
  plan->home_types = lir_grow(plan->home_types, plan->nhomes + 1, cap, sizeof *plan->home_types);
  plan->home_types[plan->nhomes] = type;
  return plan->nhomes++;
}
/* Give each value kept a C local. One read in its own block alone shares
   its local with others of the same type once it has been read for the last
   time. Those in the frame share among themselves: a C local the frame
   points to stays in memory. */
static void lir_give_homes(LirPlanner *pn) {
  const LirFunc *fn = pn->fn;
  LirPlan *plan = pn->plan;
  int cap = 0, most = 0;
  for (int b = 0; b < fn->nblocks; b++) if (fn->blocks[b].nsteps > most) most = fn->blocks[b].nsteps;
  int *spare = sp_xmalloc(sizeof(int) * 2 * (size_t)fn->ntypes);    /* by type and frame: a free C local */
  int *next = sp_xmalloc(sizeof(int) * ((size_t)fn->nvalues + 1));  /* by C local: another one free */
  int *done = sp_xmalloc(sizeof(int) * ((size_t)most + 1));         /* by step: a value last read there */
  int *also = sp_xmalloc(sizeof(int) * ((size_t)fn->nvalues + 1));  /* by value: another one */
  for (int i = 0; i < 2 * fn->ntypes; i++) spare[i] = -1;
  for (int i = 0; i <= most; i++) done[i] = -1;
  for (int b = 0; b < fn->nblocks; b++) {
    const LirBlock *bb = &fn->blocks[b];
    for (int i = 0; i < bb->nparams; i++)
      if (plan->place[bb->first_param + i] == LIR_HELD)
        plan->home[bb->first_param + i] = lir_new_home(plan, fn->value_types[bb->first_param + i], &cap);
    for (int at = 0; at <= bb->nsteps; at++) {
      for (int v = done[at]; v >= 0; v = also[v]) {
        int kind = 2 * fn->value_types[v] + pn->rooted[fn->nlocals + v];
        next[plan->home[v]] = spare[kind];
        spare[kind] = plan->home[v];
      }
      done[at] = -1;
      int v = at < bb->nsteps ? bb->steps[at].value : -1;
      if (v < 0 || plan->place[v] != LIR_HELD) continue;
      int kind = 2 * fn->value_types[v] + pn->rooted[fn->nlocals + v];
      if (pn->read_block[v] != b) { plan->home[v] = lir_new_home(plan, fn->value_types[v], &cap); continue; }
      if (spare[kind] >= 0) { plan->home[v] = spare[kind]; spare[kind] = next[spare[kind]]; }
      else plan->home[v] = lir_new_home(plan, fn->value_types[v], &cap);
      also[v] = done[pn->read_at[v]];
      done[pn->read_at[v]] = v;
    }
  }
  free(spare); free(next); free(done); free(also);
}
static void lir_fill_frame(LirPlanner *pn) {
  const LirFunc *fn = pn->fn;
  LirPlan *plan = pn->plan;
  unsigned char *in = sp_xcalloc((size_t)plan->nhomes + 1, 1);
  plan->frame = sp_xmalloc(sizeof(int) * ((size_t)fn->nlocals + (size_t)plan->nhomes + 1));
  for (int i = 0; i < fn->nlocals; i++) if (pn->rooted[i]) plan->frame[plan->nframe++] = i;
  for (int v = 0; v < fn->nvalues; v++) {
    if (plan->home[v] < 0 || !pn->rooted[fn->nlocals + v] || in[plan->home[v]]++) continue;
    plan->frame[plan->nframe++] = fn->nlocals + plan->home[v];
  }
  free(in);
}
/* Set the frame up as late as may be, so that a way through the method that
   keeps no pointer over a collection does not pay for it, and in no loop, so
   that it is set up once. The C locals it names are cleared there and written
   later, for one written and then collected over before would name an object
   that is gone (a block's parameter is written in the blocks that lead to it);
   a parameter of the method is written at the start, so nothing may collect
   before a frame that names one.
   A block of a loop has an edge back over it, in the order of the blocks,
   from itself or a later one to itself or an earlier one. */
static void lir_place_frame(LirPlanner *pn) {
  const LirFunc *fn = pn->fn;
  if (!pn->plan->nframe) return;
  int *rank = sp_xcalloc((size_t)fn->nblocks, sizeof(int)), *loops = sp_xcalloc((size_t)fn->nblocks + 1, sizeof(int));
  int *idom = lir_find_dominators(fn, pn->order, pn->norder, rank);
  int at = -1, names_param = 0;
  for (int i = 0; i < fn->nlocals; i++) names_param |= fn->locals[i].is_param && pn->rooted[i];
  for (int i = 0; i < pn->ntouches; i++) {
    int h = pn->touches[i].holder, b = pn->touches[i].block;
    if (!pn->rooted[h] || (h < fn->nlocals && fn->locals[h].is_param)) continue;
    if (pn->touches[i].at < 0) b = idom[b];
    at = at < 0 ? b : lir_common_dominator(at, b, idom, rank);
  }
  for (int b = 0; names_param && b < fn->nblocks; b++)
    for (int i = 0; i < fn->blocks[b].nsteps; i++) {
      if (!lir_collects(fn, &fn->blocks[b].steps[i])) continue;
      at = at < 0 ? b : lir_common_dominator(at, b, idom, rank);
      break;
    }
  for (int i = 0; i < pn->norder; i++) {
    const LirEdge *edges[2];
    for (int e = lir_edges(&fn->blocks[pn->order[i]].term, edges) - 1; e >= 0; e--) {
      int to = rank[edges[e]->target];
      if (to <= i) { loops[to]++; loops[i + 1]--; }
    }
  }
  for (int i = 1; i < pn->norder; i++) loops[i] += loops[i - 1];
  while (at > 0 && loops[rank[at]]) at = idom[at];
  pn->plan->frame_block = at < 0 ? 0 : at;
  free(rank); free(loops); free(idom);
}
LirPlan *lir_plan(const LirFunc *fn) {
  size_t nv = (size_t)fn->nvalues + 1, nl = (size_t)fn->nlocals + 1;
  LirPlan *plan = sp_xcalloc(1, sizeof *plan);
  plan->place = sp_xcalloc(nv, 1);
  plan->home = sp_xmalloc(sizeof(int) * nv);
  for (int v = 0; v < fn->nvalues; v++) plan->home[v] = -1;
  LirPlanner pn = { .fn = fn, .plan = plan, .collect_block = -1 };
  pn.order = lir_block_order(fn, &pn.norder);
  pn.nreads = sp_xcalloc(nv, sizeof(int)); pn.read_block = sp_xcalloc(nv, sizeof(int)); pn.read_at = sp_xcalloc(nv, sizeof(int));
  pn.on_edge = sp_xcalloc(nv, 1); pn.nesting = sp_xcalloc(nv, 1); pn.passed = sp_xcalloc(nv, 1);
  pn.placed = sp_xcalloc((size_t)fn->nblocks + 1, 1);
  pn.next_store = sp_xcalloc(nl, sizeof(int)); pn.store_block = sp_xmalloc(sizeof(int) * nl);
  for (int i = 0; i < fn->nlocals; i++) pn.store_block[i] = -1;
  pn.rooted = sp_xcalloc(nv + nl, 1);
  lir_place_values(&pn);
  lir_find_roots(&pn);
  lir_give_homes(&pn);
  lir_fill_frame(&pn);
  lir_place_frame(&pn);
  free(pn.order); free(pn.nreads); free(pn.read_block); free(pn.read_at); free(pn.on_edge); free(pn.nesting);
  free(pn.placed); free(pn.passed); free(pn.next_store); free(pn.store_block); free(pn.touches); free(pn.rooted);
  return plan;
}
void lir_plan_free(LirPlan *plan) {
  if (!plan) return;
  free(plan->place); free(plan->home); free(plan->home_types); free(plan->frame);
  free(plan);
}

/* ---- checking a plan ----
   The method is gone through as the printer will print it. What was written
   to each C local and each local is followed forward, and a read has to
   find there what it expects, with no collection since that the holder was
   not in the frame for: one the frame does not name, or one ahead of the
   block that sets the frame up, or on a way round it. The planner works
   backward from the reads; what it and the check have in common is what each
   kind of step does and which block dominates which. */
typedef struct {
  const LirFunc *fn;
  const LirPlan *plan;
  LirPlaces places;
  int *nsharing;             /* by C local: how many values it holds */
  int *holds;                /* by C local: the value last written to it */
  unsigned char *framed;     /* by holder */
  int *bit;                  /* by holder: its place in the sets below, or -1 for one no collection can hurt */
  int nframed, nwords;       /* those the frame names come first */
  unsigned long long *lost;  /* by block: the holders a collection may have emptied when it starts */
  unsigned char *printed;    /* by value */
  /* the walk of one block: a clock ticks once where the block's parameters are
     written, at each step and at the block's end, and never goes back, so what
     happened in a block walked before is earlier than `began` */
  int block, began, now, collected;
  int *written;              /* by holder: when it was last written */
  const char *err;
} LirChecker;

int lir_holder_type(const LirFunc *fn, const LirPlan *plan, int h) {
  return h < fn->nlocals ? fn->locals[h].type : plan->home_types[h - fn->nlocals];
}
static void lir_fail(LirChecker *ck, const char *what) {
  if (!ck->err) ck->err = what;
}
/* Is the frame set up on every way to block b? */
static int lir_has_frame(const LirChecker *ck, int b) {
  return ck->plan->nframe && lir_dominates(&ck->places, ck->plan->frame_block, b);
}
static int lir_time(const LirChecker *ck, int at) { return ck->began + 2 + at; }
static int lir_is_printed(const LirChecker *ck, const LirStep *step) {
  return lir_placing(ck->fn, step) == LIR_STAYS || ck->plan->place[step->value] == LIR_HELD;
}
/* The holder a printed step writes, or -1. */
static int lir_written_by(const LirChecker *ck, const LirStep *step) {
  if (step->op == LIR_STORE) return step->u.local;
  return step->value >= 0 && ck->plan->place[step->value] == LIR_HELD ? ck->fn->nlocals + ck->plan->home[step->value] : -1;
}

/* The numbers in the plan, and what can be told without the walk. */
static void lir_check_homes(LirChecker *ck) {
  const LirFunc *fn = ck->fn;
  const LirPlan *plan = ck->plan;
  for (int v = 0; v < fn->nvalues && !ck->err; v++) {
    if (ck->places.block[v] < 0 || plan->place[v] != LIR_HELD) continue;
    if (plan->home[v] < 0 || plan->home[v] >= plan->nhomes) lir_fail(ck, "a kept value has no C local");
    else if (plan->home_types[plan->home[v]] != fn->value_types[v]) lir_fail(ck, "a C local has another type than a value it holds");
    else ck->nsharing[plan->home[v]]++;
  }
  for (int b = 0; b < fn->nblocks && !ck->err; b++) {
    const LirBlock *bb = &fn->blocks[b];
    for (int i = 0; i < bb->nparams && !ck->err; i++) {
      int v = bb->first_param + i;
      if (plan->place[v] == LIR_INLINE) lir_fail(ck, "a block's parameter has no place of its own");
      else if (plan->place[v] == LIR_HELD && ck->nsharing[plan->home[v]] > 1) lir_fail(ck, "a block's parameter shares its C local");
    }
    for (int i = 0; i < bb->nsteps && !ck->err; i++)
      if (lir_placing(fn, &bb->steps[i]) == LIR_STAYS && bb->steps[i].value >= 0 && plan->place[bb->steps[i].value] == LIR_INLINE)
        lir_fail(ck, "a step with an effect is moved into its reader");
  }
}
/* Can a way out of block b come back to it? */
static int lir_comes_back(const LirFunc *fn, int b) {
  int *work = sp_xmalloc(sizeof(int) * ((size_t)fn->nblocks + 1)), nwork = 0, back = 0;
  unsigned char *seen = sp_xcalloc((size_t)fn->nblocks, 1);
  work[nwork++] = b;
  while (nwork && !back) {
    const LirEdge *edges[2];
    for (int e = lir_edges(&fn->blocks[work[--nwork]].term, edges) - 1; e >= 0; e--) {
      int to = edges[e]->target;
      if (to == b) back = 1;
      if (!seen[to]++) work[nwork++] = to;
    }
  }
  free(work); free(seen);
  return back;
}
static void lir_check_frame(LirChecker *ck) {
  const LirPlan *plan = ck->plan;
  if (plan->nframe && (plan->frame_block < 0 || plan->frame_block >= ck->fn->nblocks)) {
    lir_fail(ck, "the frame is set up in a block that does not exist");
    return;
  }
  if (plan->nframe && lir_comes_back(ck->fn, plan->frame_block)) lir_fail(ck, "the frame is set up in a loop");
  for (int i = 0; i < plan->nframe && !ck->err; i++) {
    int h = plan->frame[i];
    if (h < 0 || h >= ck->fn->nlocals + plan->nhomes) lir_fail(ck, "the frame names a C local that does not exist");
    else if (!lir_is_pointer(lir_holder_type(ck->fn, plan, h))) lir_fail(ck, "the frame names a C local that holds no pointer");
    else if (ck->framed[h]++) lir_fail(ck, "the frame names a C local twice");
  }
}

/* Does the frame keep holder h through a collection in block b? */
static int lir_in_frame(const LirChecker *ck, int h, int b) { return ck->framed[h] && lir_has_frame(ck, b); }
/* Does the frame write holder h where it is set up? It clears all it names
   but the parameters, whose values it takes over. */
static int lir_frame_clears(const LirChecker *ck, int h) {
  return ck->framed[h] && !(h < ck->fn->nlocals && ck->fn->locals[h].is_param);
}
/* A write of holder h in block b, `collected` where a collection follows it
   there: does what it wrote reach the block's end? */
static void lir_keep_bit(const LirChecker *ck, unsigned long long *set, int h, int b, int collected) {
  if (h >= 0 && ck->bit[h] >= 0 && (!collected || lir_in_frame(ck, h, b))) set[ck->bit[h] / 64] |= 1ULL << (ck->bit[h] % 64);
}
/* What a collection in the blocks before each block leaves unusable there:
   every pointer the frame does not name, or did not yet, until it is written
   again. The sets grow to a fixed point over the blocks in order, one pass more than loops
   are nested. A set has a bit for each pointer left out of the frame, so the
   work is blocks by pointers, 64 at a time; most methods with a collecting
   step leave few out. */
static void lir_find_lost(LirChecker *ck) {
  const LirFunc *fn = ck->fn;
  int nholders = fn->nlocals + ck->plan->nhomes, nbits = 0, any = 0, n;
  for (int h = 0; h < nholders; h++) ck->bit[h] = -1;
  /* (a frame set up in the first block serves all it names) */
  for (int i = 0; ck->plan->frame_block && i < ck->plan->nframe; i++) ck->bit[ck->plan->frame[i]] = nbits++;
  ck->nframed = nbits;
  for (int h = 0; h < nholders; h++)
    if (lir_is_pointer(lir_holder_type(fn, ck->plan, h)) && !ck->framed[h]) ck->bit[h] = nbits++;
  ck->nwords = (nbits + 63) / 64;
  size_t words = (size_t)ck->nwords;
  ck->lost = sp_xcalloc((size_t)fn->nblocks * words + 1, sizeof *ck->lost);
  if (!nbits) return;
  unsigned long long *kept = sp_xcalloc((size_t)fn->nblocks * words, sizeof *kept);   /* written there, and good at its end */
  unsigned char *collects = sp_xcalloc((size_t)fn->nblocks, 1);
  for (int b = 0; b < fn->nblocks; b++) {
    const LirBlock *bb = &fn->blocks[b];
    unsigned long long *set = kept + (size_t)b * words;
    for (int i = bb->nsteps - 1; i >= 0; i--) {
      if (!lir_is_printed(ck, &bb->steps[i])) continue;
      lir_keep_bit(ck, set, lir_written_by(ck, &bb->steps[i]), b, collects[b]);
      if (lir_collects(fn, &bb->steps[i])) collects[b] = any = 1;
    }
    for (int i = 0; i < bb->nparams; i++)
      if (ck->plan->place[bb->first_param + i] == LIR_HELD)
        lir_keep_bit(ck, set, fn->nlocals + ck->plan->home[bb->first_param + i], b, collects[b]);
    for (int i = 0; i < ck->nframed && b == ck->plan->frame_block; i++)
      if (lir_frame_clears(ck, ck->plan->frame[i])) lir_keep_bit(ck, set, ck->plan->frame[i], b, collects[b]);
  }
  int *order = lir_block_order(fn, &n);
  for (int changed = any; changed; ) {
    changed = 0;
    for (int i = 0; i < n; i++) {
      size_t b = (size_t)order[i];
      const LirEdge *edges[2];
      for (int e = lir_edges(&fn->blocks[b].term, edges) - 1; e >= 0; e--)
        for (size_t w = 0; w < words; w++) {
          int safe = !lir_has_frame(ck, (int)b) || ck->nframed <= (int)w * 64 ? 0 : ck->nframed - (int)w * 64;
          unsigned long long all = safe >= 64 ? 0 : ~0ULL << safe;   /* what a collection in b empties */
          unsigned long long out = (ck->lost[b * words + w] | (collects[b] ? all : 0)) & ~kept[b * words + w];
          unsigned long long *in = &ck->lost[(size_t)edges[e]->target * words + w];
          if (out & ~*in) { *in |= out; changed = 1; }
        }
    }
  }
  free(order); free(kept); free(collects);
}
static int lir_starts_lost(const LirChecker *ck, int h, int b) {
  return ck->lost[(size_t)b * (size_t)ck->nwords + (size_t)ck->bit[h] / 64] >> (ck->bit[h] % 64) & 1;
}
static void lir_check_holder(LirChecker *ck, int h) {
  /* (the printer leaves it unset until then) */
  if (lir_frame_clears(ck, h) && !lir_has_frame(ck, ck->block)) lir_fail(ck, "a C local the frame clears is read before it is set up");
  if (ck->bit[h] < 0) return;
  int since = !lir_in_frame(ck, h, ck->block);   /* does a collection in this block empty it? */
  int lost = ck->written[h] > ck->began ? since && ck->collected > ck->written[h]
             : (since && ck->collected > ck->began) || lir_starts_lost(ck, h, ck->block);
  if (lost) lir_fail(ck, "a pointer is read after a collection it was not in the frame for");
}
/* A read of value v by the step or end being printed, with whatever is
   computed inside it. */
static void lir_check_read(LirChecker *ck, int v, int nesting) {
  const LirFunc *fn = ck->fn;
  if (ck->err) return;
  if (ck->plan->place[v] == LIR_UNREAD) { lir_fail(ck, "a value is read that is kept nowhere"); return; }
  if (ck->plan->place[v] == LIR_HELD) {
    int home = ck->plan->home[v];
    if (ck->nsharing[home] > 1 && ck->places.block[v] != ck->block) lir_fail(ck, "a value read in another block shares its C local");
    else if (ck->nsharing[home] > 1 && ck->holds[home] != v) lir_fail(ck, "a C local is written again before its value is read");
    else lir_check_holder(ck, fn->nlocals + home);
    return;
  }
  const LirStep *step = &fn->blocks[ck->places.block[v]].steps[ck->places.at[v]];
  LirPlacing how = lir_placing(fn, step);
  if (how == LIR_COPIES) return;
  if (nesting >= LIR_MAX_NESTING) { lir_fail(ck, "an expression is nested too deep"); return; }
  if (ck->places.block[v] != ck->block) { lir_fail(ck, "a value is computed in another block than its step's"); return; }
  if (ck->printed[v]++) { lir_fail(ck, "a value is computed twice"); return; }
  if (how == LIR_READS_LOCAL) {
    if (ck->written[step->u.local] > lir_time(ck, ck->places.at[v])) { lir_fail(ck, "a local is read after a store its step came before"); return; }
    lir_check_holder(ck, step->u.local);
  }
  for (int i = 0; i < step->noperands; i++) lir_check_read(ck, lir_operands(fn, step)[i], nesting + 1);
}
/* A caller keeps the pointers it hands to a call that may collect. */
static void lir_check_passed(LirChecker *ck, const LirStep *step) {
  const LirFunc *fn = ck->fn;
  for (int i = 0; i < step->noperands && !ck->err; i++) {
    int v = lir_operands(fn, step)[i];
    if (!lir_is_pointer(fn->value_types[v])) continue;
    int h = -1;
    if (ck->plan->place[v] == LIR_HELD) h = fn->nlocals + ck->plan->home[v];
    else {
      const LirStep *def = &fn->blocks[ck->places.block[v]].steps[ck->places.at[v]];
      if (def->op == LIR_LOAD) h = def->u.local;
    }
    if (h >= 0 && !lir_in_frame(ck, h, ck->block)) lir_fail(ck, "a pointer handed to a call that may collect is not in the frame");
  }
}
/* A write ahead of the frame: a collection before the frame is set up would
   leave it naming what is gone. (A parameter, written before any step, is
   looked at where the frame is set up.) */
static void lir_check_early(LirChecker *ck, int h) {
  if (lir_frame_clears(ck, h) && !lir_has_frame(ck, ck->block)) lir_fail(ck, "a C local the frame names is written before it is set up");
}
static void lir_check_block(LirChecker *ck, int b) {
  const LirFunc *fn = ck->fn;
  const LirBlock *bb = &fn->blocks[b];
  ck->block = b;
  ck->began = ck->now;
  for (int i = 0; i < ck->nframed && b == ck->plan->frame_block; i++) {
    int h = ck->plan->frame[i];
    if (lir_frame_clears(ck, h)) ck->written[h] = ck->began + 1;
    else if (lir_starts_lost(ck, h, b)) lir_fail(ck, "the frame names a parameter after a collection");
  }
  for (int i = 0; i < bb->nparams; i++) {
    if (ck->plan->place[bb->first_param + i] != LIR_HELD) continue;
    int h = fn->nlocals + ck->plan->home[bb->first_param + i];
    lir_check_early(ck, h);
    if (ck->framed[h] && b == ck->plan->frame_block) lir_fail(ck, "the frame clears a parameter of its block");
  }
  for (int i = 0; i < bb->nparams; i++)
    if (ck->plan->place[bb->first_param + i] == LIR_HELD) ck->written[fn->nlocals + ck->plan->home[bb->first_param + i]] = ck->began + 1;
  for (int i = 0; i < bb->nsteps && !ck->err; i++) {
    const LirStep *step = &bb->steps[i];
    ck->now = lir_time(ck, i);
    if (!lir_is_printed(ck, step)) continue;
    for (int k = 0; k < step->noperands; k++) lir_check_read(ck, lir_operands(fn, step)[k], 0);
    if (step->op == LIR_LOAD) lir_check_holder(ck, step->u.local);
    if (lir_collects(fn, step)) { lir_check_passed(ck, step); ck->collected = ck->now; }
    int h = lir_written_by(ck, step);
    if (h < 0) continue;
    lir_check_early(ck, h);
    ck->written[h] = ck->now;
    if (h >= fn->nlocals) ck->holds[h - fn->nlocals] = step->value;
  }
  ck->now = lir_time(ck, bb->nsteps);
  if (bb->term.value >= 0) lir_check_read(ck, bb->term.value, 0);
  const LirEdge *edges[2];
  for (int e = lir_edges(&bb->term, edges) - 1; e >= 0; e--)
    for (int i = 0; i < edges[e]->nargs && !ck->err; i++) {
      int v = lir_edge_args(fn, edges[e])[i];
      if (ck->plan->place[fn->blocks[edges[e]->target].first_param + i] != LIR_HELD) continue;
      /* (the parameters are written one after another, and what is computed
         among those writes could read one of them) */
      if (ck->plan->place[v] == LIR_INLINE &&
          lir_placing(fn, &fn->blocks[ck->places.block[v]].steps[ck->places.at[v]]) != LIR_COPIES)
        lir_fail(ck, "an edge's argument is computed while parameters are written");
      lir_check_read(ck, v, 0);
    }
}
const char *lir_check_plan(const LirFunc *fn, const LirPlan *plan) {
  size_t nhomes = (size_t)plan->nhomes + 1, nh = (size_t)fn->nlocals + nhomes;
  LirChecker ck = { .fn = fn, .plan = plan };
  ck.nsharing = sp_xcalloc(nhomes, sizeof(int)); ck.holds = sp_xcalloc(nhomes, sizeof(int));
  ck.framed = sp_xcalloc(nh, 1); ck.bit = sp_xmalloc(sizeof(int) * nh); ck.written = sp_xcalloc(nh, sizeof(int));
  ck.printed = sp_xcalloc((size_t)fn->nvalues + 1, 1);
  int n, *order = lir_block_order(fn, &n);
  lir_find_places(fn, order, n, &ck.places);
  free(order);
  lir_check_homes(&ck);
  if (!ck.err) lir_check_frame(&ck);
  if (!ck.err) lir_find_lost(&ck);
  for (int b = 0; b < fn->nblocks && !ck.err; b++) lir_check_block(&ck, b);
  lir_free_places(&ck.places);
  free(ck.nsharing); free(ck.holds); free(ck.framed); free(ck.bit);
  free(ck.lost); free(ck.written); free(ck.printed);
  return ck.err;
}
