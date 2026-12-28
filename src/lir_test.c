/* lir_test.c -- what src/lir.c and src/lir_emit.c promise, tested without a
   Ruby program (--check-lir). A check is worth what it refuses, so every
   message has a method that is right but for one change. */
#include "lir.h"
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct { int nchecks, nfailed; } LirTally;

static void lir_expect(LirTally *t, const char *what, const char *got, const char *want) {
  t->nchecks++;
  if (!got) got = "(nothing)";
  if (!want) want = "(nothing)";
  if (!strcmp(got, want)) return;
  t->nfailed++;
  fprintf(stderr, "lir: %s\n--- expected\n%s\n--- got\n%s\n", what, want, got);
}

/* ---- a method that has every kind of step ----
     b0                    -> b1 with 0, node
     b1 (v0: i, v1: kept)  i < n ? b2 : b4
     b2  poll              !(kept == nil) ? b3 : b5
     b3  note(make(kept))  -> b1 with i + 1, the new one
     b4  half = i * 0.5    return kept
     b5                    return nil */
enum { POINTER = LIR_FIRST_POINTER, STRING };
static Repr lir_object_repr(int class_id) {
  return (Repr){ .kind = RK_PTR, .ty = ty_object(class_id), .as_ty = ty_object(class_id) };
}
static Repr lir_string_repr(int handle) {
  return (Repr){ .kind = RK_PTR, .ty = TY_STRING, .as_ty = TY_STRING, .handle = handle != 0 };
}
static LirFunc *lir_new_method(void) {
  LirFunc *fn = lir_func_new("walk");
  lir_type(fn, lir_object_repr(0), "sp_Node *");
  lir_type(fn, lir_string_repr(1), "sp_String *");
  lir_set_ret_type(fn, POINTER);
  return fn;
}
static LirFunc *lir_whole_method(void) {
  LirFunc *fn = lir_new_method();
  int n = lir_local(fn, LIR_INT, "lv_n", 1), node = lir_local(fn, POINTER, "lv_node", 1);
  int half = lir_local(fn, LIR_FLOAT, "lv_half", 0);
  int make = lir_callee(fn, "sp_make", POINTER, (int[]){ POINTER, STRING }, 2, 0);
  int note = lir_callee(fn, "sp_note", LIR_VOID, (int[]){ POINTER }, 1, 1);
  lir_block(fn, NULL, 0);
  lir_block(fn, (int[]){ LIR_INT, POINTER }, 2);
  for (int b = 2; b < 6; b++) lir_block(fn, NULL, 0);
  int i = lir_block_param(fn, 1, 0), kept = lir_block_param(fn, 1, 1);

  int zero = lir_const_int(fn, 0, 0, 1);
  lir_jump(fn, 0, 1, (int[]){ zero, lir_load(fn, 0, node, 1) }, 2);
  lir_branch(fn, 1, lir_binop(fn, 1, LIR_LT, i, lir_load(fn, 1, n, 2), 2), 2, 4, 2);
  lir_poll(fn, 2, "sp_poll()", 2);
  int next = lir_binop(fn, 2, LIR_ADD, i, lir_const_int(fn, 2, 1, 3), 3);
  lir_branch(fn, 2, lir_unop(fn, 2, LIR_NOT, lir_is_nil(fn, 2, kept, 4), 4), 3, 5, 4);
  int text = lir_const_str(fn, 3, STRING, "a\n\"", 3, 5);
  int made = lir_call(fn, 3, make, (int[]){ kept, text }, 2, 5);
  lir_call(fn, 3, note, &made, 1, 6);
  lir_jump(fn, 3, 1, (int[]){ next, made }, 2);
  int real = lir_int_to_float(fn, 4, i, 7);
  lir_store(fn, 4, half, lir_binop(fn, 4, LIR_MUL, real, lir_const_float(fn, 4, 0.5, 7), 7), 7);
  lir_return(fn, 4, kept, 8);
  lir_return(fn, 5, lir_const_nil(fn, 5, POINTER, 9), 9);
  return fn;
}
/* (the steps by block and place, as laid out above) */
static void lir_change_operand(LirFunc *fn, int block, int at, int i, int value) {
  fn->operands[fn->blocks[block].steps[at].first + i] = value;
}
enum { V_I, V_KEPT, V_ZERO, V_NODE, V_N, V_LESS, V_ONE, V_NEXT, V_ISNIL, V_NOTNIL, V_TEXT, V_MADE, V_REAL, V_HALF, V_PRODUCT, V_NIL };

/* Make the which'th change; answers the message it is due, NULL past the last. */
static const char *lir_break_structure(LirFunc *fn, int which) {
  LirBlock *bb = fn->blocks;
  switch (which) {
    case 0: fn->nblocks = 0; return "a method has no block";
    case 1: bb[0].nparams = 1; return "the first block has parameters";
    case 2: bb[4].term.kind = LIR_OPEN; return "a block has no end";
    case 3: bb[3].steps[2].u.callee = 2; return "a call names a function that does not exist";
    case 4: bb[4].steps[3].u.local = 3; return "a step names a local that does not exist";
    case 5: bb[3].steps[1].noperands = 1; return "a call has not one argument for each parameter";
    case 6: bb[2].steps[2].noperands = 1; return "a step has the wrong number of operands";
    case 7: bb[2].steps[2].first = fn->noperands - 1; return "a step has the wrong number of operands";
    case 8: lir_change_operand(fn, 2, 2, 1, 99); return "a step reads a value that does not exist";
    case 9: bb[2].steps[2].value = -1; return "a step with a value defines none";
    case 10: bb[4].steps[3].value = V_PRODUCT; return "a step without a value defines one";
    case 11: bb[2].steps[2].value = 99; return "a step defines a value that does not exist";
    case 12: bb[2].steps[2].value = V_ONE; return "a value is defined twice";
    case 13: bb[2].steps[2].value = V_KEPT; return "a value is defined twice";
    case 14: bb[4].term.value = -1; return "a block's end reads a value that does not exist";
    case 15: bb[1].term.other.target = 6; return "an edge leads to a block that does not exist";
    case 16: bb[1].term.other.target = 0; return "an edge leads back to the first block";
    case 17: bb[3].term.edge.nargs = 1; return "an edge has not one argument for each parameter";
    case 18: fn->operands[bb[3].term.edge.first] = 99; return "an edge passes a value that does not exist";
    case 19: bb[5].first_param = V_KEPT; bb[5].nparams = 1; return "a value is defined twice";
    case 20: bb[1].first_param = fn->nvalues - 1; return "a block has a parameter that does not exist";
    case 21: bb[2].steps[0].text = NULL; return "a safe point has no text";
    default: return NULL;
  }
}
/* Ask a builder for the which'th thing it cannot do. */
static const char *lir_misuse_builder(LirFunc *fn, int which) {
  int b = lir_block(fn, NULL, 0), v = lir_const_int(fn, b, 1, -1);
  switch (which) {
    case 0: lir_return_void(fn, b, -1); lir_poll(fn, b, "sp_poll()", -1); return "a step is put after the end of its block";
    case 1: lir_return_void(fn, b, -1); lir_return_void(fn, b, -1); return "a step is put after the end of its block";
    case 2: lir_poll(fn, b + 1, "sp_poll()", -1); return "a step is put in a block that does not exist";
    case 3: lir_local(fn, LIR_VOID, "lv_x", 0); return "a type is not one of the method's";
    case 4: lir_set_ret_type(fn, LIR_NO_TYPE); return "a type is not one of the method's";
    case 5: lir_block(fn, (int[]){ 99 }, 1); return "a type is not one of the method's";
    case 6: lir_callee(fn, "sp_f", LIR_INT, (int[]){ LIR_NO_TYPE }, 1, 0); return "a type is not one of the method's";
    case 7: lir_load(fn, b, 0, -1); return "a step names a local that does not exist";
    case 8: lir_call(fn, b, 0, NULL, 0, -1); return "a call names a function that does not exist";
    case 9: lir_binop(fn, b, LIR_ADD, v, -1, -1); return "a step is given an operand that is no value";
    case 10: lir_jump(fn, b, b, (int[]){ 99 }, 1); return "a step is given an operand that is no value";
    default: return NULL;
  }
}
static void lir_test_structure(LirTally *t) {
  LirFunc *fn = lir_whole_method();
  lir_expect(t, "a method with every kind of step", lir_verify_structure(fn), NULL);
  lir_func_free(fn);
  const char *want = "";
  for (int which = 0; want; which++) {
    fn = lir_whole_method();
    want = lir_break_structure(fn, which);
    if (want) lir_expect(t, "a change to the structure", lir_verify_structure(fn), want);
    lir_func_free(fn);
  }
  want = "";
  for (int which = 0; want; which++) {
    fn = lir_func_new("misuse");
    want = lir_misuse_builder(fn, which);
    if (want) lir_expect(t, "a builder misused", lir_verify_structure(fn), want);
    lir_func_free(fn);
  }
}

static void lir_expect_type(LirTally *t, const char *what, int got, int want) {
  char g[16], w[16];
  snprintf(g, sizeof g, "%d", got);
  snprintf(w, sizeof w, "%d", want);
  lir_expect(t, what, g, w);
}
static void lir_test_types(LirTally *t) {
  LirFunc *fn = lir_new_method();
  Repr flag = { .kind = RK_SCALAR, .as_ty = TY_BOOL }, real = { .kind = RK_SCALAR, .as_ty = TY_FLOAT };
  Repr word = { .kind = RK_SCALAR, .as_ty = TY_INT }, may_be_nil = { .kind = RK_OPT, .as_ty = TY_INT, .may_nil = 1 };
  Repr symbol = { .kind = RK_SCALAR, .as_ty = TY_SYMBOL }, boxed = { .kind = RK_BOXED, .as_ty = TY_POLY };
  Repr big = { .kind = RK_PTR, .as_ty = TY_INT, .big = 1 }, array = { .kind = RK_PTR, .as_ty = TY_INT_ARRAY };
  Repr error = lir_object_repr(1), captured = word;
  error.exc = 1;
  captured.cell = RC_HEAP;
  lir_expect_type(t, "an Integer", lir_type(fn, word, "sp_int"), LIR_INT);
  lir_expect_type(t, "a Float", lir_type(fn, real, "sp_float"), LIR_FLOAT);
  lir_expect_type(t, "true or false", lir_type(fn, flag, "sp_bool"), LIR_BOOL);
  lir_expect_type(t, "an object of a class seen before", lir_type(fn, lir_object_repr(0), "sp_Node *"), POINTER);
  lir_expect_type(t, "a String's handle", lir_type(fn, lir_string_repr(1), "sp_String *"), STRING);
  lir_expect_type(t, "an object of another class", lir_type(fn, lir_object_repr(1), "sp_Leaf *"), STRING + 1);
  lir_expect_type(t, "a String's bytes", lir_type(fn, lir_string_repr(0), "const char *"), LIR_NO_TYPE);
  lir_expect_type(t, "an Integer that may be nil", lir_type(fn, may_be_nil, "sp_oint"), LIR_NO_TYPE);
  lir_expect_type(t, "an Integer past the word", lir_type(fn, big, "sp_Bigint *"), LIR_NO_TYPE);
  lir_expect_type(t, "an Integer a proc shares", lir_type(fn, captured, "sp_int"), LIR_NO_TYPE);
  lir_expect_type(t, "a Symbol", lir_type(fn, symbol, "sp_sym"), LIR_NO_TYPE);
  lir_expect_type(t, "a boxed value", lir_type(fn, boxed, "sp_RbVal"), LIR_NO_TYPE);
  lir_expect_type(t, "an Array", lir_type(fn, array, "sp_IntArray *"), LIR_NO_TYPE);
  lir_expect_type(t, "an exception", lir_type(fn, error, "sp_MyError *"), LIR_NO_TYPE);
  lir_func_free(fn);
}

/* ---- the full check ---- */
static const char *lir_break_method(LirFunc *fn, int which) {
  LirBlock *bb = fn->blocks;
  switch (which) {
    case 0: bb[2].term.other.target = 4; return "a block is never reached";
    case 1: bb[5].nsteps = 0; return "a value is read that nothing defines";
    /* (later in its own block; in one branch and read in the other; in a
       loop and read after it; by the block's end; by an edge) */
    case 2: lir_change_operand(fn, 4, 0, 0, V_PRODUCT); return "a value is read where it may not have been computed";
    case 3: bb[5].term.value = V_MADE; return "a value is read where it may not have been computed";
    case 4: lir_change_operand(fn, 4, 0, 0, V_NEXT); return "a value is read where it may not have been computed";
    case 5: bb[1].term.value = V_NOTNIL; return "a value is read where it may not have been computed";
    case 6: fn->operands[bb[0].term.edge.first] = V_NEXT; return "a value is read where it may not have been computed";
    case 7: fn->value_types[V_NIL] = LIR_INT; return "a nil has a type that holds none";
    case 8: fn->value_types[V_TEXT] = POINTER; return "a String literal has another type";
    case 9: fn->value_types[V_ONE] = LIR_FLOAT; return "a step's value has another type than its kind gives";
    case 10: fn->value_types[V_HALF] = LIR_INT; return "a step's value has another type than its kind gives";
    case 11: fn->value_types[V_N] = LIR_FLOAT; return "a step's value has another type than its kind gives";
    case 12: fn->value_types[V_NEXT] = LIR_BOOL; return "a step's value has another type than its kind gives";
    case 13: fn->value_types[V_LESS] = LIR_INT; return "a step's value has another type than its kind gives";
    case 14: fn->value_types[V_NOTNIL] = LIR_INT; return "a step's value has another type than its kind gives";
    case 15: fn->value_types[V_REAL] = LIR_INT; return "a step's value has another type than its kind gives";
    case 16: fn->value_types[V_ISNIL] = LIR_INT; return "a step's value has another type than its kind gives";
    case 17: fn->locals[2].type = LIR_INT; return "a store's value has another type than its local";
    case 18: lir_change_operand(fn, 2, 2, 1, V_KEPT); return "an operator's operands have different types";
    case 19: lir_change_operand(fn, 1, 1, 0, V_KEPT); lir_change_operand(fn, 1, 1, 1, V_KEPT);
      return "an operator does not take its operands' type";
    case 20: bb[2].steps[4].u.unop = LIR_NEG; return "an operator does not take its operands' type";
    case 21: lir_change_operand(fn, 2, 4, 0, V_NEXT); return "an operator does not take its operands' type";
    case 22: lir_change_operand(fn, 4, 0, 0, V_KEPT); return "a conversion to Float is given no Integer";
    case 23: lir_change_operand(fn, 2, 3, 0, V_I); return "a nil test is given a type that holds none";
    case 24: lir_change_operand(fn, 3, 1, 1, V_KEPT); return "a call passes an argument of another type than its parameter";
    case 25: fn->callees[0].ret = STRING; return "a call's value has another type than its function returns";
    case 26: bb[1].term.value = V_N; return "a branch's condition is not true or false";
    case 27: fn->ret = LIR_VOID; return "a method without a value returns one";
    case 28: fn->ret = STRING; return "a method returns a value of another type than its own";
    case 29: bb[5].term.kind = LIR_RETURN_VOID; return "a method with a value returns none";
    case 30: fn->operands[bb[3].term.edge.first] = V_MADE; return "an edge passes an argument of another type than its parameter";
    default: return NULL;
  }
}
static void lir_test_verify(LirTally *t) {
  LirFunc *fn = lir_whole_method();
  lir_expect(t, "a method with every kind of step, in full", lir_verify(fn), NULL);
  lir_func_free(fn);
  const char *want = "";
  for (int which = 0; want; which++) {
    fn = lir_whole_method();
    want = lir_break_method(fn, which);
    if (want) lir_expect(t, "a change to the method", lir_verify(fn), want);
    lir_func_free(fn);
  }
  /* equality is the one operator true and false have */
  for (int op = LIR_ADD; op < LIR_NBINOPS; op++) {
    fn = lir_func_new("flags");
    lir_block(fn, NULL, 0);
    int flag = lir_const_bool(fn, 0, 1, -1);
    lir_binop(fn, 0, (LirBinop)op, flag, flag, -1);
    lir_return_void(fn, 0, -1);
    lir_expect(t, lir_binop_info((LirBinop)op)->name, lir_verify(fn),
               op == LIR_EQ || op == LIR_NE ? NULL : "an operator does not take its operands' type");
    lir_func_free(fn);
  }
}
/* A loop entered in its middle as well: neither of its blocks rules over
   the other, and what is computed ahead of both may be read in both. */
static void lir_test_two_entries(LirTally *t) {
  for (int broken = 0; broken < 2; broken++) {
    LirFunc *fn = lir_func_new("two_entries");
    for (int b = 0; b < 4; b++) lir_block(fn, NULL, 0);
    int flag = lir_const_bool(fn, 0, 1, -1);
    lir_branch(fn, 0, flag, 1, 2, -1);
    int inside = lir_unop(fn, 1, LIR_NOT, flag, -1);
    lir_jump(fn, 1, 2, NULL, 0);
    lir_branch(fn, 2, broken ? inside : flag, 1, 3, -1);
    lir_return_void(fn, 3, -1);
    lir_expect(t, "a loop with two entries", lir_verify(fn), broken ? "a value is read where it may not have been computed" : NULL);
    lir_func_free(fn);
  }
}

/* ---- simplification ---- */
static void lir_expect_dump(LirTally *t, const char *what, const LirFunc *fn, const LirPlan *plan, const char *want) {
  Buf got = { NULL, 0, 0 };
  lir_dump(fn, plan, &got);
  lir_expect(t, what, got.p, want);
  free(got.p);
}
/* A branch whose two sides reach a join with a value each, the first of
   them through two blocks that only lead on, and a block nothing reaches. */
static void lir_test_threading(LirTally *t) {
  LirFunc *fn = lir_func_new("join");
  lir_set_ret_type(fn, LIR_INT);
  int flag = lir_local(fn, LIR_BOOL, "lv_flag", 1);
  for (int b = 0; b < 5; b++) lir_block(fn, NULL, 0);
  int join = lir_block(fn, (int[]){ LIR_INT }, 1), out = lir_block(fn, (int[]){ LIR_INT }, 1);
  int one = lir_const_int(fn, 0, 1, -1), two = lir_const_int(fn, 0, 2, -1);
  lir_branch(fn, 0, lir_load(fn, 0, flag, -1), 1, 2, -1);
  lir_jump(fn, 1, 3, NULL, 0);
  lir_jump(fn, 2, join, &two, 1);
  lir_jump(fn, 3, join, &one, 1);
  lir_return(fn, 4, one, -1);
  int joined = lir_block_param(fn, join, 0);
  int sum = lir_binop(fn, join, LIR_ADD, joined, joined, -1);
  lir_jump(fn, join, out, &sum, 1);
  lir_return(fn, out, lir_block_param(fn, out, 0), -1);
  lir_simplify(fn);
  lir_expect(t, "a join simplified", lir_verify(fn), NULL);
  lir_expect_dump(t, "a join simplified", fn, NULL,
    "join: sp_int\n"
    "  param lv_flag: sp_bool\n"
    "  b0:\n"
    "    v2: sp_int = int 1\n"
    "    v3: sp_int = int 2\n"
    "    v4: sp_bool = load lv_flag\n"
    "    branch v4 b1 with v2 else b1 with v3\n"
    "  b1:\n"
    "    v0: sp_int = param\n"
    "    v5: sp_int = binop add v0, v0\n"
    "    return v5\n");
  lir_func_free(fn);
}
/* A value handed from join to join and then returned is returned where it is made. */
static void lir_test_nested_joins(LirTally *t) {
  LirFunc *fn = lir_func_new("nested");
  lir_set_ret_type(fn, LIR_INT);
  int flag = lir_local(fn, LIR_BOOL, "lv_flag", 1);
  for (int b = 0; b < 3; b++) lir_block(fn, NULL, 0);
  int inner = lir_block(fn, (int[]){ LIR_INT }, 1), outer = lir_block(fn, (int[]){ LIR_INT }, 1);
  int one = lir_const_int(fn, 0, 1, -1), two = lir_const_int(fn, 0, 2, -1);
  lir_branch(fn, 0, lir_load(fn, 0, flag, -1), 1, 2, -1);
  lir_poll(fn, 1, "sp_poll()", -1);
  lir_jump(fn, 1, inner, &one, 1);
  lir_poll(fn, 2, "sp_poll()", -1);
  lir_jump(fn, 2, inner, &two, 1);
  int joined = lir_block_param(fn, inner, 0);
  lir_jump(fn, inner, outer, &joined, 1);
  lir_return(fn, outer, lir_block_param(fn, outer, 0), -1);
  lir_simplify(fn);
  lir_expect(t, "nested joins", lir_verify(fn), NULL);
  lir_expect_dump(t, "nested joins", fn, NULL,
    "nested: sp_int\n"
    "  param lv_flag: sp_bool\n"
    "  b0:\n"
    "    v2: sp_int = int 1\n"
    "    v3: sp_int = int 2\n"
    "    v4: sp_bool = load lv_flag\n"
    "    branch v4 b1 else b2\n"
    "  b1:\n"
    "    poll collects\n"
    "    return v2\n"
    "  b2:\n"
    "    poll collects\n"
    "    return v3\n");
  lir_func_free(fn);
}
/* An endless loop with nothing in it keeps one block to go round in. */
static void lir_test_empty_ring(LirTally *t) {
  LirFunc *fn = lir_func_new("ring");
  for (int b = 0; b < 4; b++) lir_block(fn, NULL, 0);
  for (int b = 0; b < 4; b++) lir_jump(fn, b, b == 3 ? 1 : b + 1, NULL, 0);
  lir_simplify(fn);
  lir_expect(t, "an empty endless loop", lir_verify(fn), NULL);
  lir_expect_dump(t, "an empty endless loop", fn, NULL, "ring: void\n  b0:\n    jump b1\n  b1:\n    jump b1\n");
  lir_func_free(fn);
}
/* A loop's body is put before what follows the loop, however they were built. */
static void lir_test_order(LirTally *t) {
  LirFunc *fn = lir_func_new("order");
  for (int b = 0; b < 4; b++) lir_block(fn, NULL, 0);
  int flag = lir_const_bool(fn, 0, 1, -1);
  lir_jump(fn, 0, 1, NULL, 0);
  lir_branch(fn, 1, flag, 3, 2, -1);
  lir_poll(fn, 2, "sp_after()", -1);
  lir_return_void(fn, 2, -1);
  lir_poll(fn, 3, "sp_poll()", -1);
  lir_jump(fn, 3, 1, NULL, 0);
  lir_simplify(fn);
  lir_expect(t, "a loop put in order", lir_verify(fn), NULL);
  lir_expect_dump(t, "a loop put in order", fn, NULL,
    "order: void\n"
    "  b0:\n"
    "    v0: sp_bool = bool true\n"
    "    jump b1\n"
    "  b1:\n"
    "    branch v0 b2 else b3\n"
    "  b2:\n"
    "    poll collects\n"
    "    jump b1\n"
    "  b3:\n"
    "    poll collects\n"
    "    return\n");
  lir_func_free(fn);
}

/* ---- plans ----
     b0  a = make(n)
         x = k, then k = n + 1 as m
         b = make(m), r = pick(a, b)
         x < m ? b1 : b2
     b1  return r
     b2  mark(x < m, m), return a
   lv_k is written between the read of it and that value's reader. */
static LirFunc *lir_pair_method(void) {
  LirFunc *fn = lir_new_method();
  int n = lir_local(fn, LIR_INT, "lv_n", 1), k = lir_local(fn, LIR_INT, "lv_k", 0);
  int make = lir_callee(fn, "sp_make", POINTER, (int[]){ LIR_INT }, 1, 0);
  int pick = lir_callee(fn, "sp_pick", POINTER, (int[]){ POINTER, POINTER }, 2, 0);
  int mark = lir_callee(fn, "sp_mark", LIR_VOID, (int[]){ LIR_BOOL, LIR_INT }, 2, 1);
  for (int b = 0; b < 3; b++) lir_block(fn, NULL, 0);
  int first = lir_load(fn, 0, n, -1), a = lir_call(fn, 0, make, &first, 1, -1);
  int x = lir_load(fn, 0, k, -1), again = lir_load(fn, 0, n, -1);
  int m = lir_binop(fn, 0, LIR_ADD, again, lir_const_int(fn, 0, 1, -1), -1);
  lir_store(fn, 0, k, m, -1);
  int b = lir_call(fn, 0, make, &m, 1, -1), r = lir_call(fn, 0, pick, (int[]){ a, b }, 2, -1);
  int less = lir_binop(fn, 0, LIR_LT, x, m, -1);
  lir_branch(fn, 0, less, 1, 2, -1);
  lir_return(fn, 1, r, -1);
  lir_call(fn, 2, mark, (int[]){ less, m }, 2, -1);
  lir_return(fn, 2, a, -1);
  return fn;
}
enum { P_FIRST, P_A, P_X, P_AGAIN, P_ONE, P_M, P_B, P_R, P_LESS };

static LirPlan *lir_expect_plan(LirTally *t, const char *what, const LirFunc *fn, const char *want) {
  lir_expect(t, what, lir_verify(fn), NULL);
  LirPlan *plan = lir_plan(fn);
  lir_expect(t, what, lir_check_plan(fn, plan), NULL);
  lir_expect_dump(t, what, fn, plan, want);
  return plan;
}
/* What a call that may collect is handed is in the frame, and so is what is
   read after a collection; what is only made and returned is not. v2 is read
   after the store that follows it, so it is kept apart from lv_k. */
static void lir_test_plans(LirTally *t) {
  LirFunc *fn = lir_pair_method();
  lir_plan_free(lir_expect_plan(t, "the plan of a pair", fn,
    "walk: sp_Node *\n"
    "  param lv_n: sp_int\n"
    "  local lv_k: sp_int\n"
    "  frame: _lt0 _lt3\n"
    "  b0:\n"
    "    v0: sp_int = load lv_n inline\n"
    "    v1: sp_Node * = call sp_make v0 in _lt0 collects\n"
    "    v2: sp_int = load lv_k in _lt1\n"
    "    v3: sp_int = load lv_n inline\n"
    "    v4: sp_int = int 1 inline\n"
    "    v5: sp_int = binop add v3, v4 in _lt2\n"
    "    store lv_k v5\n"
    "    v6: sp_Node * = call sp_make v5 in _lt3 collects\n"
    "    v7: sp_Node * = call sp_pick v1, v6 in _lt4 collects\n"
    "    v8: sp_bool = binop lt v2, v5 in _lt5\n"
    "    branch v8 b1 else b2\n"
    "  b1:\n"
    "    return v7\n"
    "  b2:\n"
    "    call sp_mark v8, v5\n"
    "    return v1\n"));
  lir_func_free(fn);
  fn = lir_whole_method();
  lir_plan_free(lir_expect_plan(t, "the plan of a loop", fn,
    "walk: sp_Node *\n"
    "  param lv_n: sp_int\n"
    "  param lv_node: sp_Node *\n"
    "  local lv_half: sp_float\n"
    "  frame: _lt2\n"
    "  b0:\n"
    "    v2: sp_int = int 0 inline\n"
    "    v3: sp_Node * = load lv_node in _lt0\n"
    "    jump b1 with v2, v3\n"
    "  b1:\n"
    "    v0: sp_int = param in _lt1\n"
    "    v1: sp_Node * = param in _lt2\n"
    "    v4: sp_int = load lv_n inline\n"
    "    v5: sp_bool = binop lt v0, v4 inline\n"
    "    branch v5 b2 else b4\n"
    "  b2:\n"
    "    poll collects\n"
    "    v6: sp_int = int 1 inline\n"
    "    v7: sp_int = binop add v0, v6 in _lt3\n"
    "    v8: sp_bool = is_nil v1 inline\n"
    "    v9: sp_bool = unop not v8 inline\n"
    "    branch v9 b3 else b5\n"
    "  b3:\n"
    "    v10: sp_String * = str \"a\\x0a\\x22\" inline\n"
    "    v11: sp_Node * = call sp_make v1, v10 in _lt0 collects\n"
    "    call sp_note v11\n"
    "    jump b1 with v7, v11\n"
    "  b4:\n"
    "    v12: sp_float = int_to_float v0 inline\n"
    "    v13: sp_float = float 0.5 inline\n"
    "    v14: sp_float = binop mul v12, v13 inline\n"
    "    store lv_half v14\n"
    "    return v1\n"
    "  b5:\n"
    "    v15: sp_Node * = nil inline\n"
    "    return v15\n"));
  lir_func_free(fn);
}
/* A parameter read after a loop has to be in the frame if the loop collects. */
static void lir_test_loop_root(LirTally *t) {
  for (int polls = 0; polls < 2; polls++) {
    LirFunc *fn = lir_new_method();
    int node = lir_local(fn, POINTER, "lv_node", 1), flag = lir_local(fn, LIR_BOOL, "lv_flag", 1);
    int spin = lir_callee(fn, "sp_spin", LIR_VOID, NULL, 0, 1);
    for (int b = 0; b < 4; b++) lir_block(fn, NULL, 0);
    lir_jump(fn, 0, 1, NULL, 0);
    lir_branch(fn, 1, lir_load(fn, 1, flag, -1), 2, 3, -1);
    if (polls) lir_poll(fn, 2, "sp_poll()", -1);
    else lir_call(fn, 2, spin, NULL, 0, -1);
    lir_jump(fn, 2, 1, NULL, 0);
    lir_return(fn, 3, lir_load(fn, 3, node, -1), -1);
    Buf want = { NULL, 0, 0 };
    buf_printf(&want,
      "walk: sp_Node *\n"
      "  param lv_node: sp_Node *\n"
      "  param lv_flag: sp_bool\n"
      "%s"
      "  b0:\n"
      "    jump b1\n"
      "  b1:\n"
      "    v0: sp_bool = load lv_flag inline\n"
      "    branch v0 b2 else b3\n"
      "  b2:\n"
      "    %s\n"
      "    jump b1\n"
      "  b3:\n"
      "    v1: sp_Node * = load lv_node inline\n"
      "    return v1\n", polls ? "  frame: lv_node\n" : "", polls ? "poll collects" : "call sp_spin");
    LirPlan *plan = lir_expect_plan(t, "a parameter read after a loop", fn, want.p);
    plan->nframe = 0;
    lir_expect(t, "a parameter read after a loop, without a frame", lir_check_plan(fn, plan),
               polls ? "a pointer is read after a collection it was not in the frame for" : NULL);
    free(want.p);
    lir_plan_free(plan);
    lir_func_free(fn);
  }
}
/* A frame that only one arm needs is set up there, ahead of a loop in it:
     b0  flag ? b1 : b4
     b1  jump b2
     b2  flag ? b3 : b4
     b3  a = make(1), b = make(1), r = pick(a, b), jump b2
     b4  return node
   With `early`, a pointer is kept over a collection in b0 as well. */
static void lir_test_cold_frame(LirTally *t) {
  for (int early = 0; early < 2; early++) {
    LirFunc *fn = lir_new_method();
    int node = lir_local(fn, POINTER, "lv_node", 1), flag = lir_local(fn, LIR_BOOL, "lv_flag", 1);
    int make = lir_callee(fn, "sp_make", POINTER, (int[]){ LIR_INT }, 1, 0);
    int pick = lir_callee(fn, "sp_pick", POINTER, (int[]){ POINTER, POINTER }, 2, 0);
    for (int b = 0; b < 5; b++) lir_block(fn, NULL, 0);
    if (early) lir_poll(fn, 0, "sp_poll()", -1);
    lir_branch(fn, 0, lir_load(fn, 0, flag, -1), 1, 4, -1);
    lir_jump(fn, 1, 2, NULL, 0);
    lir_branch(fn, 2, lir_load(fn, 2, flag, -1), 3, 4, -1);
    int one = lir_const_int(fn, 3, 1, -1);
    int a = lir_call(fn, 3, make, &one, 1, -1), b = lir_call(fn, 3, make, &one, 1, -1);
    lir_call(fn, 3, pick, (int[]){ a, b }, 2, -1);
    lir_jump(fn, 3, 2, NULL, 0);
    if (early) lir_return(fn, 4, lir_load(fn, 4, node, -1), -1);
    else lir_return(fn, 4, lir_const_nil(fn, 4, POINTER, -1), -1);
    lir_expect(t, "a frame in an arm", lir_verify(fn), NULL);
    LirPlan *plan = lir_plan(fn);
    lir_expect(t, "a frame in an arm", lir_check_plan(fn, plan), NULL);
    lir_expect(t, "where the frame is set up", plan->frame_block == (early ? 0 : 1) ? "there" : "elsewhere", "there");
    plan->frame_block = 3;
    lir_expect(t, "a frame set up in a loop", lir_check_plan(fn, plan), "the frame is set up in a loop");
    plan->frame_block = 4;
    lir_expect(t, "a frame set up too late", lir_check_plan(fn, plan), "a C local the frame names is written before it is set up");
    plan->frame_block = 5;
    lir_expect(t, "a frame set up nowhere", lir_check_plan(fn, plan), "the frame is set up in a block that does not exist");
    if (early) {
      plan->frame_block = 1;
      lir_expect(t, "a frame an arm goes round", lir_check_plan(fn, plan), "the frame names a parameter after a collection");
    }
    lir_plan_free(plan);
    lir_func_free(fn);
  }
}
/* A collection ahead of a frame empties nothing the frame's block, or one
   after it, writes, though a collection follows the write:
     b0  make(1), flag ? b1 : b3
     b1  the write of `kept`, make(1), flag ? b2 : b3
     b2  return kept
     b3  return nil
   `kept` is a step's value, a parameter of a block b1 jumps to, or a local
   read before it is written, which the frame has cleared. */
static void lir_test_late_frame(LirTally *t) {
  static const char *const forms[] = { "a step's value after a late frame", "a parameter after a late frame", "a local a late frame clears" };
  for (int form = 0; form < 3; form++) {
    LirFunc *fn = lir_new_method();
    int flag = lir_local(fn, LIR_BOOL, "lv_flag", 1), loc = lir_local(fn, POINTER, "lv_loc", 0);
    int make = lir_callee(fn, "sp_make", POINTER, (int[]){ LIR_INT }, 1, 0);
    for (int b = 0; b < 4; b++) lir_block(fn, NULL, 0);
    int one = lir_const_int(fn, 0, 1, -1);
    lir_call(fn, 0, make, &one, 1, -1);
    lir_branch(fn, 0, lir_load(fn, 0, flag, -1), 1, 3, -1);
    int at = 1, kept = -1;
    one = lir_const_int(fn, 1, 1, -1);
    if (form == 2) kept = lir_load(fn, 1, loc, -1);
    else kept = lir_call(fn, 1, make, &one, 1, -1);
    if (form == 1) {
      int type = POINTER;
      at = lir_block(fn, &type, 1);
      lir_jump(fn, 1, at, &kept, 1);
      kept = fn->blocks[at].first_param;
      one = lir_const_int(fn, at, 1, -1);
    }
    int again = lir_call(fn, at, make, &one, 1, -1);
    if (form == 2) lir_store(fn, at, loc, again, -1);
    lir_branch(fn, at, lir_load(fn, at, flag, -1), 2, 3, -1);
    lir_return(fn, 2, kept, -1);
    lir_return(fn, 3, lir_const_nil(fn, 3, POINTER, -1), -1);
    lir_expect(t, forms[form], lir_verify(fn), NULL);
    LirPlan *plan = lir_plan(fn);
    lir_expect(t, forms[form], lir_check_plan(fn, plan), NULL);
    lir_expect(t, forms[form], plan->nframe && plan->frame_block == 1 ? "late" : "not late", "late");
    lir_plan_free(plan);
    lir_func_free(fn);
  }
}
/* A local the frame clears is not read ahead of it. */
static void lir_test_read_before_frame(LirTally *t) {
  LirFunc *fn = lir_new_method();
  int loc = lir_local(fn, POINTER, "lv_loc", 0);
  int make = lir_callee(fn, "sp_make", POINTER, (int[]){ LIR_INT }, 1, 0);
  for (int b = 0; b < 3; b++) lir_block(fn, NULL, 0);
  lir_branch(fn, 0, lir_is_nil(fn, 0, lir_load(fn, 0, loc, -1), -1), 1, 2, -1);
  int one = lir_const_int(fn, 1, 1, -1);
  lir_store(fn, 1, loc, lir_call(fn, 1, make, &one, 1, -1), -1);
  lir_call(fn, 1, make, &one, 1, -1);
  lir_return(fn, 1, lir_load(fn, 1, loc, -1), -1);
  lir_return(fn, 2, lir_const_nil(fn, 2, POINTER, -1), -1);
  lir_expect(t, "a read ahead of the frame", lir_verify(fn), NULL);
  LirPlan *plan = lir_plan(fn);
  lir_expect(t, "a read ahead of the frame", lir_check_plan(fn, plan), NULL);
  plan->frame_block = 1;
  lir_expect(t, "a frame set up after a read", lir_check_plan(fn, plan), "a C local the frame clears is read before it is set up");
  lir_plan_free(plan);
  lir_func_free(fn);
}
/* An expression is cut where it would nest too deep. */
static void lir_test_nesting(LirTally *t) {
  LirFunc *fn = lir_func_new("deep");
  lir_set_ret_type(fn, LIR_BOOL);
  int flag = lir_local(fn, LIR_BOOL, "lv_flag", 1), held = -1, nheld = 0;
  lir_block(fn, NULL, 0);
  int v = lir_load(fn, 0, flag, -1);
  for (int i = 0; i < LIR_MAX_NESTING + 8; i++) v = lir_unop(fn, 0, LIR_NOT, v, -1);
  lir_return(fn, 0, v, -1);
  LirPlan *plan = lir_plan(fn);
  lir_expect(t, "a deep expression", lir_check_plan(fn, plan), NULL);
  for (int i = 0; i < fn->nvalues; i++) if (plan->place[i] == LIR_HELD) { held = i; nheld++; }
  lir_expect(t, "a deep expression is cut once", nheld == 1 ? "once" : "not once", "once");
  if (held >= 0) plan->place[held] = LIR_INLINE;
  lir_expect(t, "a deep expression left whole", lir_check_plan(fn, plan), "an expression is nested too deep");
  lir_plan_free(plan);
  lir_func_free(fn);
}

static const char *lir_break_loop_plan(LirPlan *plan, int which) {
  switch (which) {
    case 1: plan->frame[0] = 99; return "the frame names a C local that does not exist";
    case 2: plan->frame[0] = 0; return "the frame names a C local that holds no pointer";
    case 3: plan->nframe = 0; return "a pointer is read after a collection it was not in the frame for";
    case 4: plan->place[V_MADE] = LIR_INLINE; return "a step with an effect is moved into its reader";
    case 5: plan->place[V_KEPT] = LIR_INLINE; return "a block's parameter has no place of its own";
    case 6: plan->home[V_KEPT] = plan->home[V_NODE]; return "a block's parameter shares its C local";
    case 7: plan->home[V_MADE] = -1; return "a kept value has no C local";
    case 8: plan->home[V_MADE] = plan->home[V_NEXT]; return "a C local has another type than a value it holds";
    case 9: plan->place[V_NEXT] = LIR_UNREAD; return "a value is read that is kept nowhere";
    case 0: plan->place[V_NODE] = LIR_INLINE; return "an edge's argument is computed while parameters are written";
    default: return NULL;
  }
}
static const char *lir_break_pair_plan(LirFunc *fn, LirPlan *plan, int which) {
  switch (which) {
    case 0: plan->frame[1] = plan->frame[0]; return "the frame names a C local twice";
    case 1: plan->nframe = 1; return "a pointer handed to a call that may collect is not in the frame";
    case 2: plan->frame[0] = plan->frame[1]; plan->nframe = 1; return "a pointer is read after a collection it was not in the frame for";
    case 3: plan->home[P_B] = plan->home[P_A]; return "a C local is written again before its value is read";
    case 4: plan->home[P_R] = plan->home[P_A]; return "a value read in another block shares its C local";
    case 5: plan->place[P_X] = LIR_INLINE; return "a local is read after a store its step came before";
    case 6: plan->place[P_LESS] = LIR_INLINE; return "a value is computed in another block than its step's";
    case 7: lir_change_operand(fn, 0, 5, 1, P_AGAIN); return "a value is computed twice";
    default: return NULL;
  }
}
static void lir_test_broken_plans(LirTally *t) {
  for (int pair = 0; pair < 2; pair++) {
    const char *want = "";
    for (int which = 0; want; which++) {
      LirFunc *fn = pair ? lir_pair_method() : lir_whole_method();
      LirPlan *plan = lir_plan(fn);
      want = pair ? lir_break_pair_plan(fn, plan, which) : lir_break_loop_plan(plan, which);
      if (want) lir_expect(t, "a change to a plan", lir_check_plan(fn, plan), want);
      lir_plan_free(plan);
      lir_func_free(fn);
    }
  }
}

/* ---- the C ---- */
static void lir_set_texts(LirFunc *fn) {
  for (int b = 0; b < fn->nblocks; b++)
    for (int i = 0; i < fn->blocks[b].nsteps; i++)
      if (fn->blocks[b].steps[i].op == LIR_CONST_STR) lir_set_text(fn, &fn->blocks[b].steps[i], "(&_lit)");
}
static void lir_note_line(void *context, int node, Buf *out) {
  buf_printf(out, "%s%d\n", (const char *)context, node);
}
static void lir_expect_c(LirTally *t, const char *what, LirFunc *fn, LirLineFn *line, const char *want) {
  lir_expect(t, what, lir_verify(fn), NULL);
  LirPlan *plan = lir_plan(fn);
  lir_expect(t, what, lir_check_plan(fn, plan), NULL);
  Buf got = { NULL, 0, 0 };
  lir_expect(t, what, lir_print(fn, plan, line, "#", &got), NULL);
  lir_expect(t, what, got.p, want);
  free(got.p);
  lir_plan_free(plan);
}
static void lir_test_print(LirTally *t) {
  LirFunc *fn = lir_whole_method();
  LirPlan *plan = lir_plan(fn);
  Buf got = { NULL, 0, 0 };
  lir_expect(t, "a literal without a text", lir_print(fn, plan, NULL, NULL, &got), "a String literal has no text");
  free(got.p);
  lir_plan_free(plan);
  lir_set_texts(fn);
  lir_expect_c(t, "the C of a loop", fn, lir_note_line,
    " {\n"
    "    SP_GC_SAVE();\n"
    "    struct { sp_gc_frame_hdr h; void **p[1]; } _gcf;\n"
    "    sp_float lv_half = 0.0;\n"
    "    sp_Node * _lt0 = NULL;\n"
    "    sp_int _lt1 = 0;\n"
    "    sp_Node * _lt2;\n"
    "    sp_int _lt3 = 0;\n"
    "    _gcf.h = (sp_gc_frame_hdr){0, 1};\n"
    "    _lt2 = NULL;\n"
    "    _gcf.p[0] = SP_GC_ENTRY_PTR(_lt2);\n"
    "    SP_GC_ROOT_FRAME(_gcf);\n"
    "#1\n"
    "    _lt0 = lv_node;\n"
    "    _lt2 = _lt0;\n"
    "    _lt1 = 0LL;\n"
    "  _lb1:;\n"
    "#2\n"
    "    if (!((_lt1 < lv_n))) goto _lb4;\n"
    "#2\n"
    "    sp_poll();\n"
    "#3\n"
    "    _lt3 = sp_int_add(_lt1, 1LL);\n"
    "#4\n"
    "    if (!((!(_lt2 == NULL)))) goto _lb5;\n"
    "#5\n"
    "    _lt0 = sp_make(_lt2, (&_lit));\n"
    "#6\n"
    "    sp_note(_lt0);\n"
    "    _lt2 = _lt0;\n"
    "    _lt1 = _lt3;\n"
    "    goto _lb1;\n"
    "  _lb4:;\n"
    "#7\n"
    "    lv_half = (((sp_float)_lt1) * SP_FLT(0.5));\n"
    "#8\n"
    "    return _lt2;\n"
    "  _lb5:;\n"
    "#9\n"
    "    return NULL;\n"
    "}\n");
  lir_func_free(fn);
}
/* Two parameters that change places at each pass, and a third that takes
   the first one's old value: a ring, with a read from outside it. */
static void lir_test_swap(LirTally *t) {
  LirFunc *fn = lir_func_new("swap");
  lir_set_ret_type(fn, LIR_INT);
  int again = lir_callee(fn, "sp_again", LIR_BOOL, (int[]){ LIR_INT }, 1, 1);
  lir_block(fn, NULL, 0);
  lir_block(fn, (int[]){ LIR_INT, LIR_INT, LIR_INT, LIR_INT }, 4);
  lir_block(fn, NULL, 0);
  lir_block(fn, NULL, 0);
  int one = lir_const_int(fn, 0, 1, -1), two = lir_const_int(fn, 0, 2, -1);
  int a = lir_block_param(fn, 1, 0), b = lir_block_param(fn, 1, 1), c = lir_block_param(fn, 1, 2), d = lir_block_param(fn, 1, 3);
  lir_jump(fn, 0, 1, (int[]){ one, two, one, two }, 4);
  lir_branch(fn, 1, lir_call(fn, 1, again, &c, 1, -1), 2, 3, -1);
  lir_jump(fn, 2, 1, (int[]){ b, a, a, d }, 4);
  lir_return(fn, 3, lir_binop(fn, 3, LIR_SUB, a, d, -1), -1);
  lir_simplify(fn);
  lir_expect_c(t, "two parameters swapped", fn, NULL,
    " {\n"
    "    sp_int _lt0 = 0;\n"
    "    sp_int _lt1 = 0;\n"
    "    sp_int _lt2 = 0;\n"
    "    sp_int _lt3 = 0;\n"
    "    sp_bool _lt4 = false;\n"
    "    sp_int _lt5 = 0;\n"
    "    _lt0 = 1LL;\n"
    "    _lt1 = 2LL;\n"
    "    _lt2 = 1LL;\n"
    "    _lt3 = 2LL;\n"
    "  _lb1:;\n"
    "    _lt4 = sp_again(_lt2);\n"
    "    if (_lt4) {\n"
    "    _lt2 = _lt0;\n"
    "    { sp_int _lc = _lt0;\n"
    "    _lt0 = _lt1;\n"
    "    _lt1 = _lc; }\n"
    "    goto _lb1;\n"
    "    }\n"
    "    _lt5 = sp_int_sub(_lt0, _lt3);\n"
    "    return _lt5;\n"
    "}\n");
  lir_func_free(fn);
}
/* How each operator and constant is spelled. */
static void lir_test_spelling(LirTally *t) {
  LirFunc *fn = lir_func_new("spelling");
  int i = lir_local(fn, LIR_INT, "lv_i", 1), f = lir_local(fn, LIR_FLOAT, "lv_f", 1), b = lir_local(fn, LIR_BOOL, "lv_b", 1);
  static const long long ints[] = { -5, LLONG_MAX, LLONG_MIN };
  static const double floats[] = { 0.0, -0.0, 0.1, 1e100, -3.0, INFINITY, -INFINITY, NAN };
  lir_block(fn, NULL, 0);
  for (int k = 0; k < 3; k++) lir_store(fn, 0, i, lir_const_int(fn, 0, ints[k], -1), -1);
  for (int k = 0; k < 8; k++) lir_store(fn, 0, f, lir_const_float(fn, 0, floats[k], -1), -1);
  for (int op = LIR_ADD; op <= LIR_MOD; op++) {
    lir_store(fn, 0, i, lir_binop(fn, 0, (LirBinop)op, lir_load(fn, 0, i, -1), lir_const_int(fn, 0, 3, -1), -1), -1);
    lir_store(fn, 0, f, lir_binop(fn, 0, (LirBinop)op, lir_load(fn, 0, f, -1), lir_const_float(fn, 0, 3, -1), -1), -1);
  }
  int x = lir_load(fn, 0, i, -1);
  int divided = lir_binop(fn, 0, LIR_DIV, x, lir_load(fn, 0, i, -1), -1);
  lir_set_text(fn, &fn->blocks[0].steps[fn->blocks[0].nsteps - 1], "&_site");
  lir_store(fn, 0, i, lir_unop(fn, 0, LIR_NEG, divided, -1), -1);
  lir_store(fn, 0, f, lir_unop(fn, 0, LIR_NEG, lir_load(fn, 0, f, -1), -1), -1);
  for (int op = LIR_EQ; op <= LIR_GE; op++)
    lir_store(fn, 0, b, lir_binop(fn, 0, (LirBinop)op, lir_load(fn, 0, i, -1), lir_const_int(fn, 0, 0, -1), -1), -1);
  lir_store(fn, 0, b, lir_binop(fn, 0, LIR_NE, lir_load(fn, 0, b, -1), lir_const_bool(fn, 0, 0, -1), -1), -1);
  lir_return_void(fn, 0, -1);
  lir_expect_c(t, "how operators and constants are spelled", fn, NULL,
    " {\n"
    "    sp_int _lt0 = 0;\n"
    "    sp_float _lt1 = 0.0;\n"
    "    lv_i = (-5LL);\n"
    "    lv_i = 9223372036854775807LL;\n"
    "    lv_i = (-9223372036854775807LL - 1);\n"
    "    lv_f = SP_FLT(0.0);\n"
    "    lv_f = (-SP_FLT(0.0));\n"
    "    lv_f = SP_FLT(0.1);\n"
    "    lv_f = SP_FLT(1e+100);\n"
    "    lv_f = (-SP_FLT(3.0));\n"
    "    lv_f = ((double)INFINITY);\n"
    "    lv_f = (-(double)INFINITY);\n"
    "    lv_f = ((double)NAN);\n"
    "    _lt0 = sp_int_add(lv_i, 3LL);\n"
    "    lv_i = _lt0;\n"
    "    lv_f = (lv_f + SP_FLT(3.0));\n"
    "    _lt0 = sp_int_sub(lv_i, 3LL);\n"
    "    lv_i = _lt0;\n"
    "    lv_f = (lv_f - SP_FLT(3.0));\n"
    "    _lt0 = sp_int_mul(lv_i, 3LL);\n"
    "    lv_i = _lt0;\n"
    "    lv_f = (lv_f * SP_FLT(3.0));\n"
    "    _lt0 = sp_idiv(lv_i, 3LL);\n"
    "    lv_i = _lt0;\n"
    "    lv_f = (lv_f / SP_FLT(3.0));\n"
    "    _lt0 = sp_imod(lv_i, 3LL);\n"
    "    lv_i = _lt0;\n"
    "    _lt1 = sp_fmod(lv_f, SP_FLT(3.0));\n"
    "    lv_f = _lt1;\n"
    "    _lt0 = sp_idiv_at(&_site, lv_i, lv_i);\n"
    "    _lt0 = sp_int_neg(_lt0);\n"
    "    lv_i = _lt0;\n"
    "    lv_f = (-lv_f);\n"
    "    lv_b = (lv_i == 0LL);\n"
    "    lv_b = (lv_i != 0LL);\n"
    "    lv_b = (lv_i < 0LL);\n"
    "    lv_b = (lv_i <= 0LL);\n"
    "    lv_b = (lv_i > 0LL);\n"
    "    lv_b = (lv_i >= 0LL);\n"
    "    lv_b = (lv_b != false);\n"
    "    return;\n"
    "}\n");
  lir_func_free(fn);
}

int lir_self_test(void) {
  LirTally t = { 0, 0 };
  lir_test_structure(&t);
  lir_test_types(&t);
  lir_test_verify(&t);
  lir_test_two_entries(&t);
  lir_test_threading(&t);
  lir_test_nested_joins(&t);
  lir_test_empty_ring(&t);
  lir_test_order(&t);
  lir_test_plans(&t);
  lir_test_loop_root(&t);
  lir_test_cold_frame(&t);
  lir_test_late_frame(&t);
  lir_test_read_before_frame(&t);
  lir_test_nesting(&t);
  lir_test_broken_plans(&t);
  lir_test_print(&t);
  lir_test_swap(&t);
  lir_test_spelling(&t);
  printf("lir: %d checks, %d failed\n", t.nchecks, t.nfailed);
  return t.nfailed;
}
