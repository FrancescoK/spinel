/* lir.c -- typed steps in basic blocks: building a method, what each kind of
   step does, and the checks made over it. See lir.h.

   Nothing here reads the program's source or the analysis: a method is
   built from answers its caller already has. */
#include "lir.h"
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
void lir_set_text(LirFunc *fn, LirStep *step, const char *text) { step->text = lir_keep(fn, text); }

static void lir_end(LirFunc *fn, int block, LirTerm term) {
  LirBlock *bb = lir_open_block(fn, block);
  if (bb) bb->term = term;
}
void lir_jump(LirFunc *fn, int block, int target, const int *args, int nargs, int node) {
  if (!lir_values_ok(fn, args, nargs)) return;
  lir_end(fn, block, (LirTerm){ .kind = LIR_JUMP, .value = -1, .node = node,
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
void lir_unreachable(LirFunc *fn, int block, int node) {
  lir_end(fn, block, (LirTerm){ .kind = LIR_UNREACHABLE, .value = -1, .node = node });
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
    [LIR_ADD] = { "add", "+",  "sp_int_add", NULL,      0 },
    [LIR_SUB] = { "sub", "-",  "sp_int_sub", NULL,      0 },
    [LIR_MUL] = { "mul", "*",  "sp_int_mul", NULL,      0 },
    [LIR_DIV] = { "div", "/",  "sp_idiv",    NULL,      0 },
    [LIR_MOD] = { "mod", "%",  "sp_imod",    "sp_fmod", 0 },
    [LIR_EQ]  = { "eq",  "==", NULL,         NULL,      1 },
    [LIR_NE]  = { "ne",  "!=", NULL,         NULL,      1 },
    [LIR_LT]  = { "lt",  "<",  NULL,         NULL,      1 },
    [LIR_LE]  = { "le",  "<=", NULL,         NULL,      1 },
    [LIR_GT]  = { "gt",  ">",  NULL,         NULL,      1 },
    [LIR_GE]  = { "ge",  ">=", NULL,         NULL,      1 },
  };
  return &rows[op];
}
const char *lir_runtime_fn(const LirFunc *fn, const LirStep *step) {
  if (step->op != LIR_BINOP && step->op != LIR_UNOP) return NULL;
  int type = fn->value_types[lir_operands(fn, step)[0]];
  if (step->op == LIR_UNOP) return step->u.unop == LIR_NEG && type == LIR_INT ? "sp_int_neg" : NULL;
  const LirBinopInfo *op = lir_binop_info(step->u.binop);
  return type == LIR_INT ? op->int_fn : type == LIR_FLOAT ? op->float_fn : NULL;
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
  for (int b = 0; b < fn->nblocks; b++)
    for (int i = 0; i < fn->blocks[b].nparams; i++) defined[fn->blocks[b].first_param + i] = 1;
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
/* The method by repeated intersection (Cooper, Harvey, Kennedy). One pass
   settles a method whose loops have one entry, as every loop of the source
   has, and a second one sees that nothing changes. An intersection climbs
   the tree, so the cost is the number of edges times the tree's depth at
   the worst, which takes a join of many blocks at each of many depths. */
static void lir_find_places(const LirFunc *fn, const int *order, int n, LirPlaces *pl) {
  size_t nb = (size_t)fn->nblocks;
  int *idom = sp_xmalloc(sizeof(int) * nb), *rank = sp_xcalloc(nb, sizeof(int)), *next = sp_xcalloc(nb, sizeof(int));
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
/* Has each value of the list been computed on every way to step `at` of block b? */
static const char *lir_verify_reads(const LirPlaces *pl, const int *list, int n, int b, int at) {
  for (int i = 0; i < n; i++) {
    int d = pl->block[list[i]];
    if (d < 0) return "a value is read that nothing defines";
    int ruled = pl->number[b] >= pl->number[d] && pl->number[b] < pl->number[d] + pl->size[d];
    if (d == b ? pl->at[list[i]] >= at : !ruled) return "a value is read where it may not have been computed";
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
      if (fn->blocks[at].term.edge.nargs) break;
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
  for (int b = 0; b < fn->nblocks; b++) lir_fold_return(fn, &fn->blocks[b].term);
  lir_reorder(fn);
}
