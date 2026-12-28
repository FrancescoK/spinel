/* lir_lower.c -- a method's body to the steps of lir.h, and the method to C.

   The answers are the plans': which function a call runs (call_plan.h), how a
   value is held (repr.h), where a loop polls (codegen_internal.h). What a plan
   answers with more than one step can say, or what the steps have no kind for,
   refuses the whole method, and it is written as it always was: nothing has
   been written, and no table changed, by the time a method is refused. */
#include "lir.h"
#include "call_plan.h"
#include "codegen_call_arms.h"
#include "value_pos.h"
#include "analyze.h"

typedef struct {
  Compiler *c;
  int si;                    /* the method's scope */
  LirFunc *fn;
  int block;                 /* the one being filled */
  int nloops;                /* the loops around the node being lowered, a loop's own test in it */
  int leave, next;           /* the innermost one's blocks for break and next */
  int *locals;               /* by the scope's local: the LirLocal, or -1 */
  int *callees, ncallees;    /* by LirCallee: the scope called */
  const char *refused;       /* why the method is not one for the steps, or NULL */
} Lowering;

/* The first reason stands. Every function below answers at once after one. */
static int lower_refuse(Lowering *l, const char *why) {
  if (!l->refused) l->refused = why;
  return -1;
}

/* ---- types and names ---- */

/* The type of a representation; the method is refused where there is none. */
static int lower_type(Lowering *l, Repr r) {
  Buf name = {0};
  emit_result_ctype(l->c, r, &name);
  int type = lir_type(l->fn, r, name.p ? name.p : "");
  free(name.p);
  if (type == LIR_NO_TYPE) lower_refuse(l, "a value the steps do not hold");
  return type;
}
static int lower_node_type(Lowering *l, int id) { return lower_type(l, repr_of(l->c, id)); }

static int lower_local(Lowering *l, int id) {
  Scope *s = &l->c->scopes[l->si];
  const char *name = nt_str(l->c->nt, id, "name");
  LocalVar *lv = name && comp_scope_of(l->c, id) == s ? scope_local(s, name) : NULL;
  if (!lv) return lower_refuse(l, "a local of another scope");
  int i = (int)(lv - s->locals);
  if (l->locals[i] >= 0) return l->locals[i];
  /* (one a read may find before any write is nil there, which a plain number has no form for) */
  if (lv->is_cell || lv->maybe_unset || lv->or_written) return lower_refuse(l, "a local that is captured or may be unset");
  int type = lower_type(l, repr_of_slot(l->c, lv));
  if (l->refused) return -1;
  SpName c_name = {0};
  l->locals[i] = lir_local(l->fn, type, sp_namef(&c_name, "lv_%s", lv->name), lv->is_param);
  sp_name_drop(&c_name);
  return l->locals[i];
}

/* ---- values ----
   lower_value lowers node id to a value of the type its reader takes it as;
   a node of another type refuses the method, as no step converts a
   representation. lower_effect runs it for what it does, and lower_test goes
   on to one block or another by its truth. */
static int lower_value(Lowering *l, int id, int type);
static void lower_effect(Lowering *l, int id);
static void lower_test(Lowering *l, int id, int yes, int no);

static int lower_new_block(Lowering *l) { return lir_block(l->fn, NULL, 0); }

/* After a jump: what follows is lowered into a block nothing leads to. */
static void lower_left(Lowering *l) { l->block = lower_new_block(l); }

static int lower_nil(Lowering *l, int type, int node) {
  if (!lir_is_pointer(type)) return lower_refuse(l, "nil where a plain value is taken");
  return lir_const_nil(l->fn, l->block, type, node);
}
/* The value of a node that never has one, in the block after its jump. */
static int lower_no_value(Lowering *l, int type) {
  switch (type) {
    case LIR_INT:   return lir_const_int(l->fn, l->block, 0, -1);
    case LIR_FLOAT: return lir_const_float(l->fn, l->block, 0.0, -1);
    case LIR_BOOL:  return lir_const_bool(l->fn, l->block, 0, -1);
    default:        return lir_const_nil(l->fn, l->block, type, -1);
  }
}

/* The statements of node id (none for -1): every one but the last for what
   it does, the last as the value, nil where there is none. */
static int lower_body_value(Lowering *l, int id, int type) {
  int n = 0;
  const int *stmts = id >= 0 ? nt_arr(l->c->nt, id, "body", &n) : NULL;
  for (int i = 0; i + 1 < n; i++) lower_effect(l, stmts[i]);
  return n > 0 ? lower_value(l, stmts[n - 1], type) : lower_nil(l, type, id);
}
static void lower_body_effect(Lowering *l, int id) {
  int n = 0;
  const int *stmts = id >= 0 ? nt_arr(l->c->nt, id, "body", &n) : NULL;
  for (int i = 0; i < n; i++) lower_effect(l, stmts[i]);
}

/* ---- conditionals ---- */

typedef struct { int then_stmts, otherwise; } LowerArms;   /* otherwise: an ElseNode, an elsif's IfNode, or -1 */
static LowerArms lower_arms(Lowering *l, int id) {
  const NodeTable *nt = l->c->nt;
  return (LowerArms){ nt_ref(nt, id, "statements"),
                      nt_ref(nt, id, nt_kind(nt, id) == NK_IfNode ? "subsequent" : "else_clause") };
}
/* Lower the test of an if, an unless or a ternary, and answer the block of
   its first arm and, in *other, of the second. */
static int lower_if_test(Lowering *l, int id, int *other) {
  int first = lower_new_block(l);
  *other = lower_new_block(l);
  int is_if = nt_kind(l->c->nt, id) == NK_IfNode;
  lower_test(l, nt_ref(l->c->nt, id, "predicate"), is_if ? first : *other, is_if ? *other : first);
  return first;
}
static int lower_if_value(Lowering *l, int id, int type) {
  const NodeTable *nt = l->c->nt;
  LowerArms arms = lower_arms(l, id);
  int other, first = lower_if_test(l, id, &other), join = lir_block(l->fn, &type, 1);
  l->block = first;
  int v = lower_body_value(l, arms.then_stmts, type);
  lir_jump(l->fn, l->block, join, &v, 1);
  l->block = other;
  if (arms.otherwise < 0) v = lower_nil(l, type, id);
  else if (nt_kind(nt, arms.otherwise) == NK_ElseNode) v = lower_body_value(l, nt_ref(nt, arms.otherwise, "statements"), type);
  else v = lower_value(l, arms.otherwise, type);
  lir_jump(l->fn, l->block, join, &v, 1);
  l->block = join;
  return lir_block_param(l->fn, join, 0);
}
static void lower_if_effect(Lowering *l, int id) {
  const NodeTable *nt = l->c->nt;
  LowerArms arms = lower_arms(l, id);
  int other, first = lower_if_test(l, id, &other), join = lower_new_block(l);
  l->block = first;
  lower_body_effect(l, arms.then_stmts);
  lir_jump(l->fn, l->block, join, NULL, 0);
  l->block = other;
  if (arms.otherwise >= 0 && nt_kind(nt, arms.otherwise) == NK_ElseNode) lower_body_effect(l, nt_ref(nt, arms.otherwise, "statements"));
  else if (arms.otherwise >= 0) lower_effect(l, arms.otherwise);
  lir_jump(l->fn, l->block, join, NULL, 0);
  l->block = join;
}

/* Go on to yes or no by the truth of value v. */
static void lower_branch(Lowering *l, int v, int type, int yes, int no, int node) {
  if (type == LIR_BOOL) lir_branch(l->fn, l->block, v, yes, no, node);
  else if (lir_is_pointer(type)) lir_branch(l->fn, l->block, lir_is_nil(l->fn, l->block, v, node), no, yes, node);
  else lir_jump(l->fn, l->block, yes, NULL, 0);   /* a number that holds no nil is true */
}
static int lower_and_or_value(Lowering *l, int id, int type) {
  const NodeTable *nt = l->c->nt;
  int left = lower_value(l, nt_ref(nt, id, "left"), type);
  int more = lower_new_block(l), done = lower_new_block(l), join = lir_block(l->fn, &type, 1);
  if (nt_kind(nt, id) == NK_AndNode) lower_branch(l, left, type, more, done, id);
  else lower_branch(l, left, type, done, more, id);
  lir_jump(l->fn, done, join, &left, 1);
  l->block = more;
  int right = lower_value(l, nt_ref(nt, id, "right"), type);
  lir_jump(l->fn, l->block, join, &right, 1);
  l->block = join;
  return lir_block_param(l->fn, join, 0);
}
static void lower_test(Lowering *l, int id, int yes, int no) {
  const NodeTable *nt = l->c->nt;
  if (l->refused) return;
  id = nt_paren_single(nt, id);
  switch (nt_kind(nt, id)) {
    case NK_TrueNode:  lir_jump(l->fn, l->block, yes, NULL, 0); return;
    case NK_FalseNode:
    case NK_NilNode:   lir_jump(l->fn, l->block, no, NULL, 0); return;
    case NK_AndNode:
    case NK_OrNode: {
      int more = lower_new_block(l), is_and = nt_kind(nt, id) == NK_AndNode;
      lower_test(l, nt_ref(nt, id, "left"), is_and ? more : yes, is_and ? no : more);
      l->block = more;
      lower_test(l, nt_ref(nt, id, "right"), yes, no);
      return;
    }
    case NK_CallNode:
      if (nt_name_is(nt, id, SYM_NOT_OP) && cplan_object_test(l->c, id)) {
        lower_test(l, nt_ref(nt, id, "receiver"), no, yes);
        return;
      }
      break;
    default: break;
  }
  int type = lower_node_type(l, id);
  if (l->refused) return;
  int v = lower_value(l, id, type);
  lower_branch(l, v, type, yes, no, id);
}

/* ---- operators ---- */

/* `a op b` on two plain values, whose meaning is the builtin's: the Integer
   operation, or the Float one with an Integer operand converted. */
static int lower_binary(Lowering *l, const char *op, int a, int atype, int b, int btype, int node) {
  static const struct { BopArithOp arith; LirBinop step; } ariths[] = {
    { BARITH_INT_ADD, LIR_ADD }, { BARITH_INT_SUB, LIR_SUB }, { BARITH_INT_MUL, LIR_MUL },
    { BARITH_INT_DIV, LIR_DIV }, { BARITH_INT_MOD, LIR_MOD },
    { BARITH_FLOAT_ADD, LIR_ADD }, { BARITH_FLOAT_SUB, LIR_SUB }, { BARITH_FLOAT_MUL, LIR_MUL },
    { BARITH_FLOAT_DIV, LIR_DIV }, { BARITH_FLOAT_MOD, LIR_MOD },
  };
  static const struct { const char *op; LirBinop step; } compares[] = {
    { "==", LIR_EQ }, { "!=", LIR_NE }, { "<", LIR_LT }, { "<=", LIR_LE }, { ">", LIR_GT }, { ">=", LIR_GE },
  };
  if (l->refused) return -1;
  /* (true and false have `==` and `!=` alone; numbers of two kinds compare by value, not as two Floats) */
  for (size_t i = 0; i < sizeof compares / sizeof *compares; i++)
    if (sp_streq(compares[i].op, op)) {
      if (atype != btype || (atype == LIR_BOOL && !is_eq_or_ne(op))) return lower_refuse(l, "a comparison of two kinds");
      return lir_binop(l->fn, l->block, compares[i].step, a, b, node);
    }
  if (atype > LIR_FLOAT || btype > LIR_FLOAT) return lower_refuse(l, "an operator the steps do not have");
  int in_float = atype == LIR_FLOAT || btype == LIR_FLOAT;
  BopArithOp arith = bop_arith_lookup(in_float ? TY_FLOAT : TY_INT, btype == LIR_FLOAT ? TY_FLOAT : TY_INT, op);
  for (size_t i = 0; i < sizeof ariths / sizeof *ariths; i++)
    if (ariths[i].arith == arith) {
      if (in_float && atype == LIR_INT) a = lir_int_to_float(l->fn, l->block, a, node);
      if (in_float && btype == LIR_INT) b = lir_int_to_float(l->fn, l->block, b, node);
      return lir_binop(l->fn, l->block, ariths[i].step, a, b, node);
    }
  return lower_refuse(l, "an operator the steps do not have");
}
static int lower_operator_call(Lowering *l, int id) {
  const NodeTable *nt = l->c->nt;
  const char *op = nt_str(nt, id, "name");
  int recv = nt_ref(nt, id, "receiver"), argc = 0;
  const int *argv = call_args(nt, id, &argc);
  int atype = lower_node_type(l, recv);
  if (argc == 0) {
    if (!sp_streq(op, "-@") || atype > LIR_FLOAT) return lower_refuse(l, "an operator the steps do not have");
    int a = lower_value(l, recv, atype);
    return lir_unop(l->fn, l->block, LIR_NEG, a, id);
  }
  int btype = lower_node_type(l, argv[0]);
  if (l->refused) return -1;
  int a = lower_value(l, recv, atype);
  int b = lower_value(l, argv[0], btype);
  return lower_binary(l, op, a, atype, b, btype, id);
}

/* ---- calls ---- */

/* Does the C function of method si take its positional parameters and nothing
   else, and answer as its scope declares? */
static int lower_plain_function(Compiler *c, int si) {
  const Scope *s = &c->scopes[si];
  ScopeAbi abi = repr_scope_abi(c, si);
  return s->name && s->def_node >= 0 && s->body >= 0 && s->class_id < 0 && !s->is_cmethod && scope_is_emitted(c, si) &&
         abi.params.plain_positional && !abi.takes_self && !abi.takes_self_cls && !abi.has_blk_param &&
         !s->yields && !s->is_proc_form && !s->is_lowered_yield && !s->fwd_target1 && s->entry == ENTRY_NONE &&
         !scope_reads_callee(c, si);
}
/* A bare call of a top-level def, by its own function. Answers its value,
   -1 for a function without one; *ret is the type it answers. */
static int lower_def_call(Lowering *l, int id, int *ret) {
  Compiler *c = l->c;
  const NodeTable *nt = c->nt;
  CplanBareTop top;
  *ret = LIR_VOID;
  if (!cplan_bare_top_def(c, id, -1, c->scopes[l->si].class_id, &top) || top.run_time || !cplan_call_unguarded(c, id) ||
      !lower_plain_function(c, top.mi))
    return lower_refuse(l, "a call that is not of one plain function");
  Scope *m = &c->scopes[top.mi];
  int argc = 0;
  const int *argv = call_args(nt, id, &argc);
  if (argc != m->nparams || nt_argv_has(nt, argv, argc, NT_ARG_SPLAT | NT_ARG_KEYWORDS | NT_ARG_BLOCK | NT_ARG_FORWARDING))
    return lower_refuse(l, "arguments that are not one for each parameter");
  int *types = sp_xcalloc((size_t)argc + 1, sizeof *types), *args = sp_xcalloc((size_t)argc + 1, sizeof *args);
  for (int i = 0; i < argc; i++) {
    LocalVar *p = scope_local(m, m->pnames[i]);
    types[i] = p ? lower_type(l, repr_of_slot(c, p)) : lower_refuse(l, "a parameter without a slot");
    if (!l->refused) args[i] = lower_value(l, argv[i], types[i]);
  }
  ScopeAbi abi = repr_scope_abi(c, top.mi);
  *ret = abi.ret_void ? LIR_VOID : lower_type(l, abi.ret);
  int v = -1;
  if (!l->refused) {
    int callee = lir_callee(l->fn, mc_method(c, m), *ret, types, argc, scope_cannot_collect(c, top.mi));
    l->callees = sp_xrealloc(l->callees, (size_t)(l->ncallees + 1) * sizeof *l->callees);
    l->callees[l->ncallees++] = top.mi;
    v = lir_call(l->fn, l->block, callee, args, argc, id);
  }
  free(types); free(args);
  return v;
}
static int lower_call_value(Lowering *l, int id, int type) {
  const NodeTable *nt = l->c->nt;
  int recv = nt_ref(nt, id, "receiver");
  if (recv < 0) {
    int ret, v = lower_def_call(l, id, &ret);
    if (l->refused) return -1;
    if (ret == LIR_VOID) return lower_nil(l, type, id);
    return ret == type ? v : lower_refuse(l, "a value of another type than its reader's");
  }
  if (cplan_scalar_operator(l->c, id)) {
    int v = lower_operator_call(l, id);
    if (l->refused) return -1;
    return l->fn->value_types[v] == type ? v : lower_refuse(l, "a value of another type than its reader's");
  }
  if (type == LIR_BOOL && cplan_object_test(l->c, id)) {
    int rtype = lower_node_type(l, recv), is_nil = nt_name_is(nt, id, SYM_NIL_P);
    if (l->refused) return -1;
    int v = lower_value(l, recv, rtype);
    if (lir_is_pointer(rtype)) return lir_is_nil(l->fn, l->block, v, id);
    if (rtype == LIR_BOOL && !is_nil) return lir_unop(l->fn, l->block, LIR_NOT, v, id);
    return lir_const_bool(l->fn, l->block, 0, id);
  }
  return lower_refuse(l, "a call that is not of one plain function");
}

/* ---- writes ---- */

static int lower_write(Lowering *l, int id) {
  const NodeTable *nt = l->c->nt;
  int local = lower_local(l, id), value = nt_ref(nt, id, "value");
  if (l->refused) return -1;
  int type = l->fn->locals[local].type, v;
  if (nt_kind(nt, id) == NK_LocalVariableWriteNode) v = lower_value(l, value, type);
  else {
    const char *op = nt_str(nt, id, "binary_operator");
    int vtype = lower_node_type(l, value);
    if (!op || lir_is_pointer(type) || !cplan_scalar_name_kept(l->c, op)) return lower_refuse(l, "an operator the steps do not have");
    int old = lir_load(l->fn, l->block, local, id);
    v = lower_binary(l, op, old, type, lower_value(l, value, vtype), vtype, id);
    if (!l->refused && l->fn->value_types[v] != type) return lower_refuse(l, "a value of another type than its reader's");
  }
  if (!l->refused) lir_store(l->fn, l->block, local, v, id);
  return v;
}

/* ---- jumps and loops ---- */

static void lower_return(Lowering *l, int id) {
  int argc = 0;
  const int *argv = call_args(l->c->nt, id, &argc);
  if (argc > 1 || nt_argv_has(l->c->nt, argv, argc, NT_ARG_SPLAT | NT_ARG_KEYWORDS)) { lower_refuse(l, "a return of several values"); return; }
  int ret = l->fn->ret;
  if (ret == LIR_VOID) {
    if (argc) lower_effect(l, argv[0]);
    if (!l->refused) lir_return_void(l->fn, l->block, id);
  }
  else {
    int v = argc ? lower_value(l, argv[0], ret) : lower_nil(l, ret, id);
    if (!l->refused) lir_return(l->fn, l->block, v, id);
  }
}
static void lower_loop_jump(Lowering *l, int id) {
  if (!l->nloops || nt_ref(l->c->nt, id, "arguments") >= 0) { lower_refuse(l, "a jump with a value"); return; }
  lir_jump(l->fn, l->block, nt_kind(l->c->nt, id) == NK_BreakNode ? l->leave : l->next, NULL, 0);
}
static void lower_while(Lowering *l, int id) {
  Compiler *c = l->c;
  int body = nt_ref(c->nt, id, "statements"), is_until = nt_kind(c->nt, id) == NK_UntilNode;
  /* (one that is marked, or polls once per run of passes, has no steps: with a poll at each pass it would be slower) */
  if (nt_loop_post(c->nt, id) || while_polls(c, id, l->nloops) != WHILE_PASSES) { lower_refuse(l, "a loop of another form"); return; }
  int polls = while_pass_polls(c, id, l->nloops);
  int sv_leave = l->leave, sv_next = l->next;
  int test = lower_new_block(l), pass = lower_new_block(l), latch = lower_new_block(l), after = lower_new_block(l);
  lir_jump(l->fn, l->block, test, NULL, 0);
  /* (a jump in the test is this loop's too: a break leaves it, a next tests again) */
  l->leave = after; l->next = latch; l->nloops++;
  l->block = test;
  lower_test(l, nt_ref(c->nt, id, "predicate"), is_until ? after : pass, is_until ? pass : after);
  l->block = pass;
  lower_body_effect(l, body);
  lir_jump(l->fn, l->block, latch, NULL, 0);
  if (polls) lir_poll(l->fn, latch, sig_poll_stmt(), id);
  lir_jump(l->fn, latch, test, NULL, 0);
  l->leave = sv_leave; l->next = sv_next; l->nloops--;
  l->block = after;
}
/* Does loop id end by a break alone, and hold none of its own? What is after
   it is never reached. */
static int lower_loop_endless(Lowering *l, int id) {
  const NodeTable *nt = l->c->nt;
  int pred = nt_paren_single(nt, nt_ref(nt, id, "predicate"));
  return nt_kind(nt, pred) == (nt_kind(nt, id) == NK_WhileNode ? NK_TrueNode : NK_FalseNode) &&
         vp_first_jump(nt, nt_ref(nt, id, "statements"), VJ_BREAK) < 0;
}

/* ---- nodes ---- */

static int lower_value(Lowering *l, int id, int type) {
  const NodeTable *nt = l->c->nt;
  if (l->refused) return -1;
  int v = -1;
  switch (nt_kind(nt, id)) {
    case NK_ParenthesesNode: return lower_body_value(l, nt_ref(nt, id, "body"), type);
    case NK_StatementsNode:  return lower_body_value(l, id, type);
    case NK_IfNode:
    case NK_UnlessNode:      return lower_if_value(l, id, type);
    case NK_AndNode:
    case NK_OrNode:          return lower_and_or_value(l, id, type);
    case NK_CallNode:        return lower_call_value(l, id, type);
    case NK_NilNode:         return lower_nil(l, type, id);
    case NK_ReturnNode: case NK_BreakNode: case NK_NextNode:
      lower_effect(l, id);
      return l->refused ? -1 : lower_no_value(l, type);
    case NK_WhileNode: case NK_UntilNode:
      lower_effect(l, id);
      if (l->refused) return -1;
      return lower_loop_endless(l, id) ? lower_no_value(l, type) : lower_nil(l, type, id);

    case NK_IntegerNode:
      if (nt_str(nt, id, "bigval")) return lower_refuse(l, "an Integer of more than 64 bits");
      v = lir_const_int(l->fn, l->block, nt_int(nt, id, "value", 0), id);
      break;
    case NK_FloatNode: {
      const char *digits = nt_content(nt, id);
      v = lir_const_float(l->fn, l->block, digits ? strtod(digits, NULL) : 0.0, id);
      break;
    }
    case NK_TrueNode:  v = lir_const_bool(l->fn, l->block, 1, id); break;
    case NK_FalseNode: v = lir_const_bool(l->fn, l->block, 0, id); break;
    case NK_StringNode: {
      if (!repr_frozen_literal(l->c, id)) return lower_refuse(l, "a String literal that is made anew");
      int own = lower_type(l, repr_storage(l->c, TY_STRING));   /* (its object, not the bytes its node stands for) */
      if (l->refused) return -1;
      const char *bytes = nt_str(nt, id, "content");
      v = lir_const_str(l->fn, l->block, own, bytes ? bytes : "", bytes ? (int)nt_str_len(nt, id, "content") : 0, id);
      break;
    }
    case NK_LocalVariableReadNode: {
      int local = lower_local(l, id);
      if (l->refused) return -1;
      v = lir_load(l->fn, l->block, local, id);
      break;
    }
    case NK_LocalVariableWriteNode:
    case NK_LocalVariableOperatorWriteNode:
      v = lower_write(l, id);
      break;
    default:
      return lower_refuse(l, nt_type(nt, id));
  }
  if (l->refused) return -1;
  return l->fn->value_types[v] == type ? v : lower_refuse(l, "a value of another type than its reader's");
}
static void lower_effect(Lowering *l, int id) {
  const NodeTable *nt = l->c->nt;
  if (l->refused) return;
  switch (nt_kind(nt, id)) {
    case NK_ParenthesesNode: lower_body_effect(l, nt_ref(nt, id, "body")); return;
    case NK_StatementsNode:  lower_body_effect(l, id); return;
    case NK_IfNode:
    case NK_UnlessNode:      lower_if_effect(l, id); return;
    case NK_WhileNode:
    case NK_UntilNode:       lower_while(l, id); return;
    case NK_ReturnNode:      lower_return(l, id); lower_left(l); return;
    case NK_BreakNode:
    case NK_NextNode:        lower_loop_jump(l, id); lower_left(l); return;
    case NK_LocalVariableWriteNode:
    case NK_LocalVariableOperatorWriteNode: (void)lower_write(l, id); return;
    case NK_NilNode: case NK_TrueNode: case NK_FalseNode: case NK_IntegerNode: case NK_FloatNode:
    case NK_LocalVariableReadNode: return;
    case NK_AndNode:
    case NK_OrNode: {
      int is_and = nt_kind(nt, id) == NK_AndNode, more = lower_new_block(l), after = lower_new_block(l);
      lower_test(l, nt_ref(nt, id, "left"), is_and ? more : after, is_and ? after : more);
      l->block = more;
      lower_effect(l, nt_ref(nt, id, "right"));
      lir_jump(l->fn, l->block, after, NULL, 0);
      l->block = after;
      return;
    }
    case NK_CallNode:
      if (nt_ref(nt, id, "receiver") < 0) { int ret; (void)lower_def_call(l, id, &ret); return; }
      break;
    default: break;
  }
  int type = lower_node_type(l, id);
  if (!l->refused) (void)lower_value(l, id, type);
}

/* ---- methods ---- */

/* What the program's methods hold that the steps have no kind for, or NULL. */
static const char *lower_program_unfit(Compiler *c) {
  if (g_promote_mode) return "a program whose Integers may become Bignums";
  if (g_debug || g_no_root_elision || g_no_root_frame) return "a build that keeps every value where a debugger looks";
  if (g_cgp.uses_threads || g_cgp.uses_finalizers) return "a program with threads or finalizers";
  return dedit_on(c) ? "a program that asks where it was called from" : NULL;
}
/* ...and what method si has beside its body and the collector's frame. What
   emit_method writes around a body for any other reason belongs here. */
static const char *lower_method_unfit(Compiler *c, int si) {
  const Scope *s = &c->scopes[si];
  if (!lower_plain_function(c, si) || s->is_ext_entry) return "a method that is not one plain function";
  if (s->blk_param) return "a block parameter";
  if (s->cs_synth) return "a body the compiler made";
  if (s->ret_rbs_cont || s->ret_rbs_seeded) return "a value checked at the return";
  if (s->env_host || s->has_env_child) return "a method that shares its locals";
  if (s->upl_id || method_leaves_pp(c, s)) return "a method that records that it runs";
  return scope_has_begin(c, si) || scope_creates_returning_proc(c, si) ? "a method a jump comes back to" : NULL;
}
static LirFunc *lower_method(Lowering *l) {
  Compiler *c = l->c;
  Scope *s = &c->scopes[l->si];
  l->fn = lir_func_new(s->name);
  l->locals = sp_xmalloc(((size_t)s->nlocals + 1) * sizeof *l->locals);
  for (int i = 0; i < s->nlocals; i++) l->locals[i] = -1;
  ScopeAbi abi = repr_scope_abi(c, l->si);
  int ret = abi.ret_void ? LIR_VOID : lower_type(l, abi.ret);
  /* (every parameter is one: the signature declares those the body does not read too) */
  for (int i = 0; i < s->nparams; i++) {
    LocalVar *p = scope_local(s, s->pnames[i]);
    if (!p || p->rbs_box) lower_refuse(l, "a parameter checked at the call");
    else (void)lower_type(l, repr_of_slot(c, p));
  }
  if (!l->refused) {
    lir_set_ret_type(l->fn, ret);
    l->block = lower_new_block(l);
    if (method_entry_polls(c, l->si)) lir_poll(l->fn, l->block, sig_poll_stmt(), -1);
    if (ret == LIR_VOID) {
      lower_effect(l, s->body);
      if (!l->refused) lir_return_void(l->fn, l->block, -1);
    }
    else {
      int v = lower_value(l, s->body, ret);
      if (!l->refused) lir_return(l->fn, l->block, v, -1);
    }
  }
  return l->fn;
}

/* The texts of a method that is sure to be printed, and what its calls bind
   for the reports that ask. */
static void lower_texts(Lowering *l, const LirPlan *plan) {
  Compiler *c = l->c;
  for (int b = 0; b < l->fn->nblocks; b++)
    for (int i = 0; i < l->fn->blocks[b].nsteps; i++) {
      LirStep *step = &l->fn->blocks[b].steps[i];
      Buf text = {0};
      int has = 0;
      if (step->op == LIR_CALL) nd_callee(c, step->node, l->callees[step->u.callee], -1, 0);
      if (!lir_takes_text(l->fn, step) || (step->op == LIR_CONST_STR && plan->place[step->value] == LIR_UNREAD)) continue;
      if (step->op == LIR_CONST_STR) has = emit_frozen_literal_handle(c, step->node, &text);
      else {
        /* (a write's is its operand's place, a call's its own) */
        int argc = 0, value = nt_ref(c->nt, step->node, "value");
        const int *argv = value < 0 ? call_args(c->nt, step->node, &argc) : NULL;
        has = emit_int_div_site(c, value >= 0 ? value : step->node, step->u.binop == LIR_DIV ? "/" : "%",
                                value >= 0 ? value : argv[0], &text);
      }
      if (has) lir_set_text(l->fn, step, text.p);
      free(text.p);
    }
}
static void lower_line(void *context, int node, Buf *out) { emit_line_directive(context, node, out); }

static void lower_broken(const Lowering *l, const char *what) {
  fprintf(stderr, "spinel: internal error: the steps of method '%s': %s\n", l->fn->name, what);
  exit(1);
}
/* See lir.h. */
int lir_emit_method(Compiler *c, Scope *s, int in_root_context, Buf *out) {
  Lowering l = { .c = c, .si = (int)(s - c->scopes), .leave = -1, .next = -1 };
  l.refused = lower_program_unfit(c);
  if (!l.refused) l.refused = lower_method_unfit(c, l.si);
  LirFunc *fn = l.refused ? NULL : lower_method(&l);
  LirPlan *plan = NULL;
  if (!l.refused) {
    const char *err = lir_verify_structure(fn);
    if (!err) { lir_simplify(fn); err = lir_verify(fn); }
    if (!err) plan = lir_plan(fn);
    /* (one a loop calls takes the root stack from its caller, which the printer has no form for) */
    if (plan && in_root_context && plan->nframe) lower_refuse(&l, "a frame set up by the caller");
    /* (asked ahead of any fault: the list can take back a method whose steps are wrong) */
    else if (!decide_fn("typed-steps", decide_method_site(c, s), NULL)) lower_refuse(&l, "a method the decision list leaves out");
    else {
      if (!err) err = lir_check_plan(fn, plan);
      if (err) lower_broken(&l, err);
    }
  }
  if (g_lir_dump) {
    Buf text = {0};
    if (l.refused) buf_printf(&text, "%s: refused: %s\n", s->name, l.refused);
    else lir_dump(fn, plan, &text);
    fputs(text.p, stderr);
    free(text.p);
  }
  if (!l.refused) {
    lower_texts(&l, plan);
    emit_line_directive(c, s->def_node, out);
    emit_method_signature(c, s, out);
    const char *err = lir_print(fn, plan, lower_line, c, out);
    if (err) lower_broken(&l, err);
  }
  lir_plan_free(plan);
  if (fn) lir_func_free(fn);
  free(l.locals); free(l.callees);
  return !l.refused;
}
