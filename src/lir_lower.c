/* lir_lower.c -- Strict left-to-right AST -> LIR lowering for eligible methods.
   Reads settled Compiler, NodeTable, Repr, and CallPlan facts (only
   NK_SymbolNode interns via comp_sym_intern_n) and never touches g_pre or
   codegen globals. Bails out cleanly (returning NULL) on any construct
   outside the prototype subset so emit_method falls back to the AST emitter.
   See docs/internals/lir-design.md. */
#include "codegen_internal.h"
#include "codegen_call_arms.h"
#include "builtin_names.h"
#include "call_plan.h"
#include "lir.h"

#define LIR_MAX_LOOPS 32

typedef struct {
  int break_bb;
  int next_bb;
  int break_val;   /* -1 when loop value is discarded */
  TyKind break_ty;
  ReprKind break_rk;
  int break_handle;
} LirLoop;

typedef struct {
  Compiler *c;
  const NodeTable *nt;
  Scope *scope;
  LirFunc *fn;
  int cur_bb;
  int failed;
  LirLoop loops[LIR_MAX_LOOPS];
  int nloops;
} LirBuild;

static int lir_fail(LirBuild *b) {
  b->failed = 1;
  return -1;
}

static int lir_terminated(const LirBuild *b) {
  return b->fn->blocks[b->cur_bb].term.kind != LIR_TERM_NONE;
}

static void lir_set_jmp(LirBuild *b, int target, int node) {
  LirBlock *bb = &b->fn->blocks[b->cur_bb];
  if (bb->term.kind != LIR_TERM_NONE) return;
  bb->term.kind = LIR_TERM_JMP;
  bb->term.target = target;
  bb->term.node = node;
}

static void lir_set_branch(LirBuild *b, int cond, int then_bb, int else_bb, int node) {
  LirBlock *bb = &b->fn->blocks[b->cur_bb];
  if (bb->term.kind != LIR_TERM_NONE) return;
  bb->term.kind = LIR_TERM_BRANCH;
  bb->term.cond = cond;
  bb->term.target = then_bb;
  bb->term.else_target = else_bb;
  bb->term.node = node;
}

static void lir_set_ret(LirBuild *b, int val, int node) {
  LirBlock *bb = &b->fn->blocks[b->cur_bb];
  if (bb->term.kind != LIR_TERM_NONE) return;
  if (val < 0) {
    bb->term.kind = LIR_TERM_RET_VOID;
  }
  else {
    bb->term.kind = LIR_TERM_RET;
    bb->term.ret_val = val;
  }
  bb->term.node = node;
}

/* Can this prototype represent values of type `t` and repr kind `rk`? */
static int lir_supported_type(Compiler *c, TyKind t, ReprKind rk) {
  if (rk == RK_VOBJ || comp_ty_value_obj(c, t)) return 0;
  if (rk == RK_BOXED || t == TY_POLY) return 1;
  if (rk == RK_OPT) return t == TY_INT || t == TY_FLOAT;
  switch (t) {
    case TY_INT: case TY_FLOAT: case TY_BOOL: case TY_NIL: case TY_SYMBOL:
    case TY_STRING:
    case TY_INT_ARRAY: case TY_FLOAT_ARRAY: case TY_STR_ARRAY: case TY_POLY_ARRAY:
      return 1;
    default:
      if (ty_is_hash(t) && ty_hash_cname(t)) return 1;
      if (ty_is_object(t) && !comp_ty_value_obj(c, t)) return 1;
      return 0;
  }
}

static int lir_val_is_handle(TyKind t, ReprKind rk) {
  return t == TY_STRING && rk != RK_BOXED;
}

static ReprKind lir_canonical_rk(Compiler *c, TyKind t, ReprKind rk) {
  if (rk == RK_BOXED || t == TY_POLY) return RK_BOXED;
  if (rk == RK_OPT && (t == TY_INT || t == TY_FLOAT)) return RK_OPT;
  if (t == TY_INT || t == TY_FLOAT || t == TY_BOOL || t == TY_NIL || t == TY_SYMBOL) return RK_SCALAR;
  if (t == TY_STRING || ty_is_array(t) || ty_is_hash(t) || ty_is_object(t)) return RK_PTR;
  (void)c;
  return RK_NONE;
}

static int lower_coerce(LirBuild *b, int vid, TyKind want_ty, ReprKind want_rk, int node) {
  if (b->failed || vid < 0) return -1;
  want_rk = lir_canonical_rk(b->c, want_ty, want_rk);
  if (!lir_supported_type(b->c, want_ty, want_rk)) return lir_fail(b);
  int want_h = lir_val_is_handle(want_ty, want_rk);
  const LirVal *sv = &b->fn->vals[vid];
  if (sv->ty == want_ty && sv->rk == want_rk && sv->handle == want_h) return vid;

  if (want_rk == RK_BOXED || want_ty == TY_POLY) {
    int d = lir_new_val(b->c, b->fn, TY_POLY, RK_BOXED, 0);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_BOX, d, node);
    in->a = vid;
    return d;
  }
  if (sv->rk == RK_BOXED || sv->ty == TY_POLY) {
    int d = lir_new_val(b->c, b->fn, want_ty, want_rk, want_h);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_UNBOX, d, node);
    in->a = vid;
    in->aux_ty = want_ty;
    return d;
  }
  if (want_rk == RK_OPT && sv->rk == RK_SCALAR && sv->ty == want_ty) {
    int d = lir_new_val(b->c, b->fn, want_ty, RK_OPT, 0);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OPT_WRAP, d, node);
    in->a = vid;
    return d;
  }
  if (want_rk == RK_OPT && sv->ty == TY_NIL) {
    int d = lir_new_val(b->c, b->fn, want_ty, RK_OPT, 0);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_NIL, d, node);
    return d;
  }
  if (sv->rk == RK_OPT && want_rk == RK_SCALAR && sv->ty == want_ty) {
    int d = lir_new_val(b->c, b->fn, want_ty, RK_SCALAR, 0);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OPT_UNWRAP, d, node);
    in->a = vid;
    return d;
  }
  if (sv->ty == TY_INT && sv->rk == RK_SCALAR && want_ty == TY_FLOAT && want_rk == RK_SCALAR) {
    int d = lir_new_val(b->c, b->fn, TY_FLOAT, RK_SCALAR, 0);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_INT_TO_FLOAT, d, node);
    in->a = vid;
    return d;
  }
  if (sv->ty == TY_NIL && want_rk == RK_PTR) {
    int d = lir_new_val(b->c, b->fn, want_ty, RK_PTR, want_h);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_NIL, d, node);
    return d;
  }
  return lir_fail(b);
}

static int lower_truthy(LirBuild *b, int vid, int node) {
  if (b->failed || vid < 0) return -1;
  if (b->fn->vals[vid].ty == TY_BOOL && b->fn->vals[vid].rk == RK_SCALAR) return vid;
  int d = lir_new_val(b->c, b->fn, TY_BOOL, RK_SCALAR, 0);
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_TRUTHY, d, node);
  in->a = vid;
  return d;
}

static int lower_const_nil_as(LirBuild *b, TyKind ty, ReprKind rk, int node) {
  rk = lir_canonical_rk(b->c, ty, rk);
  if (rk == RK_SCALAR && ty != TY_NIL) return lir_fail(b);
  if (!lir_supported_type(b->c, ty, rk)) return lir_fail(b);
  int d = lir_new_val(b->c, b->fn, ty, rk, lir_val_is_handle(ty, rk));
  lir_emit(b->fn, b->cur_bb, LIR_CONST_NIL, d, node);
  return d;
}

static int lir_any_override(Compiler *c, const char *nm) {
  int n = 0;
  comp_poly_candidates(c, nm, &n);
  return n > 0;
}

static int lir_coerce_elem(LirBuild *b, int vid, TyKind et, int node) {
  if (b->failed || vid < 0) return -1;
  if (et == TY_POLY) return lower_coerce(b, vid, TY_POLY, RK_BOXED, node);
  if (et == TY_INT || et == TY_FLOAT) {
    const LirVal *sv = &b->fn->vals[vid];
    if (sv->rk == RK_OPT || sv->ty == TY_NIL || sv->rk == RK_BOXED)
      return lower_coerce(b, vid, et, RK_OPT, node);
    return lower_coerce(b, vid, et, RK_SCALAR, node);
  }
  return lower_coerce(b, vid, et, lir_canonical_rk(b->c, et, RK_PTR), node);
}

static int lir_hash_key_ok(Compiler *c, const LirFunc *fn, int kv, TyKind kt) {
  if (kv < 0 || kv >= fn->nvals) return 0;
  if (kt == TY_POLY) return 1;
  const LirVal *v = &fn->vals[kv];
  ReprKind want_rk = lir_canonical_rk(c, kt, RK_SCALAR);
  return v->ty == kt && v->rk == want_rk;
}

static int lower_expr(LirBuild *b, int id, int want_val);

/* Lower an expression that MUST produce a live value (not terminate the block
   early via return/break/next). If it terminates, bail out cleanly in Phase 0
   rather than emitting dead sibling instructions or passing vid == -1. */
static int lower_val(LirBuild *b, int id) {
  int v = lower_expr(b, id, 1);
  if (b->failed || lir_terminated(b) || v < 0) return lir_fail(b);
  return v;
}

static int lower_stmts(LirBuild *b, int stmts_id, int want_val) {
  if (stmts_id < 0) {
    return want_val ? lower_const_nil_as(b, TY_NIL, RK_SCALAR, -1) : -1;
  }
  if (nt_kind(b->nt, stmts_id) != NK_StatementsNode)
    return lower_expr(b, stmts_id, want_val);
  int n = 0;
  const int *body = nt_arr(b->nt, stmts_id, "body", &n);
  if (n == 0) return want_val ? lower_const_nil_as(b, TY_NIL, RK_SCALAR, stmts_id) : -1;
  int last = -1;
  for (int i = 0; i < n && !b->failed; i++) {
    if (lir_terminated(b)) break;
    last = lower_expr(b, body[i], (i == n - 1) ? want_val : 0);
  }
  return last;
}

static int lir_binop_of_name(const char *nm, LirBinOp *out) {
  if (!nm) return 0;
  if (sp_streq(nm, "+"))  { *out = LBIN_ADD; return 1; }
  if (sp_streq(nm, "-"))  { *out = LBIN_SUB; return 1; }
  if (sp_streq(nm, "*"))  { *out = LBIN_MUL; return 1; }
  if (sp_streq(nm, "/"))  { *out = LBIN_DIV; return 1; }
  if (sp_streq(nm, "%"))  { *out = LBIN_MOD; return 1; }
  if (sp_streq(nm, "==")) { *out = LBIN_EQ;  return 1; }
  if (sp_streq(nm, "!=")) { *out = LBIN_NE;  return 1; }
  if (sp_streq(nm, "<"))  { *out = LBIN_LT;  return 1; }
  if (sp_streq(nm, "<=")) { *out = LBIN_LE;  return 1; }
  if (sp_streq(nm, ">"))  { *out = LBIN_GT;  return 1; }
  if (sp_streq(nm, ">=")) { *out = LBIN_GE;  return 1; }
  if (sp_streq(nm, "&"))  { *out = LBIN_BAND; return 1; }
  if (sp_streq(nm, "|"))  { *out = LBIN_BOR;  return 1; }
  if (sp_streq(nm, "^"))  { *out = LBIN_BXOR; return 1; }
  if (sp_streq(nm, "<<")) { *out = LBIN_SHL;  return 1; }
  if (sp_streq(nm, ">>")) { *out = LBIN_SHR;  return 1; }
  return 0;
}

static int lower_opt_unwrap_recv(LirBuild *b, int vid, const char *op_nm, int node) {
  if (b->failed || vid < 0) return -1;
  const LirVal *sv = &b->fn->vals[vid];
  if (sv->rk != RK_OPT) return vid;
  int d = lir_new_val(b->c, b->fn, sv->ty, RK_SCALAR, 0);
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OPT_UNWRAP, d, node);
  in->a = vid;
  in->imm_s = op_nm;
  return d;
}

static int lower_scalar_binop(LirBuild *b, int id, LirBinOp bop, const char *nm, int lv, int rv) {
  if (b->failed || lv < 0 || rv < 0 || !nm) return -1;
  TyKind lt = b->fn->vals[lv].ty;
  TyKind rt = b->fn->vals[rv].ty;
  ReprKind lrk = (ReprKind)b->fn->vals[lv].rk;
  ReprKind rrk = (ReprKind)b->fn->vals[rv].rk;
  int is_eq = (bop == LBIN_EQ || bop == LBIN_NE);
  int is_ord = (bop == LBIN_LT || bop == LBIN_LE || bop == LBIN_GT || bop == LBIN_GE);
  int is_cmp = is_eq || is_ord;
  int is_bit = (bop == LBIN_BAND || bop == LBIN_BOR || bop == LBIN_BXOR ||
                bop == LBIN_SHL || bop == LBIN_SHR);

  /* Check builtin overrides once for both NK_CallNode and *OperatorWriteNode. */
  if (is_eq && (cplan_builtin_overridden(b->c, "Object", nm) ||
                cplan_builtin_overridden(b->c, "BasicObject", nm)))
    return lir_fail(b);
  if (lt == TY_INT && cplan_builtin_overridden(b->c, "Integer", nm)) return lir_fail(b);
  if (lt == TY_FLOAT && cplan_builtin_overridden(b->c, "Float", nm)) return lir_fail(b);
  if (lt == TY_STRING && cplan_builtin_overridden(b->c, "String", nm)) return lir_fail(b);
  if (lt == TY_BOOL && (cplan_builtin_overridden(b->c, "TrueClass", nm) ||
                        cplan_builtin_overridden(b->c, "FalseClass", nm)))
    return lir_fail(b);
  if (lt == TY_SYMBOL && cplan_builtin_overridden(b->c, "Symbol", nm)) return lir_fail(b);

  /* Optional int/float equality compares .nil and .v directly without raising. */
  if (is_eq && (lrk == RK_OPT || rrk == RK_OPT)) {
    if (lt == rt && (lt == TY_INT || lt == TY_FLOAT) &&
        (lrk == RK_SCALAR || lrk == RK_OPT) &&
        (rrk == RK_SCALAR || rrk == RK_OPT)) {
      int d = lir_new_val(b->c, b->fn, TY_BOOL, RK_SCALAR, 0);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_BINOP, d, id);
      in->imm_i = bop;
      in->a = lv; in->b = rv;
      return d;
    }
    return lir_fail(b);
  }
  /* Ordering with an optional RHS raises ArgumentError on nil; fall back. */
  if (is_ord && rrk == RK_OPT) return lir_fail(b);
  /* Unwrap optional LHS as receiver (NoMethodError on nil) and optional RHS as
     argument (TypeError on nil). Re-read value fields after each call because
     lir_new_val can realloc fn->vals. */
  if (lrk == RK_OPT) {
    lv = lower_opt_unwrap_recv(b, lv, nm, id);
    if (b->failed || lv < 0) return -1;
    lt = b->fn->vals[lv].ty;
    lrk = (ReprKind)b->fn->vals[lv].rk;
  }
  if (rrk == RK_OPT) {
    rv = lower_coerce(b, rv, rt, RK_SCALAR, id);
    if (b->failed || rv < 0) return -1;
    rt = b->fn->vals[rv].ty;
    rrk = (ReprKind)b->fn->vals[rv].rk;
  }

  if (lt == TY_STRING && rt == TY_STRING && lrk == RK_PTR && rrk == RK_PTR) {
    if (bop == LBIN_ADD) {
      int d = lir_new_val(b->c, b->fn, TY_STRING, RK_PTR, 1);
      b->fn->vals[d].non_null = 1;
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_BINOP, d, id);
      in->imm_i = LBIN_STR_ADD;
      in->a = lv; in->b = rv;
      return d;
    }
    if (is_eq) {
      int d = lir_new_val(b->c, b->fn, TY_BOOL, RK_SCALAR, 0);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_BINOP, d, id);
      in->imm_i = bop;
      in->a = lv; in->b = rv;
      return d;
    }
    return lir_fail(b);
  }
  if ((lt == TY_BOOL && rt == TY_BOOL) || (lt == TY_SYMBOL && rt == TY_SYMBOL)) {
    if (!is_eq) return lir_fail(b);
    int d = lir_new_val(b->c, b->fn, TY_BOOL, RK_SCALAR, 0);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_BINOP, d, id);
    in->imm_i = bop;
    in->a = lv; in->b = rv;
    return d;
  }
  if (lt == TY_INT && rt == TY_INT && lrk == RK_SCALAR && rrk == RK_SCALAR) {
    int d = lir_new_val(b->c, b->fn, is_cmp ? TY_BOOL : TY_INT, RK_SCALAR, 0);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_BINOP, d, id);
    in->imm_i = bop;
    in->a = lv; in->b = rv;
    return d;
  }
  if ((lt == TY_INT || lt == TY_FLOAT) && (rt == TY_INT || rt == TY_FLOAT) &&
      lrk == RK_SCALAR && rrk == RK_SCALAR && !is_bit) {
    /* Mixed Int/Float comparisons need exact 64-bit sp_int_flt_cmp (not
       lossy (double) cast for integers > 2**53); fall back in Phase 0. */
    if (is_cmp && lt != rt) return lir_fail(b);
    if (lt == TY_INT) lv = lower_coerce(b, lv, TY_FLOAT, RK_SCALAR, id);
    if (rt == TY_INT) rv = lower_coerce(b, rv, TY_FLOAT, RK_SCALAR, id);
    if (b->failed) return -1;
    int d = lir_new_val(b->c, b->fn, is_cmp ? TY_BOOL : TY_FLOAT, RK_SCALAR, 0);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_BINOP, d, id);
    in->imm_i = bop;
    in->a = lv; in->b = rv;
    return d;
  }
  return lir_fail(b);
}

static int lower_slot_read(LirBuild *b, int id, const char *name, int is_ivar) {
  if (is_ivar) {
    int cid = b->scope->class_id;
    if (cid < 0 || b->scope->is_cmethod || comp_ty_value_obj(b->c, ty_object(cid))) return lir_fail(b);
    int ivx = comp_ivar_index(&b->c->classes[cid], name);
    if (ivx < 0) return lir_fail(b);
    Repr r = repr_of_ivar(b->c, cid, ivx);
    if (r.kind == RK_OPT || r.kind == RK_VOBJ || r.big) return lir_fail(b);
    TyKind t = r.as_ty;
    ReprKind rk = lir_canonical_rk(b->c, t, (ReprKind)r.kind);
    if (!lir_supported_type(b->c, t, rk)) return lir_fail(b);
    int d = lir_new_val(b->c, b->fn, t, rk, lir_val_is_handle(t, rk));
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_LOAD_IVAR, d, id);
    in->imm_s = name;
    return d;
  }
  LocalVar *lv = scope_local(b->scope, name);
  if (!lv || lv->is_cell || lv->type == TY_BIGINT) return lir_fail(b);
  Repr r = repr_of_slot(b->c, lv);
  if (r.kind == RK_VOBJ || r.big) return lir_fail(b);
  TyKind t = r.as_ty;
  ReprKind rk = lir_canonical_rk(b->c, t, (ReprKind)r.kind);
  if (!lir_supported_type(b->c, t, rk)) return lir_fail(b);
  if (t == TY_STRING && !repr_slot_is_handle(b->c, lv)) return lir_fail(b);
  int d = lir_new_val(b->c, b->fn, t, rk, lir_val_is_handle(t, rk));
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_LOAD_LOCAL, d, id);
  in->imm_s = lv->name;
  return d;
}

static int lower_slot_write(LirBuild *b, int id, const char *name, int is_ivar, int val) {
  if (b->failed || val < 0) return -1;
  if (is_ivar) {
    int cid = b->scope->class_id;
    if (cid < 0 || b->scope->is_cmethod || comp_ty_value_obj(b->c, ty_object(cid))) return lir_fail(b);
    int ivx = comp_ivar_index(&b->c->classes[cid], name);
    if (ivx < 0) return lir_fail(b);
    Repr r = repr_of_ivar(b->c, cid, ivx);
    if (r.kind == RK_OPT || r.kind == RK_VOBJ || r.big) return lir_fail(b);
    TyKind t = r.as_ty;
    ReprKind rk = lir_canonical_rk(b->c, t, (ReprKind)r.kind);
    int cv = lower_coerce(b, val, t, rk, id);
    if (b->failed) return -1;
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_STORE_IVAR, -1, id);
    in->imm_s = name;
    in->a = cv;
    return cv;
  }
  LocalVar *lv = scope_local(b->scope, name);
  if (!lv || lv->is_cell || lv->type == TY_BIGINT) return lir_fail(b);
  Repr r = repr_of_slot(b->c, lv);
  if (r.kind == RK_VOBJ || r.big) return lir_fail(b);
  TyKind t = r.as_ty;
  ReprKind rk = lir_canonical_rk(b->c, t, (ReprKind)r.kind);
  if (t == TY_STRING && !repr_slot_is_handle(b->c, lv)) return lir_fail(b);
  int cv = lower_coerce(b, val, t, rk, id);
  if (b->failed) return -1;
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_STORE_LOCAL, -1, id);
  in->imm_s = lv->name;
  in->a = cv;
  return cv;
}

/* Lower `recv[key] ||= rhs` / `recv[key] &&= rhs` strictly left-to-right into
   explicit CFG blocks: recv -> key -> read -> branch -> rhs -> store -> merge. */
static int lower_index_or_and_write(LirBuild *b, int id, int is_or, int want_val) {
  int recv_n = nt_ref(b->nt, id, "receiver");
  int args_n = nt_ref(b->nt, id, "arguments");
  int rhs_n  = nt_ref(b->nt, id, "value");
  int ac = 0;
  const int *av = args_n >= 0 ? nt_arr(b->nt, args_n, "arguments", &ac) : NULL;
  if (recv_n < 0 || rhs_n < 0 || ac != 1) return lir_fail(b);

  int rv = lower_val(b, recv_n);
  if (b->failed) return -1;
  TyKind rt = b->fn->vals[rv].ty;
  if (b->fn->vals[rv].rk != RK_PTR) return lir_fail(b);

  int is_arr = ty_is_array(rt);
  int is_hash = ty_is_hash(rt);
  if (!is_arr && !is_hash) return lir_fail(b);
  const char *bcls = is_arr ? "Array" : "Hash";
  if (cplan_builtin_overridden(b->c, bcls, "[]") || cplan_builtin_overridden(b->c, bcls, "[]="))
    return lir_fail(b);

  int kv = lower_val(b, av[0]);
  if (b->failed) return -1;

  TyKind kt = is_arr ? TY_INT : ty_hash_key(rt);
  TyKind vt = is_arr ? ty_array_elem(rt) : ty_hash_val(rt);
  if (kt == TY_UNKNOWN || vt == TY_UNKNOWN) return lir_fail(b);
  if (is_hash && !lir_hash_key_ok(b->c, b->fn, kv, kt)) return lir_fail(b);
  kv = lower_coerce(b, kv, kt, lir_canonical_rk(b->c, kt, kt == TY_POLY ? RK_BOXED : RK_SCALAR), av[0]);
  if (b->failed) return -1;

  int use_opt = (vt == TY_INT || vt == TY_FLOAT);
  ReprKind slot_rk = vt == TY_POLY ? RK_BOXED : use_opt ? RK_OPT : lir_canonical_rk(b->c, vt, RK_PTR);
  if (!lir_supported_type(b->c, vt, slot_rk)) return lir_fail(b);
  int slot_h = lir_val_is_handle(vt, slot_rk);

  int cur_val = lir_new_val(b->c, b->fn, vt, slot_rk, slot_h);
  LirInst *get = lir_emit(b->fn, b->cur_bb, is_arr ? LIR_ARRAY_GET : LIR_HASH_GET, cur_val, id);
  get->a = rv;
  get->b = kv;
  get->aux_flag = (unsigned char)use_opt;

  int cond;
  if (use_opt) {
    cond = lir_new_val(b->c, b->fn, TY_BOOL, RK_SCALAR, 0);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OPT_IS_NIL, cond, id);
    in->a = cur_val;
    if (!is_or) {
      int ncond = lir_new_val(b->c, b->fn, TY_BOOL, RK_SCALAR, 0);
      LirInst *ni = lir_emit(b->fn, b->cur_bb, LIR_UNOP, ncond, id);
      ni->imm_i = LUN_NOT; ni->a = cond;
      cond = ncond;
    }
  }
  else {
    cond = lower_truthy(b, cur_val, id);
    if (is_or) {
      int ncond = lir_new_val(b->c, b->fn, TY_BOOL, RK_SCALAR, 0);
      LirInst *ni = lir_emit(b->fn, b->cur_bb, LIR_UNOP, ncond, id);
      ni->imm_i = LUN_NOT; ni->a = cond;
      cond = ncond;
    }
  }

  int write_bb = lir_new_block(b->fn);
  int keep_bb  = lir_new_block(b->fn);
  int merge_bb = lir_new_block(b->fn);

  Repr res_r = repr_of(b->c, id);
  TyKind res_ty = TY_NIL;
  ReprKind res_rk = RK_SCALAR;
  if (want_val) {
    if (res_r.kind == RK_BOXED || res_r.as_ty == TY_POLY) {
      res_ty = TY_POLY;
      res_rk = RK_BOXED;
    }
    else {
      res_ty = vt;
      res_rk = use_opt ? RK_OPT : slot_rk;
    }
    if (!lir_supported_type(b->c, res_ty, res_rk)) return lir_fail(b);
  }
  int res_v = want_val ? lir_new_val(b->c, b->fn, res_ty, res_rk, lir_val_is_handle(res_ty, res_rk)) : -1;

  lir_set_branch(b, cond, write_bb, keep_bb, id);

  /* write arm: RHS runs strictly inside write_bb, after rv and kv are bound */
  b->cur_bb = write_bb;
  int rhs_v = lower_expr(b, rhs_n, 1);
  if (b->failed) return -1;
  if (!lir_terminated(b)) {
    if (rhs_v < 0) return lir_fail(b);
    int store_v = lir_coerce_elem(b, rhs_v, vt, rhs_n);
    if (b->failed) return -1;
    LirInst *st = lir_emit(b->fn, b->cur_bb, is_arr ? LIR_ARRAY_SET : LIR_HASH_SET, -1, id);
    st->a = rv; st->b = kv; st->c_op = store_v;
    if (want_val) {
      int mv = lower_coerce(b, res_rk == RK_BOXED ? rhs_v : store_v, res_ty, res_rk, id);
      if (b->failed) return -1;
      LirInst *m = lir_emit(b->fn, b->cur_bb, LIR_MOV, res_v, id);
      m->a = mv;
    }
    lir_set_jmp(b, merge_bb, id);
  }

  /* keep arm: unwrap/forward existing slot value */
  b->cur_bb = keep_bb;
  if (want_val) {
    int kv_res = lower_coerce(b, cur_val, res_ty, res_rk, id);
    if (b->failed) return -1;
    LirInst *m = lir_emit(b->fn, b->cur_bb, LIR_MOV, res_v, id);
    m->a = kv_res;
  }
  lir_set_jmp(b, merge_bb, id);

  b->cur_bb = merge_bb;
  return res_v;
}

static int lir_scope_plain_params(const NodeTable *nt, const Scope *s) {
  if (s->rest_idx >= 0 || s->kwrest_idx >= 0 || s->blk_param || s->npost_rest > 0 || s->fwd_target1 > 0)
    return 0;
  for (int i = 0; i < s->nparams; i++)
    if (s->pdefault && s->pdefault[i] >= 0) return 0;
  if (s->def_node >= 0) {
    int pn = nt_ref(nt, s->def_node, "parameters");
    if (pn >= 0) {
      int kn = 0, on = 0;
      nt_arr(nt, pn, "keywords", &kn);
      nt_arr(nt, pn, "optionals", &on);
      if (kn > 0 || on > 0 || nt_ref(nt, pn, "keyword_rest") >= 0) return 0;
    }
  }
  return 1;
}

static int lir_call_vis_needs_fallback(Compiler *c, int id, const CallPlan *cp, const Scope *cal, const char *nm) {
  if (nt_str(c->nt, id, "vis_enforce")) return 1;
  if (cp->vis_cell || cp->closed || cp->absent) return 1;
  if (dedit_site_pending(c, id)) return 1;
  CplanVisRefusal vr;
  if (cplan_vis_refusal_begin(c, id, &vr)) {
    int rvis = SP_VIS_PUBLIC;
    if (vr.try_object_reopen && cplan_root_closed(c, id, &rvis) >= 0) return 1;
    cplan_vis_refusal_finish(c, id, &vr);
    if (vr.kind != CVR_NONE) return 1;
  }
  if (nt_ref(c->nt, id, "receiver") >= 0 && cal->class_id >= 0 && nm &&
      (method_vis_for_caller(c, id, cal->class_id, nm) != SP_VIS_PUBLIC ||
       comp_method_vis_in_chain(c, cal->class_id, nm) != SP_VIS_PUBLIC))
    return 1;
  return 0;
}

static int lower_call_core(LirBuild *b, int id, int rv, const char *nm, const int *av, int ac, int want_val) {
  /* Reject splats / kwargs / blocks / forwarding args in Phase 0 */
  if (nt_ref(b->nt, id, "block") >= 0) return lir_fail(b);
  for (int i = 0; i < ac; i++) {
    NodeKind ak = nt_kind(b->nt, av[i]);
    if (ak == NK_SplatNode || ak == NK_KeywordHashNode || ak == NK_BlockArgumentNode ||
        ak == NK_ForwardingArgumentsNode)
      return lir_fail(b);
  }

  /* 1. Direct user method call via CallPlan (CP_DIRECT). Never fall through
     from CP_SWITCH/CP_POLY/CP_PER_ARM into builtin lowering. */
  CallPlan cp = cplan_user(b->c, id);
  if (cp.dispatch == CP_DIRECT && cp.mi >= 0 && cp.mi < b->c->nscopes) {
    Scope *cal = &b->c->scopes[cp.mi];
    if (cal->yields || cal->is_proc_form || cal->is_lowered_yield ||
        cal->is_ext_entry || cal->entry != ENTRY_NONE || cal->ret_rbs_cont ||
        cal->env_host || !lir_scope_plain_params(b->nt, cal) ||
        cal->nparams != ac || cal->is_cmethod || repr_self_boxed(b->c, cp.mi) ||
        scope_reads_callee(b->c, cp.mi) ||
        lir_call_vis_needs_fallback(b->c, id, &cp, cal, nm))
      return lir_fail(b);
    /* If instance method, need receiver (or self for implicit-recv call) whose
       C type matches the callee's self parameter exactly. */
    if (cal->class_id >= 0) {
      if (rv < 0) {
        if (nt_ref(b->nt, id, "receiver") >= 0) return lir_fail(b);
        if (b->scope->class_id < 0 || b->scope->is_cmethod) return lir_fail(b);
        TyKind st = ty_object(b->scope->class_id);
        if (comp_ty_value_obj(b->c, st)) return lir_fail(b);
        rv = lir_new_val(b->c, b->fn, st, RK_PTR, 0);
        b->fn->vals[rv].non_null = 1;
        lir_emit(b->fn, b->cur_bb, LIR_LOAD_SELF, rv, id);
      }
      if (b->fn->vals[rv].ty != ty_object(cal->class_id) || b->fn->vals[rv].rk != RK_PTR)
        return lir_fail(b);
    }
    int is_setter = (ac == 1 && call_is_setter_assign(b->nt, id));
    int orig_rhs = -1;
    int avals[32];
    if (ac > 32) return lir_fail(b);
    for (int i = 0; i < ac; i++) {
      int v = lower_val(b, av[i]);
      if (b->failed) return -1;
      if (is_setter && i == 0) orig_rhs = v;
      LocalVar *plv = cal->pnames[i] ? scope_local(cal, cal->pnames[i]) : NULL;
      if (!plv) return lir_fail(b);
      Repr pr = repr_of_slot(b->c, plv);
      if (pr.kind == RK_VOBJ || pr.big) return lir_fail(b);
      avals[i] = lower_coerce(b, v, pr.as_ty, lir_canonical_rk(b->c, pr.as_ty, (ReprKind)pr.kind), av[i]);
      if (b->failed) return -1;
    }
    Repr rr = repr_of_ret(b->c, cal);
    if (rr.kind == RK_VOBJ || rr.big || rr.kind == RK_OPT) return lir_fail(b);
    int cal_void = method_is_void(cal);
    int d = -1;
    if (want_val && !is_setter) {
      TyKind dt = cal_void ? TY_NIL : rr.as_ty;
      ReprKind drk = cal_void ? RK_SCALAR : lir_canonical_rk(b->c, dt, (ReprKind)rr.kind);
      if (!lir_supported_type(b->c, dt, drk)) return lir_fail(b);
      d = lir_new_val(b->c, b->fn, dt, drk, lir_val_is_handle(dt, drk));
    }
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_DIRECT, d, id);
    in->imm_i = cp.mi;
    in->a = (cal->class_id >= 0) ? rv : -1;
    lir_inst_set_args(in, avals, ac);
    if (is_setter) return want_val ? orig_rhs : -1;
    return d;
  }
  if (cp.dispatch != CP_NONE) return lir_fail(b);

  /* 2. Cls.new(...) direct constructor (only plain user classes with default
     new/allocate, public new visibility, and a direct sp_<Cls>_new ABI). */
  if (rv < 0 && nm && sp_streq(nm, "new")) {
    int own = 0;
    int cid = cplan_new_class(b->c, id, &own);
    if (cid < 0 || cid >= b->c->nclasses || own != 0) return lir_fail(b);
    if (nt_str(b->nt, id, "vis_enforce") || dedit_site_pending(b->c, id) ||
        !cplan_cmethod_visible(b->c, id, cid, "new"))
      return lir_fail(b);
    if (cplan_user_new(b->c, id, cid) >= 0 || cplan_own_allocate(b->c, id, cid) ||
        cplan_rt_site(b->c, cid))
      return lir_fail(b);
    const ClassInfo *ci = &b->c->classes[cid];
    if (comp_class_is_module(b->c, ci) || ci->is_value_type || ci->is_struct ||
        ci->is_data || ci->is_singleton_of || ci->nsub_root > 0 || ci->ary_root > 0 ||
        ci->is_native_class || class_is_exc_subclass(b->c, cid) ||
        class_is_builtin_reopen(b->c, cid))
      return lir_fail(b);
    int imi = cplan_hook_target(b->c, id, cid, "initialize", NULL);
    if (ctor_site_allocates(b->c, id, cid, imi)) return lir_fail(b);
    Scope *isc = imi >= 0 ? &b->c->scopes[imi] : NULL;
    int want_ac = isc ? isc->nparams : 0;
    if (isc && (isc->yields || isc->is_proc_form || isc->is_lowered_yield ||
                isc->is_ext_entry || isc->entry != ENTRY_NONE || isc->ret_rbs_cont ||
                isc->env_host || !lir_scope_plain_params(b->nt, isc) ||
                scope_reads_callee(b->c, imi)))
      return lir_fail(b);
    if (want_ac != ac || ac > 32) return lir_fail(b);
    int avals[32];
    for (int i = 0; i < ac; i++) {
      int v = lower_val(b, av[i]);
      if (b->failed) return -1;
      LocalVar *plv = (isc && isc->pnames[i]) ? scope_local(isc, isc->pnames[i]) : NULL;
      if (!plv) return lir_fail(b);
      Repr pr = repr_of_slot(b->c, plv);
      if (pr.kind == RK_VOBJ || pr.big) return lir_fail(b);
      avals[i] = lower_coerce(b, v, pr.as_ty, lir_canonical_rk(b->c, pr.as_ty, (ReprKind)pr.kind), av[i]);
      if (b->failed) return -1;
    }
    TyKind ot = ty_object(cid);
    int d = lir_new_val(b->c, b->fn, ot, RK_PTR, 0);
    b->fn->vals[d].non_null = 1;
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OBJ_NEW, d, id);
    in->imm_i = cid;
    in->aux_i = imi;
    lir_inst_set_args(in, avals, ac);
    return d;
  }

  if (rv < 0 || !nm) return lir_fail(b);
  TyKind rt = b->fn->vals[rv].ty;
  ReprKind rrk = (ReprKind)b->fn->vals[rv].rk;

  /* 3. Unary operators */
  if (ac == 0) {
    if (sp_streq(nm, "!")) {
      if (lir_any_override(b->c, "!")) return lir_fail(b);
      int tv = lower_truthy(b, rv, id);
      if (b->failed) return -1;
      int d = lir_new_val(b->c, b->fn, TY_BOOL, RK_SCALAR, 0);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_UNOP, d, id);
      in->imm_i = LUN_NOT; in->a = tv;
      return d;
    }
    if (sp_streq(nm, "-@") && (rt == TY_INT || rt == TY_FLOAT) && (rrk == RK_SCALAR || rrk == RK_OPT)) {
      if (cplan_builtin_overridden(b->c, rt == TY_INT ? "Integer" : "Float", "-@")) return lir_fail(b);
      if (rrk == RK_OPT) rv = lower_opt_unwrap_recv(b, rv, "-@", id);
      int d = lir_new_val(b->c, b->fn, rt, RK_SCALAR, 0);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_UNOP, d, id);
      in->imm_i = LUN_NEG; in->a = rv;
      return d;
    }
    if (sp_streq(nm, "~") && rt == TY_INT && (rrk == RK_SCALAR || rrk == RK_OPT)) {
      if (cplan_builtin_overridden(b->c, "Integer", "~")) return lir_fail(b);
      if (rrk == RK_OPT) rv = lower_opt_unwrap_recv(b, rv, "~", id);
      int d = lir_new_val(b->c, b->fn, TY_INT, RK_SCALAR, 0);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_UNOP, d, id);
      in->imm_i = LUN_BNOT; in->a = rv;
      return d;
    }
    if (sp_streq(nm, "nil?")) {
      if (lir_any_override(b->c, "nil?")) return lir_fail(b);
      int d = lir_new_val(b->c, b->fn, TY_BOOL, RK_SCALAR, 0);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_IS_NULL, d, id);
      in->a = rv;
      return d;
    }
    if ((sp_streq(nm, "size") || sp_streq(nm, "length")) && rrk == RK_PTR) {
      if (ty_is_array(rt) && !cplan_builtin_overridden(b->c, "Array", nm)) {
        int d = lir_new_val(b->c, b->fn, TY_INT, RK_SCALAR, 0);
        LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_LEN, d, id);
        in->a = rv;
        in->imm_s = nm;
        return d;
      }
      if (ty_is_hash(rt) && !cplan_builtin_overridden(b->c, "Hash", nm)) {
        int d = lir_new_val(b->c, b->fn, TY_INT, RK_SCALAR, 0);
        LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_HASH_LEN, d, id);
        in->a = rv;
        in->imm_s = nm;
        return d;
      }
      if (rt == TY_STRING && !cplan_builtin_overridden(b->c, "String", nm)) {
        int d = lir_new_val(b->c, b->fn, TY_INT, RK_SCALAR, 0);
        LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_STR_LEN, d, id);
        in->a = rv;
        in->imm_s = nm;
        return d;
      }
    }
    if ((sp_streq(nm, "first") || sp_streq(nm, "last")) && ty_is_array(rt) && rrk == RK_PTR &&
        !cplan_builtin_overridden(b->c, "Array", nm)) {
      TyKind et = ty_array_elem(rt);
      int use_opt = (et == TY_INT || et == TY_FLOAT);
      ReprKind erk = et == TY_POLY ? RK_BOXED : use_opt ? RK_OPT : lir_canonical_rk(b->c, et, RK_PTR);
      if (!lir_supported_type(b->c, et, erk)) return lir_fail(b);
      int d = lir_new_val(b->c, b->fn, et, erk, lir_val_is_handle(et, erk));
      LirInst *in = lir_emit(b->fn, b->cur_bb, sp_streq(nm, "first") ? LIR_ARRAY_FIRST : LIR_ARRAY_LAST, d, id);
      in->a = rv;
      in->aux_flag = (unsigned char)use_opt;
      return d;
    }
    return lir_fail(b);
  }

  /* 4. Binary operators & 1-arg container methods (evaluate arg AFTER recv!) */
  if (ac == 1) {
    LirBinOp bop;
    if (lir_binop_of_name(nm, &bop) &&
        (rt == TY_INT || rt == TY_FLOAT || rt == TY_STRING || rt == TY_BOOL || rt == TY_SYMBOL)) {
      int a0 = lower_val(b, av[0]);
      if (b->failed) return -1;
      return lower_scalar_binop(b, id, bop, nm, rv, a0);
    }
    if (sp_streq(nm, "[]") && rrk == RK_PTR && (ty_is_array(rt) || ty_is_hash(rt)) &&
        !cplan_builtin_overridden(b->c, ty_is_array(rt) ? "Array" : "Hash", "[]")) {
      int a0 = lower_val(b, av[0]);
      if (b->failed) return -1;
      int is_arr = ty_is_array(rt);
      TyKind kt = is_arr ? TY_INT : ty_hash_key(rt);
      TyKind vt = is_arr ? ty_array_elem(rt) : ty_hash_val(rt);
      if (!is_arr && !lir_hash_key_ok(b->c, b->fn, a0, kt)) return lir_fail(b);
      a0 = lower_coerce(b, a0, kt, lir_canonical_rk(b->c, kt, kt == TY_POLY ? RK_BOXED : RK_SCALAR), av[0]);
      if (b->failed) return -1;
      int use_opt = (vt == TY_INT || vt == TY_FLOAT);
      ReprKind erk = vt == TY_POLY ? RK_BOXED : use_opt ? RK_OPT : lir_canonical_rk(b->c, vt, RK_PTR);
      if (!lir_supported_type(b->c, vt, erk)) return lir_fail(b);
      int d = lir_new_val(b->c, b->fn, vt, erk, lir_val_is_handle(vt, erk));
      LirInst *in = lir_emit(b->fn, b->cur_bb, is_arr ? LIR_ARRAY_GET : LIR_HASH_GET, d, id);
      in->a = rv; in->b = a0;
      in->aux_flag = (unsigned char)use_opt;
      return d;
    }
    if (is_push_operator(nm) && ty_is_array(rt) && rrk == RK_PTR &&
        !cplan_builtin_overridden(b->c, "Array", nm)) {
      int a0 = lower_val(b, av[0]);
      if (b->failed) return -1;
      TyKind et = ty_array_elem(rt);
      a0 = lir_coerce_elem(b, a0, et, av[0]);
      if (b->failed) return -1;
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_PUSH, -1, id);
      in->a = rv; in->b = a0;
      in->imm_s = nm;
      return want_val ? rv : -1;
    }
    return lir_fail(b);
  }

  /* 5. 2-arg container store: a[i] = v / h[k] = v (strict left-to-right!
     Ruby assignment evaluates to the original RHS `v`, not the coerced slot value.) */
  if (ac == 2 && sp_streq(nm, "[]=") && rrk == RK_PTR && (ty_is_array(rt) || ty_is_hash(rt)) &&
      !cplan_builtin_overridden(b->c, ty_is_array(rt) ? "Array" : "Hash", "[]=")) {
    int is_arr = ty_is_array(rt);
    int k = lower_val(b, av[0]);
    int v = lower_val(b, av[1]);
    if (b->failed) return -1;
    TyKind kt = is_arr ? TY_INT : ty_hash_key(rt);
    TyKind vt = is_arr ? ty_array_elem(rt) : ty_hash_val(rt);
    if (!is_arr && !lir_hash_key_ok(b->c, b->fn, k, kt)) return lir_fail(b);
    k = lower_coerce(b, k, kt, lir_canonical_rk(b->c, kt, kt == TY_POLY ? RK_BOXED : RK_SCALAR), av[0]);
    int sv = lir_coerce_elem(b, v, vt, av[1]);
    if (b->failed) return -1;
    LirInst *in = lir_emit(b->fn, b->cur_bb, is_arr ? LIR_ARRAY_SET : LIR_HASH_SET, -1, id);
    in->a = rv; in->b = k; in->c_op = sv;
    return want_val ? v : -1;
  }

  return lir_fail(b);
}

static int lower_expr(LirBuild *b, int id, int want_val) {
  if (b->failed || id < 0) return -1;
  const NodeTable *nt = b->nt;
  NodeKind k = nt_kind(nt, id);
  switch (k) {
    case NK_StatementsNode:
      return lower_stmts(b, id, want_val);
    case NK_ParenthesesNode: {
      int body = nt_ref(nt, id, "body");
      return lower_stmts(b, body, want_val);
    }
    case NK_BeginNode: {
      if (nt_ref(nt, id, "rescue_clause") >= 0 || nt_ref(nt, id, "ensure_clause") >= 0 ||
          nt_ref(nt, id, "else_clause") >= 0)
        return lir_fail(b);
      return lower_stmts(b, nt_ref(nt, id, "statements"), want_val);
    }
    case NK_IntegerNode: {
      if (!want_val) return -1;
      if (repr_of(b->c, id).big) return lir_fail(b);
      int d = lir_new_val(b->c, b->fn, TY_INT, RK_SCALAR, 0);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, d, id);
      in->imm_i = nt_int(nt, id, "value", 0);
      return d;
    }
    case NK_FloatNode: {
      if (!want_val) return -1;
      const char *fs = nt_content(nt, id);
      int d = lir_new_val(b->c, b->fn, TY_FLOAT, RK_SCALAR, 0);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CONST_FLOAT, d, id);
      in->imm_f = fs ? strtod(fs, NULL) : 0.0;
      return d;
    }
    case NK_TrueNode:
    case NK_FalseNode: {
      if (!want_val) return -1;
      int d = lir_new_val(b->c, b->fn, TY_BOOL, RK_SCALAR, 0);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, d, id);
      in->imm_i = (k == NK_TrueNode) ? 1 : 0;
      return d;
    }
    case NK_NilNode: {
      if (!want_val) return -1;
      return lower_const_nil_as(b, TY_NIL, RK_SCALAR, id);
    }
    case NK_StringNode: {
      if (!want_val) return -1;
      /* Embedded NUL strings need binary length handling; bail out in Phase 0. */
      const char *s = nt_str(nt, id, "content");
      size_t slen = s ? nt_str_len(nt, id, "content") : 0;
      if (s && strlen(s) != slen) return lir_fail(b);
      int d = lir_new_val(b->c, b->fn, TY_STRING, RK_PTR, 1);
      b->fn->vals[d].non_null = 1;
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CONST_STR, d, id);
      in->imm_s = s ? s : "";
      in->aux_flag = (unsigned char)(nt_int(nt, id, "fzl", 0) != 0);
      return d;
    }
    case NK_SymbolNode: {
      if (!want_val) return -1;
      const char *sv = nt_str(nt, id, "value");
      size_t slen = sv ? nt_str_len(nt, id, "value") : 0;
      int sid = comp_sym_intern_n(b->c, sv ? sv : "", slen);
      int d = lir_new_val(b->c, b->fn, TY_SYMBOL, RK_SCALAR, 0);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CONST_SYM, d, id);
      in->imm_i = sid;
      in->imm_s = sv ? sv : "";
      return d;
    }
    case NK_SelfNode: {
      if (!want_val) return -1;
      if (b->scope->class_id < 0 || b->scope->is_cmethod) return lir_fail(b);
      TyKind st = ty_object(b->scope->class_id);
      if (comp_ty_value_obj(b->c, st)) return lir_fail(b);
      int d = lir_new_val(b->c, b->fn, st, RK_PTR, 0);
      b->fn->vals[d].non_null = 1;
      lir_emit(b->fn, b->cur_bb, LIR_LOAD_SELF, d, id);
      return d;
    }
    case NK_LocalVariableReadNode:
      return want_val ? lower_slot_read(b, id, nt_str(nt, id, "name"), 0) : -1;
    case NK_InstanceVariableReadNode:
      return want_val ? lower_slot_read(b, id, nt_str(nt, id, "name"), 1) : -1;
    case NK_LocalVariableWriteNode:
    case NK_InstanceVariableWriteNode: {
      int is_iv = (k == NK_InstanceVariableWriteNode);
      int v = lower_val(b, nt_ref(nt, id, "value"));
      if (b->failed) return -1;
      int w = lower_slot_write(b, id, nt_str(nt, id, "name"), is_iv, v);
      return want_val ? w : -1;
    }
    case NK_LocalVariableOperatorWriteNode:
    case NK_InstanceVariableOperatorWriteNode: {
      int is_iv = (k == NK_InstanceVariableOperatorWriteNode);
      const char *nm = nt_str(nt, id, "name");
      const char *op = nt_str(nt, id, "binary_operator");
      LirBinOp bop;
      if (!lir_binop_of_name(op, &bop)) return lir_fail(b);
      int cur = lower_slot_read(b, id, nm, is_iv);
      int rhs = lower_val(b, nt_ref(nt, id, "value"));
      if (b->failed) return -1;
      int res = lower_scalar_binop(b, id, bop, op, cur, rhs);
      if (b->failed) return -1;
      int w = lower_slot_write(b, id, nm, is_iv, res);
      return want_val ? w : -1;
    }
    case NK_LocalVariableOrWriteNode:
    case NK_LocalVariableAndWriteNode:
    case NK_InstanceVariableOrWriteNode:
    case NK_InstanceVariableAndWriteNode: {
      int is_iv = (k == NK_InstanceVariableOrWriteNode || k == NK_InstanceVariableAndWriteNode);
      int is_or = (k == NK_LocalVariableOrWriteNode || k == NK_InstanceVariableOrWriteNode);
      const char *nm = nt_str(nt, id, "name");
      int cur = lower_slot_read(b, id, nm, is_iv);
      if (b->failed) return -1;
      int cond = lower_truthy(b, cur, id);
      if (is_or) {
        int nc = lir_new_val(b->c, b->fn, TY_BOOL, RK_SCALAR, 0);
        LirInst *ni = lir_emit(b->fn, b->cur_bb, LIR_UNOP, nc, id);
        ni->imm_i = LUN_NOT; ni->a = cond;
        cond = nc;
      }
      int write_bb = lir_new_block(b->fn);
      int keep_bb  = lir_new_block(b->fn);
      int merge_bb = lir_new_block(b->fn);
      const LirVal *cv = &b->fn->vals[cur];
      int res_v = want_val ? lir_new_val(b->c, b->fn, cv->ty, (ReprKind)cv->rk, cv->handle) : -1;
      lir_set_branch(b, cond, write_bb, keep_bb, id);

      b->cur_bb = write_bb;
      int rhs = lower_expr(b, nt_ref(nt, id, "value"), 1);
      if (b->failed) return -1;
      if (!lir_terminated(b)) {
        if (rhs < 0) return lir_fail(b);
        int w = lower_slot_write(b, id, nm, is_iv, rhs);
        if (b->failed) return -1;
        if (want_val) {
          LirInst *m = lir_emit(b->fn, b->cur_bb, LIR_MOV, res_v, id);
          m->a = w;
        }
        lir_set_jmp(b, merge_bb, id);
      }

      b->cur_bb = keep_bb;
      if (want_val) {
        LirInst *m = lir_emit(b->fn, b->cur_bb, LIR_MOV, res_v, id);
        m->a = cur;
      }
      lir_set_jmp(b, merge_bb, id);
      b->cur_bb = merge_bb;
      return res_v;
    }
    case NK_AndNode:
    case NK_OrNode: {
      int is_and = (k == NK_AndNode);
      int lv = lower_val(b, nt_ref(nt, id, "left"));
      if (b->failed) return -1;
      int cond = lower_truthy(b, lv, id);
      int rhs_bb   = lir_new_block(b->fn);
      int short_bb = lir_new_block(b->fn);
      int merge_bb = lir_new_block(b->fn);
      Repr rr = repr_of(b->c, id);
      TyKind rty = want_val ? rr.as_ty : TY_NIL;
      ReprKind rrk = want_val ? lir_canonical_rk(b->c, rty, (ReprKind)rr.kind) : RK_SCALAR;
      if (want_val && !lir_supported_type(b->c, rty, rrk)) return lir_fail(b);
      int res_v = want_val ? lir_new_val(b->c, b->fn, rty, rrk, lir_val_is_handle(rty, rrk)) : -1;
      lir_set_branch(b, cond, is_and ? rhs_bb : short_bb, is_and ? short_bb : rhs_bb, id);

      b->cur_bb = short_bb;
      if (want_val) {
        int cl = lower_coerce(b, lv, rty, rrk, id);
        if (b->failed) return -1;
        LirInst *m = lir_emit(b->fn, b->cur_bb, LIR_MOV, res_v, id);
        m->a = cl;
      }
      lir_set_jmp(b, merge_bb, id);

      b->cur_bb = rhs_bb;
      int rv = lower_expr(b, nt_ref(nt, id, "right"), want_val);
      if (b->failed) return -1;
      if (!lir_terminated(b)) {
        if (want_val) {
          if (rv < 0) return lir_fail(b);
          int cr = lower_coerce(b, rv, rty, rrk, id);
          if (b->failed) return -1;
          LirInst *m = lir_emit(b->fn, b->cur_bb, LIR_MOV, res_v, id);
          m->a = cr;
        }
        lir_set_jmp(b, merge_bb, id);
      }
      b->cur_bb = merge_bb;
      return res_v;
    }
    case NK_IfNode:
    case NK_UnlessNode: {
      int is_unless = (k == NK_UnlessNode);
      int pred = lower_val(b, nt_ref(nt, id, "predicate"));
      if (b->failed) return -1;
      int cond = lower_truthy(b, pred, id);
      int then_bb  = lir_new_block(b->fn);
      int else_bb  = lir_new_block(b->fn);
      int merge_bb = lir_new_block(b->fn);

      Repr rr = repr_of(b->c, id);
      TyKind rty = want_val ? rr.as_ty : TY_NIL;
      ReprKind rrk = want_val ? lir_canonical_rk(b->c, rty, (ReprKind)rr.kind) : RK_SCALAR;
      if (want_val && !lir_supported_type(b->c, rty, rrk)) return lir_fail(b);
      int res_v = want_val ? lir_new_val(b->c, b->fn, rty, rrk, lir_val_is_handle(rty, rrk)) : -1;

      lir_set_branch(b, cond, is_unless ? else_bb : then_bb, is_unless ? then_bb : else_bb, id);

      int stmts_n = nt_ref(nt, id, "statements");
      int sub_n   = nt_ref(nt, id, "subsequent");
      if (sub_n >= 0 && nt_kind(nt, sub_n) == NK_ElseNode)
        sub_n = nt_ref(nt, sub_n, "statements");

      b->cur_bb = then_bb;
      int tv = lower_stmts(b, stmts_n, want_val);
      if (b->failed) return -1;
      if (!lir_terminated(b)) {
        if (want_val) {
          if (tv < 0) return lir_fail(b);
          int ct = lower_coerce(b, tv, rty, rrk, id);
          if (b->failed) return -1;
          LirInst *m = lir_emit(b->fn, b->cur_bb, LIR_MOV, res_v, id);
          m->a = ct;
        }
        lir_set_jmp(b, merge_bb, id);
      }

      b->cur_bb = else_bb;
      int ev = (sub_n >= 0) ? lower_stmts(b, sub_n, want_val)
                            : (want_val ? lower_const_nil_as(b, rty, rrk, id) : -1);
      if (b->failed) return -1;
      if (!lir_terminated(b)) {
        if (want_val) {
          if (ev < 0) return lir_fail(b);
          int ce = lower_coerce(b, ev, rty, rrk, id);
          if (b->failed) return -1;
          LirInst *m = lir_emit(b->fn, b->cur_bb, LIR_MOV, res_v, id);
          m->a = ce;
        }
        lir_set_jmp(b, merge_bb, id);
      }
      b->cur_bb = merge_bb;
      return res_v;
    }
    case NK_WhileNode:
    case NK_UntilNode: {
      if (b->nloops >= LIR_MAX_LOOPS) return lir_fail(b);
      int is_until = (k == NK_UntilNode);
      int hdr_bb  = lir_new_block(b->fn);
      int body_bb = lir_new_block(b->fn);
      int exit_bb = lir_new_block(b->fn);
      Repr rr = repr_of(b->c, id);
      TyKind rty = want_val ? (rr.as_ty != TY_UNKNOWN ? rr.as_ty : TY_NIL) : TY_NIL;
      ReprKind rrk = want_val ? lir_canonical_rk(b->c, rty, (ReprKind)rr.kind) : RK_SCALAR;
      if (want_val && !lir_supported_type(b->c, rty, rrk)) return lir_fail(b);
      int res_v = want_val ? lir_new_val(b->c, b->fn, rty, rrk, lir_val_is_handle(rty, rrk)) : -1;

      lir_set_jmp(b, nt_loop_post(nt, id) ? body_bb : hdr_bb, id);
      b->cur_bb = hdr_bb;
      int pred = lower_val(b, nt_ref(nt, id, "predicate"));
      if (b->failed) return -1;
      int cond = lower_truthy(b, pred, id);
      int nil_exit_bb = want_val ? lir_new_block(b->fn) : exit_bb;
      lir_set_branch(b, cond, is_until ? nil_exit_bb : body_bb, is_until ? body_bb : nil_exit_bb, id);

      if (want_val) {
        b->cur_bb = nil_exit_bb;
        int nv = lower_const_nil_as(b, rty, rrk, id);
        if (b->failed) return -1;
        LirInst *m = lir_emit(b->fn, b->cur_bb, LIR_MOV, res_v, id);
        m->a = nv;
        lir_set_jmp(b, exit_bb, id);
      }

      LirLoop *lp = &b->loops[b->nloops++];
      lp->break_bb = exit_bb;
      lp->next_bb  = hdr_bb;
      lp->break_val = res_v;
      lp->break_ty = rty;
      lp->break_rk = rrk;
      lp->break_handle = lir_val_is_handle(rty, rrk);

      b->cur_bb = body_bb;
      int body_n = nt_ref(nt, id, "statements");
      lir_emit(b->fn, b->cur_bb, LIR_LOOP_POLL, -1, body_n);
      lower_stmts(b, body_n, 0);
      b->nloops--;
      if (b->failed) return -1;
      if (!lir_terminated(b)) lir_set_jmp(b, hdr_bb, id);

      b->cur_bb = exit_bb;
      return res_v;
    }
    case NK_BreakNode: {
      if (b->nloops <= 0) return lir_fail(b);
      LirLoop *lp = &b->loops[b->nloops - 1];
      int args = nt_ref(nt, id, "arguments");
      int ac = 0;
      const int *av = args >= 0 ? nt_arr(nt, args, "arguments", &ac) : NULL;
      if (ac > 1) return lir_fail(b);
      int bv = (ac == 1) ? (lp->break_val >= 0 ? lower_val(b, av[0]) : lower_expr(b, av[0], 0)) : -1;
      if (b->failed || lir_terminated(b)) return lir_fail(b);
      if (lp->break_val >= 0) {
        int cv = (ac == 1) ? lower_coerce(b, bv, lp->break_ty, lp->break_rk, id)
                           : lower_const_nil_as(b, lp->break_ty, lp->break_rk, id);
        if (b->failed) return -1;
        LirInst *m = lir_emit(b->fn, b->cur_bb, LIR_MOV, lp->break_val, id);
        m->a = cv;
      }
      lir_set_jmp(b, lp->break_bb, id);
      return -1;
    }
    case NK_NextNode: {
      if (b->nloops <= 0) return lir_fail(b);
      int args = nt_ref(nt, id, "arguments");
      int ac = 0;
      const int *av = args >= 0 ? nt_arr(nt, args, "arguments", &ac) : NULL;
      if (ac > 1) return lir_fail(b);
      if (ac == 1) { lower_expr(b, av[0], 0); if (b->failed || lir_terminated(b)) return lir_fail(b); }
      lir_set_jmp(b, b->loops[b->nloops - 1].next_bb, id);
      return -1;
    }
    case NK_ReturnNode: {
      int args = nt_ref(nt, id, "arguments");
      int ac = 0;
      const int *av = args >= 0 ? nt_arr(nt, args, "arguments", &ac) : NULL;
      if (ac > 1) return lir_fail(b);
      if (b->fn->is_void) {
        if (ac == 1) { lower_expr(b, av[0], 0); if (b->failed || lir_terminated(b)) return lir_fail(b); }
        lir_set_ret(b, -1, id);
        return -1;
      }
      int rv = (ac == 1) ? lower_val(b, av[0]) : lower_const_nil_as(b, b->fn->ret_ty,
                                                     b->fn->ret_ty == TY_POLY ? RK_BOXED : RK_PTR, id);
      if (b->failed) return -1;
      ReprKind rk = lir_canonical_rk(b->c, b->fn->ret_ty, b->fn->ret_ty == TY_POLY ? RK_BOXED : RK_SCALAR);
      rv = lower_coerce(b, rv, b->fn->ret_ty, rk, id);
      if (b->failed) return -1;
      lir_set_ret(b, rv, id);
      return -1;
    }
    case NK_ArrayNode: {
      Repr r = repr_of(b->c, id);
      TyKind at = r.as_ty;
      if (!ty_is_array(at) || r.kind != RK_PTR) return lir_fail(b);
      int en = 0;
      const int *ev = nt_arr(nt, id, "elements", &en);
      for (int i = 0; i < en; i++)
        if (nt_kind(nt, ev[i]) == NK_SplatNode) return lir_fail(b);
      TyKind et = ty_array_elem(at);
      ReprKind erk = et == TY_POLY ? RK_BOXED : lir_canonical_rk(b->c, et, RK_SCALAR);
      if (!lir_supported_type(b->c, et, erk)) return lir_fail(b);
      int *vals = en > 0 ? sp_xmalloc(sizeof *vals * (size_t)en) : NULL;
      for (int i = 0; i < en; i++) {
        int v = lower_val(b, ev[i]);
        if (b->failed) { free(vals); return -1; }
        vals[i] = lir_coerce_elem(b, v, et, ev[i]);
        if (b->failed) { free(vals); return -1; }
      }
      int d = lir_new_val(b->c, b->fn, at, RK_PTR, 0);
      b->fn->vals[d].non_null = 1;
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_NEW, d, id);
      in->aux_ty = at;
      lir_inst_set_args(in, vals, en);
      free(vals);
      return d;
    }
    case NK_HashNode: {
      Repr r = repr_of(b->c, id);
      TyKind ht = r.as_ty;
      if (!ty_is_hash(ht) || r.kind != RK_PTR || !ty_hash_cname(ht)) return lir_fail(b);
      TyKind kt = ty_hash_key(ht);
      TyKind vt = ty_hash_val(ht);
      ReprKind krk = kt == TY_POLY ? RK_BOXED : lir_canonical_rk(b->c, kt, RK_SCALAR);
      ReprKind vrk = vt == TY_POLY ? RK_BOXED : lir_canonical_rk(b->c, vt, RK_SCALAR);
      if (!lir_supported_type(b->c, kt, krk) || !lir_supported_type(b->c, vt, vrk)) return lir_fail(b);
      int en = 0;
      const int *ev = nt_arr(nt, id, "elements", &en);
      for (int i = 0; i < en; i++)
        if (nt_kind(nt, ev[i]) != NK_AssocNode) return lir_fail(b);
      int *kv = en > 0 ? sp_xmalloc(sizeof *kv * (size_t)(en * 2)) : NULL;
      for (int i = 0; i < en; i++) {
        int kn = nt_ref(nt, ev[i], "key");
        int vn = nt_ref(nt, ev[i], "value");
        int k_v = lower_val(b, kn);
        if (b->failed) { free(kv); return -1; }
        if (!lir_hash_key_ok(b->c, b->fn, k_v, kt)) { free(kv); return lir_fail(b); }
        k_v = lower_coerce(b, k_v, kt, krk, kn);
        if (b->failed) { free(kv); return -1; }
        int v_v = lower_val(b, vn);
        if (b->failed) { free(kv); return -1; }
        v_v = lir_coerce_elem(b, v_v, vt, vn);
        if (b->failed) { free(kv); return -1; }
        kv[i * 2] = k_v;
        kv[i * 2 + 1] = v_v;
      }
      int d = lir_new_val(b->c, b->fn, ht, RK_PTR, 0);
      b->fn->vals[d].non_null = 1;
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_HASH_NEW, d, id);
      in->aux_ty = ht;
      lir_inst_set_args(in, kv, en * 2);
      free(kv);
      return d;
    }
    case NK_IndexOrWriteNode:
    case NK_IndexAndWriteNode:
      return lower_index_or_and_write(b, id, k == NK_IndexOrWriteNode, want_val);
    case NK_CallNode: {
      const char *nm = nt_str(nt, id, "name");
      int recv_n = nt_ref(nt, id, "receiver");
      int ac = 0;
      const int *av = nt_call_args(nt, id, &ac);
      /* Cls.new(...) does not evaluate receiver as a value; only bypass when
         cplan_new_class confirms a static class constant (not `OTHER.new`). */
      if (nm && sp_streq(nm, "new") && recv_n >= 0 && nt_kind(nt, recv_n) == NK_ConstantReadNode) {
        int own = 0;
        if (cplan_new_class(b->c, id, &own) >= 0 && own == 0)
          return lower_call_core(b, id, -1, nm, av, ac, want_val);
      }

      if (nt_safe_nav(nt, id)) {
        if (recv_n < 0) return lir_fail(b);
        int rv = lower_val(b, recv_n);
        if (b->failed) return -1;
        int is_nil = lir_new_val(b->c, b->fn, TY_BOOL, RK_SCALAR, 0);
        LirInst *ni = lir_emit(b->fn, b->cur_bb, LIR_IS_NULL, is_nil, id);
        ni->a = rv;
        int nil_bb   = lir_new_block(b->fn);
        int call_bb  = lir_new_block(b->fn);
        int merge_bb = lir_new_block(b->fn);

        Repr rr = repr_of(b->c, id);
        TyKind rty = want_val ? rr.as_ty : TY_NIL;
        ReprKind rrk = want_val ? lir_canonical_rk(b->c, rty, (ReprKind)rr.kind) : RK_SCALAR;
        if (want_val && !lir_supported_type(b->c, rty, rrk)) return lir_fail(b);
        int res_v = want_val ? lir_new_val(b->c, b->fn, rty, rrk, lir_val_is_handle(rty, rrk)) : -1;

        lir_set_branch(b, is_nil, nil_bb, call_bb, id);

        b->cur_bb = nil_bb;
        if (want_val) {
          int nv = lower_const_nil_as(b, rty, rrk, id);
          if (b->failed) return -1;
          LirInst *m = lir_emit(b->fn, b->cur_bb, LIR_MOV, res_v, id);
          m->a = nv;
        }
        lir_set_jmp(b, merge_bb, id);

        b->cur_bb = call_bb;
        int cv = lower_call_core(b, id, rv, nm, av, ac, want_val);
        if (b->failed) return -1;
        if (!lir_terminated(b)) {
          if (want_val) {
            if (cv < 0) return lir_fail(b);
            int cc = lower_coerce(b, cv, rty, rrk, id);
            if (b->failed) return -1;
            LirInst *m = lir_emit(b->fn, b->cur_bb, LIR_MOV, res_v, id);
            m->a = cc;
          }
          lir_set_jmp(b, merge_bb, id);
        }
        b->cur_bb = merge_bb;
        return res_v;
      }

      int rv = -1;
      if (recv_n >= 0) {
        rv = lower_val(b, recv_n);
        if (b->failed) return -1;
      }
      return lower_call_core(b, id, rv, nm, av, ac, want_val);
    }
    default:
      return lir_fail(b);
  }
}

LirFunc *lir_lower_method(Compiler *c, Scope *s) {
  if (!c || !s || !s->name || s->def_node < 0 || s->body < 0) return NULL;
  if (g_promote_mode) return NULL;
  if (s->yields || s->is_proc_form || s->is_lowered_yield || s->is_ext_entry ||
      s->entry != ENTRY_NONE || s->dm_subst_name || s->env_host || s->has_env_child ||
      !lir_scope_plain_params(c->nt, s) || s->cs_synth || s->ret_rbs_cont ||
      s->is_cmethod || repr_self_boxed(c, s->idx) || scope_reads_callee(c, s->idx) ||
      scope_creates_returning_proc(c, s->idx))
    return NULL;
  if (s->class_id >= 0) {
    const ClassInfo *ci = &c->classes[s->class_id];
    if (ci->is_value_type || ci->is_singleton_of || comp_class_is_module(c, ci) ||
        class_is_builtin_reopen(c, s->class_id) || ci->is_native_class ||
        io_family_class(c, s->class_id) || repr_self_handle(c, s->idx) ||
        ci->nsub_root > 0 || ci->ary_root > 0 || class_is_exc_subclass(c, s->class_id))
      return NULL;
  }
  /* Reject scopes with closure cells, unsupported local representations, or
     overlong names that would truncate in lir_emit.c's ref buffer. */
  for (int i = 0; i < s->nlocals; i++) {
    LocalVar *lv = &s->locals[i];
    if (lv->is_cell || lv->type == TY_BIGINT || (lv->name && strlen(lv->name) >= 240))
      return NULL;
  }
  Repr rr = repr_of_ret(c, s);
  int is_void = method_is_void(s);
  if (!is_void) {
    if (rr.kind == RK_OPT || rr.kind == RK_VOBJ || rr.big) return NULL;
    ReprKind rk = lir_canonical_rk(c, rr.as_ty, (ReprKind)rr.kind);
    if (!lir_supported_type(c, rr.as_ty, rk)) return NULL;
  }

  LirFunc *fn = lir_func_new(s, is_void ? TY_VOID : rr.as_ty, !is_void && rr.handle, is_void);
  LirBuild b;
  memset(&b, 0, sizeof b);
  b.c = c;
  b.nt = c->nt;
  b.scope = s;
  b.fn = fn;
  b.cur_bb = lir_new_block(fn);

  int res = lower_stmts(&b, s->body, !is_void);
  if (b.failed) {
    lir_func_free(fn);
    return NULL;
  }
  if (!lir_terminated(&b)) {
    if (is_void) {
      lir_set_ret(&b, -1, -1);
    }
    else {
      if (res < 0) { lir_func_free(fn); return NULL; }
      ReprKind rk = lir_canonical_rk(c, fn->ret_ty, fn->ret_ty == TY_POLY ? RK_BOXED : RK_SCALAR);
      res = lower_coerce(&b, res, fn->ret_ty, rk, s->body);
      if (b.failed) {
        lir_func_free(fn);
        return NULL;
      }
      lir_set_ret(&b, res, -1);
    }
  }
  return fn;
}
