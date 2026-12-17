/* lir_lower.c -- AST (NodeTable) -> strict-SSA flat typed CFG LIR lowering.
   Consumes settled Layer 1 contracts directly (Repr, ScopeAbi, HolderRef,
   CallPlan, CtorPlan.direct_new, cplan_nil_lookup, cplan_builtin_op_row,
   BuiltinOp.prim/eff_flags) with zero second builtin table, zero C-template
   string scraping, and fatal lir_verify() on invalid graphs. */
#include "codegen_internal.h"
#include "codegen_call_arms.h"
#include "builtin_names.h"
#include "call_plan.h"
#include "holder.h"
#include "value_pos.h"
#include "lir.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>

#define LIR_MAX_LOOP_DEPTH 16
#define LIR_MAX_C_NAME_LEN 240

typedef struct {
  int header_bb;      /* `next` target (step_bb for iterators, hdr_bb for while/until) */
  int redo_bb;        /* `redo` target (body_bb) */
  int exit_bb;        /* `break` target */
  int want_val;       /* 1 if break carries an exit_bb value */
  Repr res_r;         /* exit_bb block param Repr */
  int next_want_val;  /* 0: discard, 1: coerce to next_r (map), 2: truthy -> bool (filter/pred) */
  Repr next_r;        /* step_bb block param Repr when next_want_val != 0 */
  int exc_depth;
  int rescue_depth;
  int ensure_active;
} LirLoop;

typedef struct {
  Compiler *c;
  const NodeTable *nt;
  Scope *scope;
  LirFunc *fn;
  int cur_bb;
  int cur_unwind_bb;
  int exc_depth;
  int rescue_depth;
  int in_ensure_body;
  int ensure_active;
  int ensure_bb;
  int ensure_want_val;
  Repr ensure_norm_r;
  int ensure_exc_base;
  int ensure_rescue_base;
  int failed;
  const char *reason;
  char detail[96];
  Repr iter_hint;
  LirLoop loops[LIR_MAX_LOOP_DEPTH];
  int loop_depth;
} LirBuild;

static int lir_add_block(LirBuild *b) {
  int bb = lir_new_block(b->fn);
  b->fn->blocks[bb].unwind_bb = b->cur_unwind_bb;
  return bb;
}

static int lir_fail(LirBuild *b, const char *reason) {
  if (!b->failed) {
    b->failed = 1;
    b->reason = reason ? reason : "unsupported";
    b->detail[0] = '\0';
  }
  return -1;
}

static int lir_fail_d(LirBuild *b, const char *reason, const char *detail) {
  if (!b->failed) {
    b->failed = 1;
    b->reason = reason ? reason : "unsupported";
    snprintf(b->detail, sizeof b->detail, "%s", detail ? detail : "");
  }
  return -1;
}

static TyKind lir_single_arg_kind(const void *ud, int k) {
  return k == 0 ? *(const TyKind *)ud : TY_UNKNOWN;
}

static int lir_terminated(const LirBuild *b) {
  return b->fn->blocks[b->cur_bb].term.kind != LIR_TERM_NONE;
}

static void lir_set_jmp(LirBuild *b, int target, const int *args, int nargs, int node) {
  LirTerm *t = &b->fn->blocks[b->cur_bb].term;
  t->kind = LIR_TERM_JMP;
  lir_edge_set(&t->edge, target, args, nargs);
  t->node = node;
}

static void lir_set_jmp1(LirBuild *b, int target, int arg, int node) {
  if (arg >= 0) lir_set_jmp(b, target, &arg, 1, node);
  else lir_set_jmp(b, target, NULL, 0, node);
}

static void lir_set_branch(LirBuild *b, int cond, int then_bb, int else_bb, int node) {
  LirTerm *t = &b->fn->blocks[b->cur_bb].term;
  t->kind = LIR_TERM_BRANCH;
  t->cond = cond;
  lir_edge_set(&t->edge, then_bb, NULL, 0);
  lir_edge_set(&t->else_edge, else_bb, NULL, 0);
  t->node = node;
}

static void lir_set_ret(LirBuild *b, int val, int node) {
  LirTerm *t = &b->fn->blocks[b->cur_bb].term;
  t->kind = (val >= 0) ? LIR_TERM_RET : LIR_TERM_RET_VOID;
  t->ret_val = val;
  t->node = node;
}

static void lir_set_try(LirBuild *b, int try_bb, int catch_bb, int node) {
  LirTerm *t = &b->fn->blocks[b->cur_bb].term;
  t->kind = LIR_TERM_TRY;
  lir_edge_set(&t->edge, try_bb, NULL, 0);
  lir_edge_set(&t->else_edge, catch_bb, NULL, 0);
  t->node = node;
}

static void lir_set_reraise(LirBuild *b, int saved_exc, int node) {
  LirTerm *t = &b->fn->blocks[b->cur_bb].term;
  t->kind = LIR_TERM_RERAISE;
  t->ret_val = saved_exc;
  t->node = node;
}

static void lir_set_unreachable(LirBuild *b, int node) {
  LirTerm *t = &b->fn->blocks[b->cur_bb].term;
  t->kind = LIR_TERM_UNREACHABLE;
  t->node = node;
}

/* ---- Layer 1 Repr Preservation Helpers ---- */

/* Preserve Layer 1 Repr fields intact; promote TY_NIL storage (which has
   no dedicated C value type) to RK_BOXED and mark single-face TY_STRING
   values as handle=1 (sp_String *) so LIR_BOX/LIR_UNBOX match emitted C. */
static Repr lir_val_repr(Repr r) {
  if (r.as_ty == TY_NIL) r.kind = RK_BOXED;
  if (r.as_ty == TY_STRING && r.kind == RK_PTR) r.handle = 1;
  return r;
}

static Repr lir_opt_repr(const Compiler *c, TyKind t) {
  Repr r = repr_storage(c, t);
  r.kind = RK_OPT;
  r.may_nil = 1;
  return r;
}

static int lir_supported_repr(Compiler *c, Repr r) {
  if (r.big) return 0;
  TyKind t = r.as_ty;
  ReprKind rk = (ReprKind)r.kind;
  if (rk == RK_BOXED || t == TY_POLY || t == TY_NIL) return 1;
  if (rk == RK_OPT) return t == TY_INT || t == TY_FLOAT;
  if (rk == RK_SCALAR) return t == TY_INT || t == TY_FLOAT || t == TY_BOOL || t == TY_SYMBOL;
  if (rk == RK_PTR) {
    if (t == TY_STRING) return 1;
    if (t == TY_INT_ARRAY || t == TY_FLOAT_ARRAY || t == TY_STR_ARRAY || t == TY_POLY_ARRAY ||
        t == TY_INT_ARRAY_ARRAY || t == TY_FLOAT_ARRAY_ARRAY) return 1;
    if (ty_is_obj_array(t) && comp_class_is_plain_heap_obj(c, ty_obj_array_class(t))) return 1;
    if (t == TY_STR_INT_HASH || t == TY_STR_STR_HASH || t == TY_INT_INT_HASH ||
        t == TY_INT_STR_HASH || t == TY_STR_POLY_HASH || t == TY_POLY_POLY_HASH)
      return 1;
    if (ty_is_object(t) && comp_class_is_plain_heap_obj(c, ty_object_class(t)))
      return 1;
  }
  return 0;
}

static int lir_new_val_ty(LirBuild *b, TyKind t) {
  return lir_new_val(b->fn, lir_val_repr(repr_storage(b->c, t)));
}

static int lower_coerce(LirBuild *b, int vid, Repr want, int node);
static int lower_const_nil_as(LirBuild *b, Repr r, int node);

static int lir_negate_bool(LirBuild *b, int cond, int node) {
  int d = lir_new_val_ty(b, TY_BOOL);
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_UNOP, d, node);
  in->u.unop = LUN_NOT;
  in->a = cond;
  return d;
}

static int lir_merge_param(LirBuild *b, int id, int want_val, int merge_bb, Repr *out_r) {
  Repr r = lir_val_repr(repr_storage(b->c, TY_POLY));
  if (want_val) {
    Repr nr = repr_of(b->c, id);
    if (nr.as_ty == TY_UNKNOWN && nr.kind == RK_NONE) {
      memset(out_r, 0, sizeof *out_r);
      return -1;
    }
    r = lir_val_repr(nr);
    if (!lir_supported_repr(b->c, r)) return lir_fail(b, "merge-repr");
  }
  *out_r = r;
  return want_val ? lir_block_add_param(b->fn, merge_bb, r) : -1;
}

static void lir_jmp_merge(LirBuild *b, int merge_bb, int val, int want_val, Repr res_r, int node) {
  int ev = -1;
  if (want_val) {
    if (res_r.kind == RK_NONE) { lir_fail(b, "merge-none"); return; }
    ev = val >= 0 ? lower_coerce(b, val, res_r, node) : lower_const_nil_as(b, res_r, node);
    if (b->failed) return;
  }
  lir_set_jmp1(b, merge_bb, ev, node);
}

static int lower_coerce(LirBuild *b, int vid, Repr want, int node) {
  if (b->failed || vid < 0) return -1;
  want = lir_val_repr(want);
  Repr have = b->fn->vals[vid].repr;
  if (have.as_ty == want.as_ty && have.kind == want.kind) return vid;
  if (have.kind == RK_BOXED && want.kind == RK_BOXED) return vid;

  if (want.kind == RK_BOXED) {
    int d = lir_new_val(b->fn, want);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_BOX, d, node);
    in->a = vid;
    return d;
  }
  if (have.kind == RK_BOXED) {
    if (!lir_supported_repr(b->c, want)) return lir_fail(b, "unbox-repr");
    if (have.as_ty == TY_NIL && (want.kind == RK_OPT || want.kind == RK_PTR || want.as_ty == TY_SYMBOL))
      return lower_const_nil_as(b, want, node);
    if (want.kind == RK_PTR || want.as_ty == TY_SYMBOL) want.may_nil = 1;
    int d = lir_new_val(b->fn, want);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_UNBOX, d, node);
    in->a = vid;
    in->u.ty = want.as_ty;
    return d;
  }
  if (have.as_ty == TY_INT && have.kind == RK_SCALAR &&
      want.as_ty == TY_FLOAT && want.kind == RK_SCALAR) {
    int d = lir_new_val(b->fn, want);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_INT_TO_FLOAT, d, node);
    in->a = vid;
    return d;
  }
  if (have.as_ty == want.as_ty && have.kind == RK_SCALAR && want.kind == RK_OPT) {
    int d = lir_new_val(b->fn, want);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OPT_WRAP, d, node);
    in->a = vid;
    return d;
  }
  if (have.as_ty == want.as_ty && have.kind == RK_OPT && want.kind == RK_SCALAR) {
    int d = lir_new_val(b->fn, want);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OPT_UNWRAP, d, node);
    in->a = vid;
    return d;
  }
  if (have.as_ty == TY_INT && have.kind == RK_SCALAR &&
      want.as_ty == TY_FLOAT && want.kind == RK_OPT) {
    int fv = lower_coerce(b, vid, repr_storage(b->c, TY_FLOAT), node);
    return lower_coerce(b, fv, want, node);
  }
  if (have.kind == RK_PTR && want.kind == RK_PTR &&
      ty_is_object(have.as_ty) && ty_is_object(want.as_ty)) {
    int hcid = ty_object_class(have.as_ty);
    int wcid = ty_object_class(want.as_ty);
    if (is_descendant(b->c, hcid, wcid) &&
        comp_class_is_plain_heap_obj(b->c, hcid) && !class_is_builtin_reopen(b->c, hcid) &&
        comp_class_is_plain_heap_obj(b->c, wcid) && !class_is_builtin_reopen(b->c, wcid)) {
      Repr dst_r = want;
      if (!b->fn->vals[vid].non_null && have.may_nil) dst_r.may_nil = 1;
      int d = lir_new_val(b->fn, dst_r);
      b->fn->vals[d].non_null = b->fn->vals[vid].non_null;
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OBJ_CAST, d, node);
      in->a = vid;
      return d;
    }
  }
  return lir_fail(b, "coerce");
}

static int lower_truthy(LirBuild *b, int vid, int node) {
  if (b->failed || vid < 0) return -1;
  Repr r = b->fn->vals[vid].repr;
  if (r.as_ty == TY_BOOL && r.kind == RK_SCALAR) return vid;
  int d = lir_new_val_ty(b, TY_BOOL);
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_TRUTHY, d, node);
  in->a = vid;
  return d;
}

static int lower_is_nil(LirBuild *b, int vid, int node) {
  if (b->failed || vid < 0) return -1;
  int d = lir_new_val_ty(b, TY_BOOL);
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_IS_NIL, d, node);
  in->a = vid;
  return d;
}

static int lower_const_nil_as(LirBuild *b, Repr r, int node) {
  r = lir_val_repr(r);
  if (r.kind != RK_BOXED && r.kind != RK_OPT && r.kind != RK_PTR && r.as_ty != TY_SYMBOL)
    return lir_fail(b, "nil-repr");
  r.may_nil = 1;
  int d = lir_new_val(b->fn, r);
  lir_emit(b->fn, b->cur_bb, LIR_CONST_NIL, d, node);
  return d;
}

static int lower_const_default_as(LirBuild *b, Repr r, int node) {
  r = lir_val_repr(r);
  if (r.kind == RK_SCALAR) {
    if (r.as_ty == TY_INT) {
      int d = lir_new_val(b->fn, r);
      lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, d, node)->u.i = 0;
      return d;
    }
    if (r.as_ty == TY_FLOAT) {
      int d = lir_new_val(b->fn, r);
      lir_emit(b->fn, b->cur_bb, LIR_CONST_FLOAT, d, node)->u.f = 0.0;
      return d;
    }
    if (r.as_ty == TY_BOOL) {
      int d = lir_new_val(b->fn, r);
      lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, d, node)->u.i = 0;
      return d;
    }
  }
  return lower_const_nil_as(b, r, node);
}

static int lir_val_may_be_nil(const LirFunc *fn, int vid, int recv_non_nil);

/* Query Layer 1 cplan_implied_target + cplan_root_method for an implied call
   (`===`, op-assign, index-op-write `[]`/`[]=`, or `!=` delegating to `==`)
   without string class names or cplan_builtin_overridden. */
static int lir_class_implied_override(Compiler *c, int site, int op_node, int core, const char *nm) {
  const char *cls_nm = core_class_name(core);
  const char *owner = cls_nm ? builtin_method_owner(cls_nm, nm) : NULL;
  int own_builtin = (owner && builtin_core_class_slot(owner) == core);
  int cid = comp_core_class(c, core);
  if (cid >= 0) {
    MethodLookup ml = { .def_class = -1 };
    int mi = cplan_implied_target(c, site, op_node, cid, nm, 0, &ml);
    if (ml.kind == ML_NONE && ml.why == MLW_RECORD) return 1;
    if (mi >= 0) {
      if (ml.def_class == cid || c->scopes[mi].is_prepend_copy || !own_builtin)
        return 1;
    }
  }
  /* Even when the leaf class itself was not reopened (cid < 0), walk its
     builtin ancestor chain (Numeric/Comparable/Object/Kernel/BasicObject)
     whenever the leaf class does not own the builtin method itself. */
  if (!own_builtin && cls_nm && cplan_root_method(c, site, cls_nm, nm, NULL) >= 0)
    return 1;
  return 0;
}

static int lir_implied_has_user(Compiler *c, int site, int op_node, TyKind t, const char *nm) {
  if (t == TY_BOOL) {
    return lir_class_implied_override(c, site, op_node, CORE_TRUECLASS, nm) ||
           lir_class_implied_override(c, site, op_node, CORE_FALSECLASS, nm);
  }
  int core = core_of_type(t);
  return core >= 0 && lir_class_implied_override(c, site, op_node, core, nm);
}

static int lir_coerce_elem(LirBuild *b, int vid, TyKind et, int node) {
  if (b->failed || vid < 0) return -1;
  Repr vr = b->fn->vals[vid].repr;
  if (et == TY_POLY) return lower_coerce(b, vid, repr_storage(b->c, TY_POLY), node);
  if (et == TY_INT || et == TY_FLOAT) {
    if (vr.as_ty == et && vr.kind == RK_OPT) return vid;
    if (vr.as_ty == TY_NIL) return lower_const_nil_as(b, lir_opt_repr(b->c, et), node);
    return lower_coerce(b, vid, repr_storage(b->c, et), node);
  }
  if (et == TY_STRING) return lower_coerce(b, vid, repr_storage(b->c, TY_STRING), node);
  if (et == TY_INT_ARRAY || et == TY_FLOAT_ARRAY || ty_is_object(et))
    return lower_coerce(b, vid, repr_storage(b->c, et), node);
  return lir_fail(b, "elem-coerce");
}

static void lir_array_push(LirBuild *b, int node, int array, int value, const char *selector) {
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_PUSH, -1, node);
  in->a = array; in->b = value; in->u.nil_msg = selector;
}

static int lir_hash_key_ok(const LirFunc *fn, int kv, TyKind kt) {
  Repr r = fn->vals[kv].repr;
  if (kt == TY_POLY) return 1;
  if (kt == TY_STRING) return r.as_ty == TY_STRING && r.kind == RK_PTR;
  if (kt == TY_INT) return r.as_ty == TY_INT && r.kind == RK_SCALAR;
  return 0;
}

static int lower_expr(LirBuild *b, int id, int want_val);

static int lower_val(LirBuild *b, int id) {
  int v = lower_expr(b, id, 1);
  if (!b->failed && !lir_terminated(b) && v < 0) return lir_fail(b, "missing-val");
  return v;
}

static int lower_empty_container_hint(LirBuild *b, int id, Repr hint);

static int lower_stmts_hint(LirBuild *b, int stmts_id, int want_val, Repr hint) {
  if (stmts_id < 0)
    return want_val ? lower_const_nil_as(b, repr_storage(b->c, TY_POLY), -1) : -1;
  if (nt_kind(b->nt, stmts_id) != NK_StatementsNode) {
    if (want_val) {
      int hv = lower_empty_container_hint(b, stmts_id, hint);
      if (hv >= 0) return hv;
    }
    return lower_expr(b, stmts_id, want_val);
  }
  int n = 0;
  const int *body = nt_arr(b->nt, stmts_id, "body", &n);
  if (n == 0)
    return want_val ? lower_const_nil_as(b, repr_storage(b->c, TY_POLY), stmts_id) : -1;
  int last = -1;
  for (int i = 0; i < n; i++) {
    if (b->failed || lir_terminated(b)) break;
    if (want_val && i == n - 1) {
      int hv = lower_empty_container_hint(b, body[i], hint);
      last = (hv >= 0) ? hv : lower_expr(b, body[i], 1);
    }
    else {
      last = lower_expr(b, body[i], 0);
    }
  }
  return last;
}

static int lower_stmts(LirBuild *b, int stmts_id, int want_val) {
  Repr none;
  memset(&none, 0, sizeof none);
  none.ty = none.as_ty = TY_UNKNOWN;
  none.kind = RK_NONE;
  return lower_stmts_hint(b, stmts_id, want_val, none);
}

/* ---- Unified HolderRef -> Frozen Method-Local LirSlotDesc Resolution ---- */

static int lir_snapshot_slot(LirBuild *b, int id, Repr *slot_repr) {
  HolderRef h;
  if (!holder_of_node(b->c, id, &h)) return -1;
  Repr r = lir_val_repr(h.r);
  if (!lir_supported_repr(b->c, r)) return -1;

  LirSlotDesc desc;
  memset(&desc, 0, sizeof desc);
  desc.kind = h.kind;
  desc.cid = -1;
  desc.idx = -1;
  desc.ivar_nilbit_idx = -1;
  desc.ty = r.as_ty;
  desc.is_opt = (unsigned char)(r.kind == RK_OPT);
  desc.repr = r;

  char cbuf[256], mk[320], gdef[256];
  Buf fg = {0};
  const char *mark_p = NULL;
  if (h.kind == HK_LOCAL) {
    if (!h.lv || h.lv->is_cell) return -1;
    int idx = (int)(h.lv - b->scope->locals);
    if (idx < 0 || idx >= b->scope->nlocals) return -1;
    desc.idx = idx;
    snprintf(cbuf, sizeof cbuf, "lv_%s", rename_local(b->scope->locals[idx].name));
    desc.c_name = cbuf;
    desc.debug_name = b->scope->locals[idx].name;
  }
  else if (h.kind == HK_IVAR) {
    if (h.cls_slot || !b->fn->abi.takes_self ||
        (b->fn->abi.self_kind != SA_SELF_PTR && b->fn->abi.self_kind != SA_SELF_VOBJ) ||
        h.cid != b->scope->class_id || h.cid < 0 || h.idx < 0) return -1;
    if (class_is_builtin_reopen(b->c, h.cid)) return -1;
    if (b->fn->abi.self_kind == SA_SELF_PTR && !comp_class_is_plain_heap_obj(b->c, h.cid)) return -1;
    ClassInfo *ci = &b->c->classes[h.cid];
    if (h.idx >= ci->nivars || ((ci->is_struct || ci->is_data) && h.idx < ci->nmembers)) return -1;
    if (ci->ivars[h.idx] && class_ivar_pinned(ci, ci->ivars[h.idx])) return -1;
    const char *sd = b->fn->abi.self_deref ? b->fn->abi.self_deref : "->";
    desc.cid = h.cid;
    desc.idx = h.idx;
    snprintf(cbuf, sizeof cbuf, "self%siv_%s", sd, iv_c(ci->ivars[h.idx] + 1));
    desc.c_name = cbuf;
    desc.debug_name = ci->ivars[h.idx];
    if (desc.is_opt) desc.ivar_nilbit_idx = ivar_nilbit_index(b->c, h.cid, h.idx);
    if (b->fn->abi.self_kind == SA_SELF_PTR) {
      emit_frozen_obj_guard(b->c, h.cid, "self", &fg);
      desc.frozen_guard = (fg.p && fg.p[0]) ? fg.p : NULL;
      mark_p = ci->ivars[h.idx] ? ivar_set_mark(b->c, h.cid, ci->ivars[h.idx], "self", sd, mk, sizeof mk) : NULL;
      desc.ivar_mark = (char *)mark_p;
    }
  }
  else if (h.kind == HK_GVAR) {
    if (!h.lv || !h.lv->name || h.runtime_owned || strlen(h.lv->name) >= LIR_MAX_C_NAME_LEN) return -1;
    int idx = (int)(h.lv - b->c->gvars);
    if (idx < 0 || idx >= b->c->ngvars) return -1;
    desc.idx = idx;
    snprintf(cbuf, sizeof cbuf, "gv_%s", b->c->gvars[idx].name);
    desc.c_name = cbuf;
    desc.debug_name = b->c->gvars[idx].name;
    char gn[256];
    snprintf(gn, sizeof gn, "$%s", b->c->gvars[idx].name);
    if (gvar_defined_probed(b->c, gn)) {
      snprintf(gdef, sizeof gdef, "gvdef_%s", b->c->gvars[idx].name);
      desc.gvar_def_flag = gdef;
    }
  }
  else if (h.kind == HK_CONST) {
    if (!h.lv || h.lv->type == TY_UNKNOWN || ty_is_nil_or_void(h.lv->type) ||
        h.lv->init_guarded || const_has_flag(h.lv) || const_alias_reads_as_class(b->c, id) ||
        const_read_raises(b->c, id) || !an_const_effect_runs_nothing(an_const_read_effect(b->c, id)) ||
        cg_const_pruned(b->c, (int)(h.lv - b->c->consts)) || h.r.big)
      return -1;
    if (h.r.as_ty == TY_STRING && !h.r.handle) return -1;
    const char *nm = const_key_at(b->c, id);
    if (!nm || strlen(nm) >= LIR_MAX_C_NAME_LEN) return -1;
    desc.idx = 0;
    snprintf(cbuf, sizeof cbuf, "cst_%s", nm);
    desc.c_name = cbuf;
    desc.debug_name = nm;
  }
  else {
    return -1;
  }

  int sid = lir_add_slot(b->fn, &desc);
  free(fg.p);
  if (mark_p && mark_p != mk) free((void *)mark_p);
  *slot_repr = r;
  return sid;
}

static int lir_snapshot_local_by_name(LirBuild *b, const char *name, Repr *slot_repr) {
  if (!name || !b->scope) return -1;
  LocalVar *lv = scope_local(b->scope, name);
  if (!lv || lv->is_cell || lv->type == TY_UNKNOWN || ty_is_nil_or_void(lv->type))
    return -1;
  Repr raw = repr_of_slot(b->c, lv);
  if (raw.big || (raw.as_ty == TY_STRING && !raw.handle)) return -1;
  Repr r = lir_val_repr(raw);
  if (!lir_supported_repr(b->c, r)) return -1;
  int idx = (int)(lv - b->scope->locals);
  if (idx < 0 || idx >= b->scope->nlocals) return -1;
  char cbuf[256];
  snprintf(cbuf, sizeof cbuf, "lv_%s", rename_local(lv->name));
  LirSlotDesc desc;
  memset(&desc, 0, sizeof desc);
  desc.kind = HK_LOCAL;
  desc.cid = -1;
  desc.idx = idx;
  desc.ivar_nilbit_idx = -1;
  desc.ty = r.as_ty;
  desc.is_opt = (unsigned char)(r.kind == RK_OPT);
  desc.repr = r;
  desc.c_name = cbuf;
  desc.debug_name = lv->name;
  int sid = lir_add_slot(b->fn, &desc);
  if (slot_repr) *slot_repr = r;
  return sid;
}

static void lir_emit_loop_poll(LirBuild *b, int pnode) {
  unsigned char pf = 0;
  if (g_uses_threads) pf |= LIR_POLL_THREADS;
  if (g_uses_finalizers) pf |= LIR_POLL_FINALIZERS;
  if (sig_polls() && !poll_in_pure(b->c, pnode)) pf |= LIR_POLL_SIGNALS;
  LirInst *poll = lir_emit(b->fn, b->cur_bb, LIR_LOOP_POLL, -1, pnode);
  poll->u.poll_flags = pf;
}

static int lir_snapshot_callee(LirBuild *b, int mi, int self_cls_id) {
  Scope *cal = &b->c->scopes[mi];
  ScopeAbi cabi = repr_scope_abi(b->c, mi);
  LirCalleeDesc cd;
  memset(&cd, 0, sizeof cd);
  cd.mi = mi;
  cd.c_name = (char *)mc_method(b->c, cal);
  cd.abi = cabi;
  cd.self_ty = cal->class_id >= 0 ? ty_object(cal->class_id) : TY_UNKNOWN;
  cd.self_cls_id = cabi.takes_self_cls ? self_cls_id : -1;
  cd.nparams = cal->nparams;
  Repr *prs = cal->nparams > 0 ? sp_xcalloc((size_t)cal->nparams, sizeof(Repr)) : NULL;
  for (int k = 0; k < cal->nparams; k++) {
    const LocalVar *plv = cal->pnames[k] ? scope_local(cal, cal->pnames[k]) : NULL;
    prs[k] = plv ? lir_val_repr(repr_of_slot(b->c, plv)) : repr_storage(b->c, TY_POLY);
  }
  cd.param_reprs = prs;
  int id = lir_add_callee(b->fn, &cd);
  free(prs);
  return id;
}

static int lir_snapshot_ctor(LirBuild *b, int cid, int initm) {
  LirCtorDesc ct;
  memset(&ct, 0, sizeof ct);
  ct.cid = cid;
  ct.initm = initm;
  char cname[256];
  snprintf(cname, sizeof cname, "sp_%s_new", b->c->classes[cid].c_name);
  ct.c_name = cname;
  ct.obj_ty = ty_object(cid);
  Scope *isc = initm >= 0 ? &b->c->scopes[initm] : NULL;
  ct.nparams = isc ? isc->nparams : 0;
  Repr *prs = ct.nparams > 0 ? sp_xcalloc((size_t)ct.nparams, sizeof(Repr)) : NULL;
  for (int k = 0; k < ct.nparams; k++) {
    const LocalVar *plv = isc->pnames[k] ? scope_local(isc, isc->pnames[k]) : NULL;
    prs[k] = plv ? lir_val_repr(repr_of_slot(b->c, plv)) : repr_storage(b->c, TY_POLY);
  }
  ct.param_reprs = prs;
  int id = lir_add_ctor(b->fn, &ct);
  free(prs);
  return id;
}

static int lir_snapshot_field(LirBuild *b, const CplanAttrAccess *aa, Repr field_r) {
  char fbuf[LIR_MAX_C_NAME_LEN + 8], mbuf[LIR_MAX_C_NAME_LEN + 16];
  const char *ivn = iv_c(aa->ivar_name + 1);
  if (strlen(ivn) >= LIR_MAX_C_NAME_LEN) return -1;
  snprintf(fbuf, sizeof fbuf, "iv_%s", ivn);
  if (aa->needs_set_mark) snprintf(mbuf, sizeof mbuf, "_sp_set_%s", ivn);
  LirFieldDesc desc;
  memset(&desc, 0, sizeof desc);
  desc.recv_cid = aa->recv_cid;
  desc.ivar_idx = aa->ivar_idx;
  desc.obj_ty = ty_object(aa->recv_cid);
  desc.repr = field_r;
  desc.ivar_nilbit_idx = aa->has_nilbit ? ivar_nilbit_index(b->c, aa->owner_cid, aa->ivar_idx) : -1;
  if (aa->has_nilbit && desc.ivar_nilbit_idx < 0) return -1;
  desc.is_opt = aa->has_nilbit;
  desc.check_frozen = aa->check_frozen;
  desc.has_dyn_cls = aa->has_dyn_cls;
  desc.c_field = fbuf;
  desc.c_mark_field = aa->needs_set_mark ? mbuf : NULL;
  desc.ruby_cls_name = class_ruby_name(b->c, aa->recv_cid) ? class_ruby_name(b->c, aa->recv_cid)
                                                           : b->c->classes[aa->recv_cid].name;
  return lir_add_field(b->fn, &desc);
}

static int lower_slot_read(LirBuild *b, int id) {
  Repr sr;
  int sid = lir_snapshot_slot(b, id, &sr);
  if (sid < 0) return lir_fail(b, "slot-read");
  int d = lir_new_val(b->fn, sr);
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_LOAD_SLOT, d, id);
  in->u.slot_id = sid;
  return d;
}

static int lower_slot_write(LirBuild *b, int id, int val) {
  Repr sr;
  int sid = lir_snapshot_slot(b, id, &sr);
  if (sid < 0) return lir_fail(b, "slot-write");
  if (b->fn->slots[sid].kind == HK_IVAR && b->fn->abi.self_kind == SA_SELF_VOBJ)
    return lir_fail(b, "vobj-ivar-write");
  int cv = lower_coerce(b, val, sr, id);
  if (b->failed) return -1;
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_STORE_SLOT, -1, id);
  in->u.slot_id = sid;
  in->a = cv;
  return val;
}

static int lir_self_repr(Compiler *c, const Scope *s, ScopeAbi abi, Repr *out, int *non_null_out) {
  if (!abi.takes_self) return 0;
  *non_null_out = 0;
  switch (abi.self_kind) {
    case SA_SELF_PTR:
      if (!s || s->class_id < 0 || !comp_class_is_plain_heap_obj(c, s->class_id) ||
          class_is_builtin_reopen(c, s->class_id))
        return 0;
      *out = lir_val_repr(repr_storage(c, ty_object(s->class_id)));
      *non_null_out = 1;
      return 1;
    case SA_SELF_STRBUF:
      *out = lir_val_repr(repr_storage(c, TY_STRING));
      *non_null_out = 1;
      return 1;
    case SA_SELF_INT:
      *out = lir_val_repr(repr_storage(c, TY_INT));
      return 1;
    case SA_SELF_FLOAT:
      *out = lir_val_repr(repr_storage(c, TY_FLOAT));
      return 1;
    case SA_SELF_SYM:
      *out = lir_val_repr(repr_storage(c, TY_SYMBOL));
      *non_null_out = 1;
      return 1;
    case SA_SELF_BOOL:
      *out = lir_val_repr(repr_storage(c, TY_BOOL));
      return 1;
    case SA_SELF_BOXED:
      *out = lir_val_repr(repr_storage(c, TY_POLY));
      return 1;
    default:
      return 0;
  }
}

static int lir_lower_self(LirBuild *b, int id) {
  if (!b->fn->abi.takes_self) return lir_fail(b, "self-kind");
  if (b->fn->abi.self_kind == SA_SELF_NIL)
    return lower_const_nil_as(b, repr_storage(b->c, TY_NIL), id);
  Repr sr;
  int nn = 0;
  if (!lir_self_repr(b->c, b->scope, b->fn->abi, &sr, &nn))
    return lir_fail(b, "self-kind");
  int d = lir_new_val(b->fn, sr);
  if (nn) b->fn->vals[d].non_null = 1;
  lir_emit(b->fn, b->cur_bb, LIR_LOAD_SELF, d, id);
  return d;
}

/* ---- BuiltinOp Row -> LIR Primitive Lowering ---- */

static int lir_prim_to_binop(BopPrim p, LirBinOp *out) {
  switch (p) {
    case BP_ADD:  *out = LBIN_ADD;  return 1;
    case BP_SUB:  *out = LBIN_SUB;  return 1;
    case BP_MUL:  *out = LBIN_MUL;  return 1;
    case BP_DIV:  *out = LBIN_DIV;  return 1;
    case BP_MOD:  *out = LBIN_MOD;  return 1;
    case BP_BAND: *out = LBIN_BAND; return 1;
    case BP_BOR:  *out = LBIN_BOR;  return 1;
    case BP_BXOR: *out = LBIN_BXOR; return 1;
    case BP_SHL:  *out = LBIN_SHL;  return 1;
    case BP_SHR:  *out = LBIN_SHR;  return 1;
    case BP_EQ:   *out = LBIN_EQ;   return 1;
    case BP_NE:   *out = LBIN_NE;   return 1;
    case BP_LT:   *out = LBIN_LT;   return 1;
    case BP_LE:   *out = LBIN_LE;   return 1;
    case BP_GT:   *out = LBIN_GT;   return 1;
    case BP_GE:   *out = LBIN_GE;   return 1;
    default: return 0;
  }
}

/* Only after all operands have run and the receiver and integer shapes are proven. */
static int lower_index_int(LirBuild *b, int vid, int node) {
  if (b->fn->vals[vid].repr.kind == RK_SCALAR) return vid;
  int d = lir_new_val_ty(b, TY_INT);
  lir_emit(b->fn, b->cur_bb, LIR_INDEX_INT, d, node)->a = vid;
  return d;
}

static int lower_opt_unwrap_recv(LirBuild *b, int vid, const char *op_nm, int node) {
  if (b->failed || vid < 0) return -1;
  Repr sr = b->fn->vals[vid].repr;
  if (sr.kind != RK_OPT) return vid;
  int d = lir_new_val_ty(b, sr.as_ty);
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OPT_UNWRAP, d, node);
  in->a = vid;
  in->u.nil_msg = op_nm;
  return d;
}

static int emit_lir_call_op(LirBuild *b, int id, const BuiltinOp *row, const char *nil_msg,
                            int rv, int arg0, Repr ret_r, unsigned char opt) {
  int d = (ret_r.kind == RK_NONE) ? -1 : lir_new_val(b->fn, lir_val_repr(ret_r));
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_OP, d, id);
  in->u.bop.row = row;
  in->u.bop.nil_msg = nil_msg ? nil_msg : (row ? row->name : NULL);
  in->u.bop.opt = opt;
  in->a = rv;
  in->b = arg0;
  return d;
}

static int lower_scalar_binop(LirBuild *b, int id, LirBinOp bop, const char *nm,
                              const BuiltinOp *row, int lv, int rv) {
  if (b->failed || lv < 0 || rv < 0 || !nm) return -1;
  Repr lr = b->fn->vals[lv].repr, rr = b->fn->vals[rv].repr;
  int is_eq = (bop == LBIN_EQ || bop == LBIN_NE);
  int is_ord = (bop == LBIN_LT || bop == LBIN_LE || bop == LBIN_GT || bop == LBIN_GE);
  int is_cmp = is_eq || is_ord;
  int is_bit = (bop == LBIN_BAND || bop == LBIN_BOR || bop == LBIN_BXOR ||
                bop == LBIN_SHL || bop == LBIN_SHR);

  /* BasicObject#!= delegates to `==` in Ruby: if a program defines `==` on the
     receiver's class (or NilClass when nullable), decline `!=`. All other written
     call overrides were already resolved by cplan_user() + cplan_nil_lookup(). */
  if (bop == LBIN_NE) {
    if (lir_implied_has_user(b->c, id, -1, lr.as_ty, "=="))
      return lir_fail(b, "ne-eq-override");
    if (lir_val_may_be_nil(b->fn, lv, 0) && cplan_nil_lookup(b->c, id, "==").mi >= 0)
      return lir_fail(b, "nil-ne-eq-override");
  }

  if (is_eq && (lr.kind == RK_OPT || rr.kind == RK_OPT)) {
    if (lr.as_ty == rr.as_ty && (lr.as_ty == TY_INT || lr.as_ty == TY_FLOAT) &&
        (lr.kind == RK_SCALAR || lr.kind == RK_OPT) &&
        (rr.kind == RK_SCALAR || rr.kind == RK_OPT)) {
      int d = lir_new_val_ty(b, TY_BOOL);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_BINOP, d, id);
      in->u.binop = bop;
      in->a = lv; in->b = rv;
      return d;
    }
    return lir_fail(b, "opt-eq");
  }
  if (is_ord && rr.kind == RK_OPT) return lir_fail(b, "opt-ord-rhs");
  if (lr.kind == RK_OPT) {
    lv = lower_opt_unwrap_recv(b, lv, nm, id);
    if (b->failed || lv < 0) return -1;
    lr = b->fn->vals[lv].repr;
  }
  if (rr.kind == RK_OPT) {
    if (lr.as_ty != rr.as_ty || is_bit) return lir_fail(b, "opt-rhs");
    rv = lower_coerce(b, rv, repr_storage(b->c, rr.as_ty), id);
    if (b->failed || rv < 0) return -1;
    rr = b->fn->vals[rv].repr;
  }

  if (lr.as_ty == TY_STRING && rr.as_ty == TY_STRING && lr.kind == RK_PTR && rr.kind == RK_PTR) {
    if (bop == LBIN_ADD) {
      const BuiltinOp *srow = row && row->prim == BP_STR_PLUS ? row : bop_find(TY_STRING, "+", 1, 0);
      if (!srow || srow->prim != BP_STR_PLUS) return lir_fail(b, "str-plus-row");
      int d = emit_lir_call_op(b, id, srow, nm, lv, rv, repr_storage(b->c, TY_STRING), 0);
      if (d >= 0) b->fn->vals[d].non_null = 1;
      return d;
    }
    if (is_eq) {
      int d = lir_new_val_ty(b, TY_BOOL);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_BINOP, d, id);
      in->u.binop = bop;
      in->a = lv; in->b = rv;
      return d;
    }
    return lir_fail(b, "str-binop");
  }
  if ((lr.as_ty == TY_BOOL && rr.as_ty == TY_BOOL) ||
      (lr.as_ty == TY_SYMBOL && rr.as_ty == TY_SYMBOL)) {
    if (!is_eq) return lir_fail(b, "bool-sym-binop");
    int d = lir_new_val_ty(b, TY_BOOL);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_BINOP, d, id);
    in->u.binop = bop;
    in->a = lv; in->b = rv;
    return d;
  }
  if (lr.as_ty == TY_INT && rr.as_ty == TY_INT && lr.kind == RK_SCALAR && rr.kind == RK_SCALAR) {
    if (!is_cmp) {
      Repr nr = repr_of(b->c, id);
      if (nr.as_ty != TY_INT || nr.big || nr.kind == RK_BOXED)
        return lir_fail(b, "int-wide");
    }
    int d = lir_new_val_ty(b, is_cmp ? TY_BOOL : TY_INT);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_BINOP, d, id);
    in->u.binop = bop;
    in->a = lv; in->b = rv;
    return d;
  }
  if (!is_bit &&
      (lr.as_ty == TY_INT || lr.as_ty == TY_FLOAT) &&
      (rr.as_ty == TY_INT || rr.as_ty == TY_FLOAT) &&
      lr.kind == RK_SCALAR && rr.kind == RK_SCALAR) {
    if (is_cmp && lr.as_ty != rr.as_ty) return lir_fail(b, "mixed-num-cmp");
    Repr fr = repr_storage(b->c, TY_FLOAT);
    int fl = (lr.as_ty == TY_FLOAT) ? lv : lower_coerce(b, lv, fr, id);
    int flr = (rr.as_ty == TY_FLOAT) ? rv : lower_coerce(b, rv, fr, id);
    if (b->failed) return -1;
    int d = lir_new_val_ty(b, is_cmp ? TY_BOOL : TY_FLOAT);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_BINOP, d, id);
    in->u.binop = bop;
    in->a = fl; in->b = flr;
    return d;
  }
  return lir_fail(b, "binop-types");
}

/* ---- Index ||= / &&= With Strict-SSA Block Parameters ---- */

static int lower_index_or_and_write(LirBuild *b, int id, int is_or, int want_val) {
  int recv_n = nt_ref(b->nt, id, "receiver");
  int args_n = nt_ref(b->nt, id, "arguments");
  int rhs_n  = nt_ref(b->nt, id, "value");
  if (recv_n < 0 || args_n < 0 || rhs_n < 0) return lir_fail(b, "index-opw-shape");
  int ac = 0;
  const int *av = nt_arr(b->nt, args_n, "arguments", &ac);
  if (ac != 1) return lir_fail(b, "index-opw-arity");

  int rv = lower_val(b, recv_n);
  if (b->failed || lir_terminated(b)) return -1;
  int kv = lower_val(b, av[0]);
  if (b->failed || lir_terminated(b)) return -1;

  Repr cr = b->fn->vals[rv].repr;
  if (cr.kind != RK_PTR) return lir_fail(b, "index-opw-recv");
  int is_arr = ty_is_array(cr.as_ty) || ty_is_obj_array(cr.as_ty);
  int is_hash = ty_is_hash(cr.as_ty);
  if (!is_arr && !is_hash) return lir_fail(b, "index-opw-recv");

  if (lir_implied_has_user(b->c, id, -1, cr.as_ty, "[]") ||
      lir_implied_has_user(b->c, id, -1, cr.as_ty, "[]="))
    return lir_fail(b, "index-opw-override");
  if (!b->fn->vals[rv].non_null) {
    if (cplan_has_method_missing(b->c, id, comp_core_class(b->c, CORE_NILCLASS), 0) ||
        cplan_nil_lookup(b->c, id, "[]").mi >= 0 ||
        cplan_nil_lookup(b->c, id, "[]=").mi >= 0)
      return lir_fail(b, "index-opw-nil");
  }

  TyKind vt;
  if (is_arr) {
    if (!lir_supported_repr(b->c, cr))
      return lir_fail(b, "index-opw-arr");
    if (b->fn->vals[kv].repr.as_ty != TY_INT || b->fn->vals[kv].repr.kind != RK_SCALAR)
      return lir_fail(b, "index-opw-idx");
    vt = ty_array_elem(cr.as_ty);
  }
  else {
    if (cr.as_ty != TY_STR_INT_HASH && cr.as_ty != TY_STR_STR_HASH &&
        cr.as_ty != TY_INT_INT_HASH && cr.as_ty != TY_INT_STR_HASH &&
        cr.as_ty != TY_STR_POLY_HASH && cr.as_ty != TY_POLY_POLY_HASH)
      return lir_fail(b, "index-opw-hash");
    if (prog_has_hash_default_block(b->c)) return lir_fail(b, "hash-default-block");
    TyKind kt = ty_hash_key(cr.as_ty);
    if (!lir_hash_key_ok(b->fn, kv, kt)) return lir_fail(b, "hash-key");
    if (kt == TY_POLY) kv = lower_coerce(b, kv, repr_storage(b->c, TY_POLY), av[0]);
    vt = ty_hash_val(cr.as_ty);
  }
  if (b->failed) return -1;

  int use_opt = (vt == TY_INT || vt == TY_FLOAT);
  Repr slot_r = use_opt ? lir_opt_repr(b->c, vt) : lir_val_repr(repr_storage(b->c, vt));
  if (!use_opt && (slot_r.kind == RK_PTR || slot_r.as_ty == TY_SYMBOL)) slot_r.may_nil = 1;
  int cur_val = lir_new_val(b->fn, slot_r);
  LirInst *get = lir_emit(b->fn, b->cur_bb, is_arr ? LIR_ARRAY_GET : LIR_HASH_GET, cur_val, id);
  get->a = rv; get->b = kv;
  get->u.get.opt = (unsigned char)use_opt;
  get->u.get.nil_msg = "[]";

  int tr = lower_truthy(b, cur_val, id);
  int cond = is_or ? lir_negate_bool(b, tr, id) : tr;

  int write_bb = lir_add_block(b);
  int keep_bb  = lir_add_block(b);
  int merge_bb = lir_add_block(b);

  Repr res_n = repr_of(b->c, id);
  Repr res_r = slot_r;
  if (want_val) {
    if (res_n.kind == RK_BOXED || res_n.as_ty == TY_POLY)
      res_r = repr_storage(b->c, TY_POLY);
    if (!lir_supported_repr(b->c, res_r)) return lir_fail(b, "index-opw-res");
  }
  int merge_v = want_val ? lir_block_add_param(b->fn, merge_bb, res_r) : -1;

  lir_set_branch(b, cond, write_bb, keep_bb, id);

  b->cur_bb = write_bb;
  int rhs_v = lower_expr(b, rhs_n, 1);
  if (b->failed) return -1;
  if (!lir_terminated(b)) {
    if (rhs_v < 0) return lir_fail(b, "index-opw-rhs");
    int store_v = lir_coerce_elem(b, rhs_v, vt, rhs_n);
    if (b->failed) return -1;
    LirInst *st = lir_emit(b->fn, b->cur_bb, is_arr ? LIR_ARRAY_SET : LIR_HASH_SET, -1, id);
    st->a = rv; st->b = kv; st->c_op = store_v;
    int edge_v = -1;
    if (want_val) {
      if (b->fn->vals[rhs_v].repr.as_ty == TY_INT && res_r.as_ty == TY_FLOAT)
        return lir_fail(b, "index-opw-num");
      edge_v = lower_coerce(b, rhs_v, res_r, id);
      if (b->failed) return -1;
    }
    lir_set_jmp1(b, merge_bb, edge_v, id);
  }

  b->cur_bb = keep_bb;
  int keep_v = -1;
  if (want_val) {
    keep_v = lower_coerce(b, cur_val, res_r, id);
    if (b->failed) return -1;
  }
  lir_set_jmp1(b, merge_bb, keep_v, id);

  b->cur_bb = merge_bb;
  return merge_v;
}

static int lower_index_op_write(LirBuild *b, int id, int want_val) {
  if (nt_safe_nav(b->nt, id)) return lir_fail(b, "index-opw-safe");
  int recv_n = nt_ref(b->nt, id, "receiver");
  int args_n = nt_ref(b->nt, id, "arguments");
  int rhs_n  = nt_ref(b->nt, id, "value");
  const char *op = nt_str(b->nt, id, "binary_operator");
  if (recv_n < 0 || args_n < 0 || rhs_n < 0 || !op) return lir_fail(b, "index-opw-shape");
  int ac = 0;
  const int *av = nt_arr(b->nt, args_n, "arguments", &ac);
  if (ac != 1) return lir_fail(b, "index-opw-arity");

  int rv = lower_val(b, recv_n);
  if (b->failed || lir_terminated(b)) return -1;
  int kv = lower_val(b, av[0]);
  if (b->failed || lir_terminated(b)) return -1;

  Repr cr = b->fn->vals[rv].repr;
  if (cr.kind != RK_PTR) return lir_fail(b, "index-opw-recv");
  int is_arr = ty_is_array(cr.as_ty) || ty_is_obj_array(cr.as_ty);
  int is_hash = ty_is_hash(cr.as_ty);
  if (!is_arr && !is_hash) return lir_fail(b, "index-opw-recv");

  if (lir_implied_has_user(b->c, id, -1, cr.as_ty, "[]") ||
      lir_implied_has_user(b->c, id, -1, cr.as_ty, "[]="))
    return lir_fail(b, "index-opw-override");
  if (!b->fn->vals[rv].non_null) {
    if (cplan_has_method_missing(b->c, id, comp_core_class(b->c, CORE_NILCLASS), 0) ||
        cplan_nil_lookup(b->c, id, "[]").mi >= 0 ||
        cplan_nil_lookup(b->c, id, "[]=").mi >= 0)
      return lir_fail(b, "index-opw-nil");
  }

  TyKind vt;
  if (is_arr) {
    if (!lir_supported_repr(b->c, cr)) return lir_fail(b, "index-opw-arr");
    if (b->fn->vals[kv].repr.as_ty != TY_INT || b->fn->vals[kv].repr.kind != RK_SCALAR)
      return lir_fail(b, "index-opw-idx");
    vt = ty_array_elem(cr.as_ty);
  }
  else {
    if (cr.as_ty != TY_STR_INT_HASH && cr.as_ty != TY_STR_STR_HASH &&
        cr.as_ty != TY_INT_INT_HASH && cr.as_ty != TY_INT_STR_HASH &&
        cr.as_ty != TY_STR_POLY_HASH && cr.as_ty != TY_POLY_POLY_HASH)
      return lir_fail(b, "index-opw-hash");
    if (prog_has_hash_default_block(b->c)) return lir_fail(b, "hash-default-block");
    TyKind kt = ty_hash_key(cr.as_ty);
    if (!lir_hash_key_ok(b->fn, kv, kt)) return lir_fail(b, "hash-key");
    if (kt == TY_POLY) kv = lower_coerce(b, kv, repr_storage(b->c, TY_POLY), av[0]);
    vt = ty_hash_val(cr.as_ty);
  }
  if (b->failed) return -1;

  int use_opt = (vt == TY_INT || vt == TY_FLOAT);
  Repr slot_r = use_opt ? lir_opt_repr(b->c, vt) : lir_val_repr(repr_storage(b->c, vt));
  if (!use_opt && (slot_r.kind == RK_PTR || slot_r.as_ty == TY_SYMBOL)) slot_r.may_nil = 1;
  int cur_val = lir_new_val(b->fn, slot_r);
  LirInst *get = lir_emit(b->fn, b->cur_bb, is_arr ? LIR_ARRAY_GET : LIR_HASH_GET, cur_val, id);
  get->a = rv; get->b = kv;
  get->u.get.opt = (unsigned char)use_opt;
  get->u.get.nil_msg = "[]";

  int rhs = lower_val(b, rhs_n);
  if (b->failed || lir_terminated(b)) return -1;
  TyKind ct = b->fn->vals[cur_val].repr.as_ty;
  TyKind rt = b->fn->vals[rhs].repr.as_ty;
  const BuiltinOp *row = bop_find_arg(ct, op, 1, 0, lir_single_arg_kind, &rt);
  LirBinOp bop;
  if (row && row->prim == BP_STR_PLUS) bop = LBIN_ADD;
  else if (!row || !lir_prim_to_binop(row->prim, &bop)) return lir_fail(b, "index-opw-binop");
  if (lir_implied_has_user(b->c, id, -1, ct, op)) return lir_fail(b, "index-opw-override");
  if (lir_val_may_be_nil(b->fn, cur_val, 0)) {
    if (cplan_has_method_missing(b->c, id, comp_core_class(b->c, CORE_NILCLASS), 0) ||
        cplan_nil_lookup(b->c, id, op).mi >= 0 || is_nil_method(op))
      return lir_fail(b, "index-opw-nil");
  }
  int res = lower_scalar_binop(b, id, bop, op, row, cur_val, rhs);
  if (b->failed) return -1;
  int store_v = lir_coerce_elem(b, res, vt, id);
  if (b->failed) return -1;
  LirInst *st = lir_emit(b->fn, b->cur_bb, is_arr ? LIR_ARRAY_SET : LIR_HASH_SET, -1, id);
  st->a = rv; st->b = kv; st->c_op = store_v;
  return want_val ? res : -1;
}

/* ---- Direct Calls, Nil Dispatch & Layer 1 BuiltinOp Lowering ---- */

static int lir_scope_callable_plain(Compiler *c, int mi, int allow_nil_self, int allow_self_cls) {
  if (mi < 0 || mi >= c->nscopes || !scope_is_emitted(c, mi)) return 0;
  Scope *cal = &c->scopes[mi];
  ScopeAbi cabi = repr_scope_abi(c, mi);
  if (cal->yields || cal->is_proc_form || cal->is_lowered_yield ||
      cal->is_ext_entry || cal->entry != ENTRY_NONE || cal->ret_rbs_cont ||
      cal->env_host || !cabi.plain_positional ||
      (cabi.takes_self_cls && !allow_self_cls) || cabi.has_blk_param || scope_reads_callee(c, mi))
    return 0;
  if (cabi.takes_self) {
    if (allow_nil_self) {
      if (cabi.self_kind != SA_SELF_NIL) return 0;
    }
    else if (cabi.self_kind != SA_SELF_PTR && cabi.self_kind != SA_SELF_BOXED) {
      return 0;
    }
  }
  return 1;
}

static int lower_array_literal(LirBuild *b, int id, TyKind hint_at);

static int lower_empty_container_hint(LirBuild *b, int id, Repr hint) {
  if (b->failed || id < 0 || hint.kind == RK_NONE) return -1;
  NodeKind k = nt_kind(b->nt, id);
  if (k == NK_ArrayNode) {
    int n = 0; nt_arr(b->nt, id, "elements", &n);
    Repr ar = repr_of(b->c, id);
    int is_empty_untyped = (n == 0 && (ar.untyped || ar.as_ty == TY_UNKNOWN || ar.as_ty == TY_VOID));
    if (is_empty_untyped && (hint.kind == RK_BOXED || hint.as_ty == TY_POLY))
      return lower_array_literal(b, id, TY_POLY_ARRAY);
    if ((ty_is_array(hint.as_ty) || ty_is_obj_array(hint.as_ty)) &&
        lir_supported_repr(b->c, hint) &&
        (is_empty_untyped || ty_is_ptr_array(hint.as_ty))) {
      return lower_array_literal(b, id, hint.as_ty);
    }
  }
  else if (k == NK_HashNode) {
    int n = 0; nt_arr(b->nt, id, "elements", &n);
    Repr hr = repr_of(b->c, id);
    if (n == 0 && (hr.untyped || hr.as_ty == TY_UNKNOWN || hr.as_ty == TY_VOID)) {
      TyKind ht = TY_UNKNOWN;
      if (hint.kind == RK_BOXED || hint.as_ty == TY_POLY) ht = TY_POLY_POLY_HASH;
      else if (ty_is_hash(hint.as_ty) && lir_supported_repr(b->c, hint)) ht = hint.as_ty;
      if (ht != TY_UNKNOWN) {
        int d = lir_new_val_ty(b, ht);
        b->fn->vals[d].non_null = 1;
        LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_HASH_ALLOC, d, id);
        in->u.ty = ht;
        return d;
      }
    }
  }
  return -1;
}

static int lower_val_hint(LirBuild *b, int id, Repr hint) {
  int v = lower_empty_container_hint(b, id, hint);
  if (v >= 0) return v;
  Repr saved_hint = b->iter_hint;
  if (nt_kind(b->nt, id) == NK_CallNode && nt_ref(b->nt, id, "block") >= 0 &&
      hint.kind == RK_PTR && hint.as_ty == TY_POLY_ARRAY)
    b->iter_hint = hint;
  else
    memset(&b->iter_hint, 0, sizeof b->iter_hint);
  v = lower_val(b, id);
  b->iter_hint = saved_hint;
  return v;
}

static int lower_plain_call_args(LirBuild *b, Scope *cal, const int *av, int ac,
                                 int is_setter, int *orig_rhs, int **out_args) {
  *out_args = NULL;
  if (ac <= 0) return 1;
  int *arg_vals = sp_xmalloc(sizeof(int) * (size_t)ac);
  for (int i = 0; i < ac; i++) {
    LocalVar *plv = cal->pnames[i] ? scope_local(cal, cal->pnames[i]) : NULL;
    if (!plv) { free(arg_vals); lir_fail(b, "param-slot"); return 0; }
    Repr pr = lir_val_repr(repr_of_slot(b->c, plv));
    if (!lir_supported_repr(b->c, pr)) { free(arg_vals); lir_fail(b, "param-repr"); return 0; }
    int v = lower_val_hint(b, av[i], pr);
    if (b->failed || lir_terminated(b)) { free(arg_vals); return 0; }
    if (is_setter && i == 0 && orig_rhs) *orig_rhs = v;
    v = lower_coerce(b, v, pr, av[i]);
    if (b->failed) { free(arg_vals); return 0; }
    arg_vals[i] = v;
  }
  *out_args = arg_vals;
  return 1;
}

static int lower_call_core(LirBuild *b, int id, int rv, const char *nm,
                           const int *av, int ac, int want_val, int recv_non_nil);

/* Consume Layer 1 Repr.may_nil directly (with LirVal.non_null strictly
   narrowing proved non-NULL allocations/self/guarded paths). */
static int lir_val_may_be_nil(const LirFunc *fn, int vid, int recv_non_nil) {
  if (recv_non_nil || vid < 0) return 0;
  const LirVal *v = &fn->vals[vid];
  if (v->non_null) return 0;
  if (v->repr.kind == RK_OPT || v->repr.kind == RK_BOXED || v->repr.as_ty == TY_NIL) return 1;
  if (v->repr.kind == RK_PTR || v->repr.as_ty == TY_SYMBOL)
    return v->repr.may_nil != 0;
  return 0;
}

/* Shared nil-receiver guard consulted BEFORE both CP_DIRECT user calls and
   builtin ops (B4 / Review 2 §1). Sets *handled = 1 and returns the merged
   value when it lowers a nil-split directly; returns -1 with b->failed = 1
   when a nilable receiver must decline to legacy. */
static int lower_nil_dispatch_guard(LirBuild *b, int id, int rv, const char *nm,
                                    const int *av, int ac, int want_val,
                                    int recv_non_nil, int allow_eq_builtin, int *handled) {
  *handled = 0;
  if (!lir_val_may_be_nil(b->fn, rv, recv_non_nil)) return -1;
  if (cplan_has_method_missing(b->c, id, comp_core_class(b->c, CORE_NILCLASS), 0))
    return lir_fail(b, "nil-missing");
  CplanNilLookup nl = cplan_nil_lookup(b->c, id, nm);
  if (nl.mi >= 0) {
    if (nl.visibility == SP_VIS_PUBLIC && nl.owner == CNL_NILCLASS && ac == 0 &&
        lir_scope_callable_plain(b->c, nl.mi, 1, 0) && b->c->scopes[nl.mi].nparams == 0) {
      ScopeAbi nabi = repr_scope_abi(b->c, nl.mi);
      Repr nret = lir_val_repr(nabi.ret);
      if (!nabi.ret_void && lir_supported_repr(b->c, nret)) {
        int is_nil = lower_is_nil(b, rv, id);
        if (b->failed) return -1;
        int nil_bb = lir_add_block(b);
        int hit_bb = lir_add_block(b);
        int merge_bb = lir_add_block(b);
        Repr res_r;
        int merge_v = lir_merge_param(b, id, want_val, merge_bb, &res_r);
        if (b->failed) return -1;
        lir_set_branch(b, is_nil, nil_bb, hit_bb, id);

        b->cur_bb = nil_bb;
        int nd = lir_new_val(b->fn, nret);
        LirInst *nc = lir_emit(b->fn, b->cur_bb, LIR_CALL_DIRECT, nd, id);
        nc->u.call.callee_id = lir_snapshot_callee(b, nl.mi, -1);
        nc->u.call.name = nm;
        lir_jmp_merge(b, merge_bb, nd, want_val, res_r, id);
        if (b->failed) return -1;

        b->cur_bb = hit_bb;
        int hv = lower_call_core(b, id, rv, nm, av, ac, want_val, 1);
        if (b->failed) return -1;
        if (!lir_terminated(b)) {
          if (want_val && hv < 0) return lir_fail(b, "nil-split-hit");
          lir_jmp_merge(b, merge_bb, hv, want_val, res_r, id);
          if (b->failed) return -1;
        }
        b->cur_bb = merge_bb;
        *handled = 1;
        return merge_v;
      }
    }
    return lir_fail(b, "nil-method");
  }
  if (allow_eq_builtin && cplan_nil_builtin_altered(b->c, id, nm))
    return lir_fail(b, "nil-method");
  if (is_nil_method(nm) && !allow_eq_builtin)
    return lir_fail(b, "nil-builtin");
  return -1;
}

static int lir_iter_unwrap_range(const NodeTable *nt, int id) {
  while (id >= 0) {
    NodeKind k = nt_kind(nt, id);
    if (k == NK_RangeNode) return id;
    if (k == NK_ParenthesesNode) {
      int body = nt_ref(nt, id, "body");
      if (body < 0) return -1;
      if (nt_kind(nt, body) == NK_StatementsNode) {
        int n = 0;
        const int *st = nt_arr(nt, body, "body", &n);
        if (n != 1) return -1;
        id = st[0];
      }
      else id = body;
      continue;
    }
    return -1;
  }
  return -1;
}

static int lir_iter_block_params(LirBuild *b, int blk, int max_params,
                                 const char *pnames[2], int *nreq_out) {
  pnames[0] = pnames[1] = NULL;
  *nreq_out = 0;
  int bp = nt_ref(b->nt, blk, "parameters");
  if (bp < 0) return 1;
  if (nt_kind(b->nt, bp) != NK_BlockParametersNode) return 0;
  int pn = nt_ref(b->nt, bp, "parameters");
  if (pn < 0) return 1;
  if (nt_ref(b->nt, pn, "rest") >= 0 ||
      nt_ref(b->nt, pn, "keyword_rest") >= 0 ||
      nt_ref(b->nt, pn, "block") >= 0)
    return 0;
  int no = 0, np = 0, nkw = 0;
  nt_arr(b->nt, pn, "optionals", &no);
  nt_arr(b->nt, pn, "posts", &np);
  nt_arr(b->nt, pn, "keywords", &nkw);
  if (no > 0 || np > 0 || nkw > 0) return 0;
  int nreq = 0;
  const int *reqs = nt_arr(b->nt, pn, "requireds", &nreq);
  if (nreq > max_params) return 0;
  for (int i = 0; i < nreq; i++) {
    if (nt_kind(b->nt, reqs[i]) != NK_RequiredParameterNode) return 0;
    pnames[i] = nt_str(b->nt, reqs[i], "name");
    if (!pnames[i]) return 0;
  }
  *nreq_out = nreq;
  return 1;
}

static int lower_block_locals_reset(LirBuild *b, int blk) {
  int nloc = 0;
  const char *const *locs = nt_scope_locals(b->nt, blk, &nloc);
  int params = nt_ref(b->nt, blk, "parameters");
  for (int i = 0; i < nloc; i++) {
    const char *nm = locs[i];
    if (!nm || subtree_has_param_named_pub(b->c, params, nm)) continue;
    LocalVar *lv = scope_local(b->scope, nm);
    if (!lv || lv->type == TY_UNKNOWN || ty_is_nil_or_void(lv->type)) continue;
    if (lv->is_cell) return lir_fail(b, "iter-cell-local");
    Repr sr;
    int sid = lir_snapshot_local_by_name(b, nm, &sr);
    if (sid < 0) return lir_fail(b, "iter-local-repr");
    int z = -1;
    if (sr.kind == RK_SCALAR && sr.as_ty == TY_INT) {
      z = lir_new_val_ty(b, TY_INT);
      LirInst *c0 = lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, z, blk);
      c0->u.i = 0;
    }
    else if (sr.kind == RK_SCALAR && sr.as_ty == TY_FLOAT) {
      z = lir_new_val_ty(b, TY_FLOAT);
      LirInst *c0 = lir_emit(b->fn, b->cur_bb, LIR_CONST_FLOAT, z, blk);
      c0->u.f = 0.0;
    }
    else if (sr.kind == RK_SCALAR && sr.as_ty == TY_BOOL) {
      z = lir_new_val_ty(b, TY_BOOL);
      LirInst *c0 = lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, z, blk);
      c0->u.i = 0;
    }
    else {
      z = lower_const_nil_as(b, sr, blk);
    }
    if (b->failed) return -1;
    LirInst *st = lir_emit(b->fn, b->cur_bb, LIR_STORE_SLOT, -1, blk);
    st->u.slot_id = sid;
    st->a = z;
  }
  return 0;
}

static int lower_iter_bind_param(LirBuild *b, const char *pname, int val, int blk) {
  if (!pname || val < 0) return 0;
  LocalVar *lv = scope_local(b->scope, pname);
  if (!lv || lv->type == TY_UNKNOWN || ty_is_nil_or_void(lv->type)) return 0;
  if (lv->is_cell) return lir_fail(b, "iter-cell-param");
  Repr sr;
  int sid = lir_snapshot_local_by_name(b, pname, &sr);
  if (sid < 0) return lir_fail(b, "iter-param-repr");
  int cv = lower_coerce(b, val, sr, blk);
  if (b->failed) return -1;
  LirInst *st = lir_emit(b->fn, b->cur_bb, LIR_STORE_SLOT, -1, blk);
  st->u.slot_id = sid;
  st->a = cv;
  return 0;
}

/* Lower an inline builtin iterator planned by Layer 1 cplan_iter() into a
   4-block SSA CFG (hdr_bb -> load_bb -> body_bb(redo) -> step_bb(next) -> hdr_bb,
   plus norm_bb -> exit_bb) using zero new LIR opcodes. */
static int lower_iter_call(LirBuild *b, int id, int rv, int range_node,
                           const int *av, int ac, int want_val, int recv_non_nil) {
  if (b->loop_depth >= LIR_MAX_LOOP_DEPTH) return lir_fail(b, "loop-depth");
  TyKind recv_ty = (range_node >= 0) ? TY_RANGE
                   : (rv >= 0 ? b->fn->vals[rv].repr.as_ty : TY_UNKNOWN);
  IterPlan ip;
  if (!cplan_iter(b->c, id, recv_ty, range_node, &ip)) {
    char dbuf[80];
    const char *nm = nt_str(b->nt, id, "name");
    snprintf(dbuf, sizeof dbuf, "%s#%s/%d",
             recv_ty != TY_UNKNOWN ? ty_name(recv_ty) : "?", nm ? nm : "?", ac);
    return lir_fail_d(b, "call-block", dbuf);
  }
  if (ip.kind == IP_RANGE_EACH && want_val)
    return lir_fail(b, "iter-range-val");

  int blk = nt_ref(b->nt, id, "block");
  int body_n = nt_ref(b->nt, blk, "body");
  int max_p = (ip.kind == IP_ARRAY_EWI) ? 2 : 1;
  const char *pnames[2];
  int nreq = 0;
  if (!lir_iter_block_params(b, blk, max_p, pnames, &nreq))
    return lir_fail(b, "iter-blk-params");

  int is_range = (ip.kind >= IP_RANGE_EACH && ip.kind <= IP_RANGE_NONE);
  int is_array = (ip.kind >= IP_ARRAY_EACH && ip.kind <= IP_ARRAY_NONE);
  int is_map = (ip.kind == IP_ARRAY_MAP || ip.kind == IP_RANGE_MAP);
  int is_select = (ip.kind == IP_ARRAY_SELECT || ip.kind == IP_RANGE_SELECT);
  int is_reject = (ip.kind == IP_ARRAY_REJECT || ip.kind == IP_RANGE_REJECT);
  int is_filter = (is_select || is_reject);
  int is_any = (ip.kind == IP_ARRAY_ANY || ip.kind == IP_RANGE_ANY);
  int is_all = (ip.kind == IP_ARRAY_ALL || ip.kind == IP_RANGE_ALL);
  int is_none = (ip.kind == IP_ARRAY_NONE || ip.kind == IP_RANGE_NONE);
  int is_pred = (is_any || is_all || is_none);

  /* Evaluate bounds / args and handle nil receiver BEFORE allocating any output. */
  int lo_v = -1, hi_v = -1, arr_v = -1;
  const BuiltinOp *size_row = NULL;
  if (is_range) {
    int rlo = nt_ref(b->nt, ip.range_node, "left");
    int rhi = nt_ref(b->nt, ip.range_node, "right");
    lo_v = lower_val(b, rlo);
    if (b->failed || lir_terminated(b)) return -1;
    hi_v = lower_val(b, rhi);
    if (b->failed || lir_terminated(b)) return -1;
    if (b->fn->vals[lo_v].repr.kind != RK_SCALAR || b->fn->vals[lo_v].repr.as_ty != TY_INT ||
        b->fn->vals[hi_v].repr.kind != RK_SCALAR || b->fn->vals[hi_v].repr.as_ty != TY_INT)
      return lir_fail(b, "iter-range-bound");
  }
  else if (ip.kind == IP_TIMES || ip.kind == IP_UPTO || ip.kind == IP_DOWNTO) {
    if (rv < 0) return lir_fail(b, "iter-no-recv");
    if (ip.kind == IP_UPTO || ip.kind == IP_DOWNTO) {
      hi_v = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      if (b->fn->vals[hi_v].repr.kind != RK_SCALAR || b->fn->vals[hi_v].repr.as_ty != TY_INT)
        return lir_fail(b, "iter-limit-type");
    }
    int nil_handled = 0;
    int nil_res = lower_nil_dispatch_guard(b, id, rv, ip.written_name, av, ac, want_val, recv_non_nil, 0, &nil_handled);
    if (b->failed || nil_handled) return nil_res;
    if (b->fn->vals[rv].repr.kind == RK_OPT) {
      rv = lower_opt_unwrap_recv(b, rv, ip.written_name, id);
      if (b->failed) return -1;
    }
    if (b->fn->vals[rv].repr.kind != RK_SCALAR || b->fn->vals[rv].repr.as_ty != TY_INT)
      return lir_fail(b, "iter-int-recv");
    lo_v = rv;
  }
  else if (is_array) {
    if (rv < 0 || b->fn->vals[rv].repr.kind != RK_PTR) return lir_fail(b, "iter-arr-recv");
    int nil_handled = 0;
    int nil_res = lower_nil_dispatch_guard(b, id, rv, ip.written_name, av, ac, want_val, recv_non_nil, 0, &nil_handled);
    if (b->failed || nil_handled) return nil_res;
    size_row = bop_find(BOP_ANY_ARRAY, "size", 0, 0);
    if (!size_row || size_row->prim != BP_ARR_LEN) return lir_fail(b, "iter-arr-size");
    arr_v = rv;
    /* Check nil receiver before allocating output array on map/select/reject. */
    if ((is_map || is_filter) && !b->fn->vals[arr_v].non_null) {
      emit_lir_call_op(b, id, size_row, ip.written_name, arr_v, -1, repr_storage(b->c, TY_INT), 0);
      if (b->failed) return -1;
    }
  }

  /* Determine output array type and element Repr for map/select/reject. */
  Repr hint_r = b->iter_hint;
  memset(&b->iter_hint, 0, sizeof b->iter_hint);
  int out_v = -1;
  TyKind out_ty = TY_UNKNOWN;
  int use_hint_arr = 0;
  Repr elem_out_r;
  memset(&elem_out_r, 0, sizeof elem_out_r);
  if (want_val && (is_map || is_filter)) {
    Repr call_r = repr_of(b->c, id);
    if (hint_r.kind == RK_PTR && hint_r.as_ty == TY_POLY_ARRAY &&
        call_r.kind == RK_PTR && ty_is_array(call_r.as_ty) &&
        call_r.as_ty != TY_POLY_ARRAY &&
        (body_n < 0 || !nt_subtree_has_kind(b->nt, body_n, NK_BreakNode))) {
      out_ty = TY_POLY_ARRAY;
      use_hint_arr = 1;
    }
    else if (ty_is_array(ip.ret_arr_ty) && lir_supported_repr(b->c, repr_storage(b->c, ip.ret_arr_ty))) {
      out_ty = ip.ret_arr_ty;
    }
    else if (call_r.kind == RK_BOXED) {
      out_ty = is_filter ? (is_array ? recv_ty : TY_INT_ARRAY) : TY_POLY_ARRAY;
    }
    else {
      return lir_fail(b, "iter-ret-arr");
    }
    if (is_map) {
      TyKind oet = ty_array_elem(out_ty);
      if (oet == TY_INT || oet == TY_FLOAT) {
        int need_opt = (body_n < 0) || nt_subtree_has_kind(b->nt, body_n, NK_NextNode);
        if (!need_opt) {
          int tail_n = body_n;
          if (nt_kind(b->nt, body_n) == NK_StatementsNode) {
            int bn = 0;
            const int *bs = nt_arr(b->nt, body_n, "body", &bn);
            tail_n = (bn > 0) ? bs[bn - 1] : -1;
          }
          if (tail_n < 0) need_opt = 1;
          else {
            Repr br = repr_of(b->c, tail_n);
            if (br.kind == RK_OPT || br.kind == RK_BOXED || br.may_nil || br.as_ty == TY_NIL)
              need_opt = 1;
          }
        }
        elem_out_r = need_opt ? lir_opt_repr(b->c, oet) : repr_storage(b->c, oet);
      }
      else {
        elem_out_r = lir_val_repr(repr_storage(b->c, oet));
      }
      if (!lir_supported_repr(b->c, elem_out_r)) return lir_fail(b, "iter-map-elem");
    }
    out_v = lir_new_val_ty(b, out_ty);
    b->fn->vals[out_v].non_null = 1;
    LirInst *al = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_ALLOC, out_v, id);
    al->u.alloc.ty = out_ty;
    al->u.alloc.cap = 0;
  }

  /* Allocate blocks and exit merge parameter. */
  int hdr_bb  = lir_add_block(b);
  int load_bb = lir_add_block(b);
  int body_bb = lir_add_block(b);
  int step_bb = lir_add_block(b);
  int norm_bb = lir_add_block(b);
  int exit_bb = lir_add_block(b);

  Repr res_r;
  int exit_v;
  if (use_hint_arr) {
    res_r = lir_val_repr(repr_storage(b->c, out_ty));
    exit_v = lir_block_add_param(b->fn, exit_bb, res_r);
  }
  else {
    exit_v = lir_merge_param(b, id, want_val, exit_bb, &res_r);
  }
  if (b->failed) return -1;

  int i_param = lir_block_add_param(b->fn, hdr_bb, repr_storage(b->c, TY_INT));

  /* Entry -> hdr_bb / norm_bb */
  if (ip.kind == IP_TIMES || is_array) {
    int zero = lir_new_val_ty(b, TY_INT);
    LirInst *cz = lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, zero, id);
    cz->u.i = 0;
    lir_set_jmp1(b, hdr_bb, zero, id);
  }
  else {
    /* upto, downto, and Range#*: check initial bound ONCE so INT64_MAX/MIN never overflows. */
    int cond0 = lir_new_val_ty(b, TY_BOOL);
    LirInst *cm = lir_emit(b->fn, b->cur_bb, LIR_BINOP, cond0, id);
    cm->u.binop = (ip.kind == IP_DOWNTO) ? LBIN_GE
                  : (is_range && ip.range_excl) ? LBIN_LT : LBIN_LE;
    cm->a = lo_v;
    cm->b = hi_v;
    int start_bb = lir_add_block(b);
    lir_set_branch(b, cond0, start_bb, norm_bb, id);
    b->cur_bb = start_bb;
    lir_set_jmp1(b, hdr_bb, lo_v, id);
  }

  /* hdr_bb: loop condition check -> load_bb / norm_bb */
  b->cur_bb = hdr_bb;
  if (ip.kind == IP_TIMES) {
    int cond = lir_new_val_ty(b, TY_BOOL);
    LirInst *cm = lir_emit(b->fn, b->cur_bb, LIR_BINOP, cond, id);
    cm->u.binop = LBIN_LT;
    cm->a = i_param;
    cm->b = lo_v;
    lir_set_branch(b, cond, load_bb, norm_bb, id);
  }
  else if (is_array) {
    int len_v = emit_lir_call_op(b, id, size_row, ip.written_name, arr_v, -1, repr_storage(b->c, TY_INT), 0);
    if (b->failed) return -1;
    int cond = lir_new_val_ty(b, TY_BOOL);
    LirInst *cm = lir_emit(b->fn, b->cur_bb, LIR_BINOP, cond, id);
    cm->u.binop = LBIN_LT;
    cm->a = i_param;
    cm->b = len_v;
    lir_set_branch(b, cond, load_bb, norm_bb, id);
  }
  else {
    /* upto/downto/range already checked entry bound and checks end bound in step_bb. */
    lir_set_jmp(b, load_bb, NULL, 0, id);
  }

  /* load_bb: read element (for Array), reset block-locals, bind block params, jump body_bb.
     `redo` jumps to body_bb so it preserves modified params & block-locals (Ruby 4.0.10). */
  b->cur_bb = load_bb;
  int elem_push = -1;
  int elem_p0 = -1;
  if (is_array) {
    TyKind et = ty_array_elem(recv_ty);
    int is_opt_arr = (recv_ty == TY_INT_ARRAY || recv_ty == TY_FLOAT_ARRAY);
    int p0_wants_opt = 0;
    if (pnames[0]) {
      LocalVar *plv = scope_local(b->scope, pnames[0]);
      if (plv && plv->type != TY_UNKNOWN && !ty_is_nil_or_void(plv->type)) {
        Repr pr = lir_val_repr(repr_of_slot(b->c, plv));
        if (pr.kind == RK_OPT || pr.kind == RK_BOXED) p0_wants_opt = 1;
      }
    }
    if (is_opt_arr && (p0_wants_opt || (is_filter && out_v >= 0))) {
      Repr orr = lir_opt_repr(b->c, et);
      elem_push = lir_new_val(b->fn, orr);
      LirInst *ag = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_GET, elem_push, id);
      ag->a = arr_v; ag->b = i_param;
      ag->u.get.opt = 1; ag->u.get.nil_msg = ip.written_name;
    }
    if (pnames[0] || (is_filter && out_v >= 0 && elem_push < 0)) {
      if (is_opt_arr && p0_wants_opt) {
        elem_p0 = elem_push;
      }
      else {
        Repr er = lir_val_repr(repr_storage(b->c, et));
        if (et == TY_STRING || ty_is_object(et) || ty_is_array(et)) er.may_nil = 1;
        elem_p0 = lir_new_val(b->fn, er);
        LirInst *ag = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_GET, elem_p0, id);
        ag->a = arr_v; ag->b = i_param;
        ag->u.get.opt = 0; ag->u.get.nil_msg = ip.written_name;
        if (elem_push < 0) elem_push = elem_p0;
      }
    }
  }
  else {
    elem_p0 = i_param;
    elem_push = i_param;
  }

  if (lower_block_locals_reset(b, blk) < 0) return -1;
  if (pnames[0] && lower_iter_bind_param(b, pnames[0], elem_p0, blk) < 0) return -1;
  if (ip.kind == IP_ARRAY_EWI && pnames[1] && lower_iter_bind_param(b, pnames[1], i_param, blk) < 0) return -1;

  /* Emit desugar_reassigned_block_params setup statements (`bp_rebind`) BEFORE
     body_bb (the `redo` target), so `redo` keeps reassigned parameter values. */
  int rebind_n = 0;
  int body_stmts_n = 0;
  const int *body_stmts = NULL;
  if (body_n >= 0 && nt_kind(b->nt, body_n) == NK_StatementsNode) {
    body_stmts = nt_arr(b->nt, body_n, "body", &body_stmts_n);
    rebind_n = block_param_rebind_len(b->nt, body_n);
    for (int ri = 0; ri < rebind_n; ri++) {
      lower_expr(b, body_stmts[ri], 0);
      if (b->failed || lir_terminated(b)) return -1;
    }
  }
  lir_set_jmp(b, body_bb, NULL, 0, id);

  /* step_bb parameter & loop registration */
  int next_want = 0;
  Repr next_r;
  memset(&next_r, 0, sizeof next_r);
  int step_v = -1;
  if (is_map && out_v >= 0) {
    next_want = 1;
    next_r = elem_out_r;
    step_v = lir_block_add_param(b->fn, step_bb, next_r);
  }
  else if ((is_filter && out_v >= 0) || is_pred) {
    next_want = 2;
    next_r = repr_storage(b->c, TY_BOOL);
    step_v = lir_block_add_param(b->fn, step_bb, next_r);
  }

  b->loops[b->loop_depth++] = (LirLoop){
    .header_bb = step_bb,
    .redo_bb = body_bb,
    .exit_bb = exit_bb,
    .want_val = want_val,
    .res_r = res_r,
    .next_want_val = next_want,
    .next_r = next_r,
    .exc_depth = b->exc_depth,
    .rescue_depth = b->rescue_depth,
    .ensure_active = b->ensure_active
  };

  /* body_bb: poll, lower remaining block body (after bp_rebind), fallthrough -> step_bb */
  b->cur_bb = body_bb;
  lir_emit_loop_poll(b, body_n >= 0 ? body_n : id);
  int bval = -1;
  if (rebind_n > 0) {
    int want_b = (next_want != 0);
    if (rebind_n >= body_stmts_n) {
      if (want_b) bval = lower_const_nil_as(b, repr_storage(b->c, TY_POLY), body_n);
    }
    else {
      for (int si = rebind_n; si < body_stmts_n; si++) {
        if (b->failed || lir_terminated(b)) break;
        if (want_b && si == body_stmts_n - 1) {
          int hv = (next_want == 1) ? lower_empty_container_hint(b, body_stmts[si], next_r) : -1;
          bval = (hv >= 0) ? hv : lower_expr(b, body_stmts[si], 1);
        }
        else {
          bval = lower_expr(b, body_stmts[si], 0);
        }
      }
    }
  }
  else if (next_want == 1) {
    bval = lower_stmts_hint(b, body_n, 1, next_r);
  }
  else if (next_want == 2) {
    bval = lower_stmts(b, body_n, 1);
  }
  else {
    lower_stmts(b, body_n, 0);
  }
  b->loop_depth--;
  if (b->failed) return -1;

  if (!lir_terminated(b)) {
    if (next_want == 1) {
      int cv = bval >= 0 ? lower_coerce(b, bval, next_r, id) : lower_const_nil_as(b, next_r, id);
      if (b->failed) return -1;
      lir_set_jmp1(b, step_bb, cv, id);
    }
    else if (next_want == 2) {
      int tv = bval >= 0 ? lower_truthy(b, bval, id) : -1;
      if (tv < 0) {
        tv = lir_new_val_ty(b, TY_BOOL);
        LirInst *cf = lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, tv, id);
        cf->u.i = 0;
      }
      if (b->failed) return -1;
      lir_set_jmp1(b, step_bb, tv, id);
    }
    else {
      lir_set_jmp(b, step_bb, NULL, 0, id);
    }
  }

  /* step_bb: consume block result (map push / filter push / predicate short-circuit)
     then advance counter -> hdr_bb (or norm_bb on upto/downto/range end). */
  b->cur_bb = step_bb;
  int inc_bb = step_bb;
  if (is_map && out_v >= 0) {
    lir_array_push(b, id, out_v, step_v, NULL);
    if (b->failed) return -1;
  }
  else if (is_filter && out_v >= 0) {
    int push_bb = lir_add_block(b);
    inc_bb = lir_add_block(b);
    if (is_select) lir_set_branch(b, step_v, push_bb, inc_bb, id);
    else lir_set_branch(b, step_v, inc_bb, push_bb, id);
    b->cur_bb = push_bb;
    int push_v = elem_push;
    TyKind oet = ty_array_elem(out_ty);
    Repr per = b->fn->vals[elem_push].repr;
    if (!((out_ty == TY_INT_ARRAY || out_ty == TY_FLOAT_ARRAY) &&
          per.kind == RK_OPT && per.as_ty == oet)) {
      push_v = lower_coerce(b, elem_push, repr_storage(b->c, oet), id);
      if (b->failed) return -1;
    }
    ArrayPushPlan app = repr_array_push(out_ty, b->fn->vals[push_v].repr);
    if (app.input == AP_CHECK || app.input == AP_UNRESOLVED ||
        (ty_is_ptr_array(out_ty) && app.input != AP_HOLD))
      return lir_fail(b, "iter-filter-push");
    lir_array_push(b, id, out_v, push_v, NULL);
    if (b->failed) return -1;
    lir_set_jmp(b, inc_bb, NULL, 0, id);
    b->cur_bb = inc_bb;
  }
  else if (is_pred) {
    int sc_bb = lir_add_block(b);
    inc_bb = lir_add_block(b);
    if (is_all) lir_set_branch(b, step_v, inc_bb, sc_bb, id);
    else lir_set_branch(b, step_v, sc_bb, inc_bb, id);
    b->cur_bb = sc_bb;
    int sc_val = -1;
    if (want_val) {
      sc_val = lir_new_val_ty(b, TY_BOOL);
      LirInst *cb = lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, sc_val, id);
      cb->u.i = is_any ? 1 : 0;
    }
    lir_jmp_merge(b, exit_bb, sc_val, want_val, res_r, id);
    if (b->failed) return -1;
    b->cur_bb = inc_bb;
  }

  /* Counter increment & backedge to hdr_bb */
  if (ip.kind == IP_TIMES || is_array) {
    int one = lir_new_val_ty(b, TY_INT);
    LirInst *c1 = lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, one, id);
    c1->u.i = 1;
    int i_next = lir_new_val_ty(b, TY_INT);
    LirInst *ad = lir_emit(b->fn, b->cur_bb, LIR_BINOP, i_next, id);
    ad->u.binop = LBIN_ADD;
    ad->a = i_param; ad->b = one;
    lir_set_jmp1(b, hdr_bb, i_next, id);
  }
  else if (is_range && ip.range_excl) {
    /* Entry checked lo < hi, so i < hi <= INT64_MAX; i + 1 cannot overflow. */
    int one = lir_new_val_ty(b, TY_INT);
    LirInst *c1 = lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, one, id);
    c1->u.i = 1;
    int i_next = lir_new_val_ty(b, TY_INT);
    LirInst *ad = lir_emit(b->fn, b->cur_bb, LIR_BINOP, i_next, id);
    ad->u.binop = LBIN_ADD;
    ad->a = i_param; ad->b = one;
    int more = lir_new_val_ty(b, TY_BOOL);
    LirInst *cm = lir_emit(b->fn, b->cur_bb, LIR_BINOP, more, id);
    cm->u.binop = LBIN_LT;
    cm->a = i_next; cm->b = hi_v;
    int back_bb = lir_add_block(b);
    lir_set_branch(b, more, back_bb, norm_bb, id);
    b->cur_bb = back_bb;
    lir_set_jmp1(b, hdr_bb, i_next, id);
  }
  else {
    /* Inclusive upto/downto/range: stop BEFORE adding/subtracting when i == hi
       so INT64_MAX.upto(INT64_MAX) and INT64_MIN.downto(INT64_MIN) never overflow. */
    int done = lir_new_val_ty(b, TY_BOOL);
    LirInst *cm = lir_emit(b->fn, b->cur_bb, LIR_BINOP, done, id);
    cm->u.binop = LBIN_EQ;
    cm->a = i_param; cm->b = hi_v;
    int adv_bb = lir_add_block(b);
    lir_set_branch(b, done, norm_bb, adv_bb, id);
    b->cur_bb = adv_bb;
    int one = lir_new_val_ty(b, TY_INT);
    LirInst *c1 = lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, one, id);
    c1->u.i = 1;
    int i_next = lir_new_val_ty(b, TY_INT);
    LirInst *ad = lir_emit(b->fn, b->cur_bb, LIR_BINOP, i_next, id);
    ad->u.binop = (ip.kind == IP_DOWNTO) ? LBIN_SUB : LBIN_ADD;
    ad->a = i_param; ad->b = one;
    lir_set_jmp1(b, hdr_bb, i_next, id);
  }

  /* norm_bb: normal completion return value -> exit_bb */
  b->cur_bb = norm_bb;
  int norm_val = -1;
  if (want_val) {
    if (is_map || is_filter) norm_val = out_v;
    else if (is_pred) {
      norm_val = lir_new_val_ty(b, TY_BOOL);
      LirInst *cb = lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, norm_val, id);
      cb->u.i = is_any ? 0 : 1;
    }
    else if (is_array) norm_val = arr_v;
    else norm_val = lo_v;
  }
  lir_jmp_merge(b, exit_bb, norm_val, want_val, res_r, id);
  if (b->failed) return -1;

  b->cur_bb = exit_bb;
  return exit_v;
}

static int lower_obj_cast(LirBuild *b, int rv, int target_cid, int node) {
  Repr tr = lir_val_repr(repr_storage(b->c, ty_object(target_cid)));
  if (b->fn->vals[rv].repr.kind == RK_PTR && b->fn->vals[rv].repr.as_ty == tr.as_ty)
    return rv;
  tr.may_nil = b->fn->vals[rv].non_null ? 0 : 1;
  int d = lir_new_val(b->fn, tr);
  b->fn->vals[d].non_null = b->fn->vals[rv].non_null;
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OBJ_CAST, d, node);
  in->a = rv;
  return d;
}

static int lower_call_inst_switch(LirBuild *b, int id, int rv, const char *written_nm,
                                  const char *nm, const int *av, int ac,
                                  int want_val, int recv_non_nil) {
  int recv_n = nt_ref(b->nt, id, "receiver");
  int allow_private = (recv_n < 0 || nt_kind(b->nt, recv_n) == NK_SelfNode);
  if (rv < 0) {
    if (recv_n >= 0) return lir_fail(b, "user-dispatch");
    rv = lir_lower_self(b, id);
    if (b->failed) return -1;
  }
  Repr rr = b->fn->vals[rv].repr;
  if (rr.kind != RK_PTR || !ty_is_object(rr.as_ty))
    return lir_fail(b, "user-dispatch");
  int cid = ty_object_class(rr.as_ty);

  const char *call_nm = nt_str(b->nt, id, "name");
  if (!call_nm) call_nm = nm;
  CplanInstSwitch sw;
  if (!cplan_inst_switch(b->c, id, cid, call_nm, allow_private, &sw))
    return lir_fail(b, "user-dispatch");
  int rvis = SP_VIS_PUBLIC;
  if (cplan_root_closed(b->c, id, &rvis) >= 0) {
    free(sw.arms);
    return lir_fail(b, "root-closed");
  }

  /* Verify every target scope (default + all descendant arms) has a plain positional ABI
     matching ac and a supported return Repr before emitting any IR. */
  int n_all = sw.n + 1;
  for (int i = 0; i < n_all; i++) {
    int mi = (i == 0) ? sw.default_mi : sw.arms[i - 1].mi;
    Scope *cal = &b->c->scopes[mi];
    ScopeAbi cabi = repr_scope_abi(b->c, mi);
    if (!cabi.takes_self || cabi.self_kind != SA_SELF_PTR ||
        !lir_scope_callable_plain(b->c, mi, 0, 0) || cal->nparams != ac) {
      free(sw.arms);
      return lir_fail(b, "switch-callee-abi");
    }
    if (!cabi.ret_void && !lir_supported_repr(b->c, lir_val_repr(cabi.ret))) {
      free(sw.arms);
      return lir_fail(b, "switch-callee-ret");
    }
    for (int k = 0; k < ac; k++) {
      LocalVar *plv = cal->pnames[k] ? scope_local(cal, cal->pnames[k]) : NULL;
      if (!plv || !lir_supported_repr(b->c, lir_val_repr(repr_of_slot(b->c, plv)))) {
        free(sw.arms);
        return lir_fail(b, "switch-param-repr");
      }
    }
  }

  /* If rv may be nil and NilClass answers or catches this selector, let the nil guard
     split nil vs non-nil before the class-tag switch. */
  if (lir_val_may_be_nil(b->fn, rv, recv_non_nil)) {
    int nil_handled = 0;
    int nil_res = lower_nil_dispatch_guard(b, id, rv, written_nm, av, ac, want_val, recv_non_nil, 0, &nil_handled);
    if (b->failed || nil_handled) { free(sw.arms); return nil_res; }
  }

  /* Evaluate arguments ONCE in source order before switching (exact Ruby 4.0.10 order,
     including before sp_nil_recv when rv == NULL). Pass param Repr hint when all arms agree. */
  int is_setter = (ac == 1 && call_is_setter_assign(b->nt, id));
  int *raw_args = ac > 0 ? sp_xmalloc(sizeof(int) * (size_t)ac) : NULL;
  for (int k = 0; k < ac; k++) {
    Scope *dcal = &b->c->scopes[sw.default_mi];
    LocalVar *dplv = dcal->pnames[k] ? scope_local(dcal, dcal->pnames[k]) : NULL;
    Repr hint_r = dplv ? lir_val_repr(repr_of_slot(b->c, dplv)) : repr_storage(b->c, TY_POLY);
    int all_same = (dplv != NULL);
    for (int i = 0; all_same && i < sw.n; i++) {
      Scope *acal = &b->c->scopes[sw.arms[i].mi];
      LocalVar *aplv = acal->pnames[k] ? scope_local(acal, acal->pnames[k]) : NULL;
      if (!aplv) { all_same = 0; break; }
      Repr ar = lir_val_repr(repr_of_slot(b->c, aplv));
      if (ar.kind != hint_r.kind || ar.as_ty != hint_r.as_ty) all_same = 0;
    }
    int v = all_same ? lower_val_hint(b, av[k], hint_r) : lower_val(b, av[k]);
    if (b->failed || lir_terminated(b)) { free(raw_args); free(sw.arms); return -1; }
    raw_args[k] = v;
  }

  /* Read runtime class tag (raises sp_nil_recv(written_nm) if rv == NULL). */
  int cid_v = lir_new_val_ty(b, TY_INT);
  LirInst *ci = lir_emit(b->fn, b->cur_bb, LIR_OBJ_CLS_ID, cid_v, id);
  ci->a = rv;
  ci->u.nil_msg = written_nm;

  /* Deduplicate distinct target methods so sibling subclasses sharing an override share one arm block. */
  int *uniq_mi = sp_xmalloc(sizeof(int) * (size_t)(sw.n + 1));
  int *uniq_bb = sp_xmalloc(sizeof(int) * (size_t)(sw.n + 1));
  int n_uniq = 0;
  int def_bb = lir_add_block(b);
  uniq_mi[n_uniq] = sw.default_mi;
  uniq_bb[n_uniq++] = def_bb;

  LirSwitchCase *cases = sw.n > 0 ? sp_xcalloc((size_t)sw.n, sizeof(LirSwitchCase)) : NULL;
  for (int i = 0; i < sw.n; i++) {
    int target_bb = -1;
    for (int u = 0; u < n_uniq; u++) {
      if (uniq_mi[u] == sw.arms[i].mi) { target_bb = uniq_bb[u]; break; }
    }
    if (target_bb < 0) {
      target_bb = lir_add_block(b);
      uniq_mi[n_uniq] = sw.arms[i].mi;
      uniq_bb[n_uniq++] = target_bb;
    }
    cases[i].key = sw.arms[i].cls;
    lir_edge_set(&cases[i].edge, target_bb, NULL, 0);
  }

  int merge_bb = lir_add_block(b);
  int merge_want = (!is_setter && want_val);
  Repr res_r;
  int merge_v = lir_merge_param(b, id, merge_want, merge_bb, &res_r);
  if (b->failed) {
    for (int i = 0; i < sw.n; i++) free(cases[i].edge.args);
    free(cases); free(uniq_mi); free(uniq_bb); free(raw_args); free(sw.arms);
    return -1;
  }

  /* Emit LIR_TERM_SWITCH terminator on current block (or plain JMP when all descendants inherit). */
  if (sw.n == 0) {
    free(cases);
    lir_set_jmp(b, def_bb, NULL, 0, id);
  }
  else {
    LirTerm *st = &b->fn->blocks[b->cur_bb].term;
    st->kind = LIR_TERM_SWITCH;
    st->cond = cid_v;
    st->node = id;
    lir_edge_set(&st->edge, def_bb, NULL, 0);
    st->cases = cases;
    st->ncases = sw.n;
  }

  /* Emit each unique arm block: cast self, coerce evaluated args, CALL_DIRECT, jump merge_bb. */
  int *arm_args = ac > 0 ? sp_xmalloc(sizeof(int) * (size_t)ac) : NULL;
  for (int u = 0; u < n_uniq; u++) {
    int mi = uniq_mi[u];
    Scope *cal = &b->c->scopes[mi];
    ScopeAbi cabi = repr_scope_abi(b->c, mi);
    b->cur_bb = uniq_bb[u];
    int arm_rv = lower_obj_cast(b, rv, cal->class_id, id);
    for (int k = 0; k < ac; k++) {
      LocalVar *plv = scope_local(cal, cal->pnames[k]);
      Repr pr = lir_val_repr(repr_of_slot(b->c, plv));
      arm_args[k] = lower_coerce(b, raw_args[k], pr, id);
      if (b->failed) {
        free(arm_args); free(uniq_mi); free(uniq_bb); free(raw_args); free(sw.arms);
        return -1;
      }
    }
    Repr cret = cabi.ret_void ? repr_storage(b->c, TY_POLY) : lir_val_repr(cabi.ret);
    int d = merge_want ? lir_new_val(b->fn, cret) : -1;
    LirInst *call_in = lir_emit(b->fn, b->cur_bb, LIR_CALL_DIRECT, d, id);
    call_in->u.call.callee_id = lir_snapshot_callee(b, mi, -1);
    call_in->u.call.name = written_nm;
    call_in->a = arm_rv;
    if (ac > 0) lir_inst_set_args(call_in, arm_args, ac);
    lir_jmp_merge(b, merge_bb, d, merge_want, res_r, id);
    if (b->failed) {
      free(arm_args); free(uniq_mi); free(uniq_bb); free(raw_args); free(sw.arms);
      return -1;
    }
  }

  int setter_ret = (is_setter && want_val) ? raw_args[0] : -1;
  free(arm_args); free(uniq_mi); free(uniq_bb); free(raw_args); free(sw.arms);
  b->cur_bb = merge_bb;
  return is_setter ? setter_ret : merge_v;
}

static int lower_super(LirBuild *b, int id, int want_val) {
  if (nt_ref(b->nt, id, "block") >= 0) return lir_fail(b, "super-block");
  if (dedit_site_pending(b->c, id) || cplan_refuse(b->c, id).dispatch == CP_REFUSE)
    return lir_fail(b, "super-refuse");
  if (!b->scope || b->scope->class_id < 0 || b->scope->is_cmethod)
    return lir_fail(b, "super-scope");

  NodeKind k = nt_kind(b->nt, id);
  int is_fwd = (k == NK_ForwardingSuperNode);
  int args_n = is_fwd ? -1 : nt_ref(b->nt, id, "arguments");
  int ac = 0;
  const int *av = args_n >= 0 ? nt_arr(b->nt, args_n, "arguments", &ac) : NULL;
  for (int i = 0; i < ac; i++) {
    NodeKind ak = nt_kind(b->nt, av[i]);
    if (ak == NK_SplatNode || ak == NK_KeywordHashNode ||
        ak == NK_BlockArgumentNode || ak == NK_ForwardingArgumentsNode)
      return lir_fail(b, "super-arg-shape");
  }

  CallPlan cp = cplan_user(b->c, id);
  if (cp.bsuper == BSUP_OBJ_INIT) {
    if (is_fwd) {
      if (!b->fn->abi.plain_positional || b->scope->nparams != 0)
        return lir_fail(b, "super-init-arity");
    }
    else if (ac != 0) {
      return lir_fail(b, "super-init-arity");
    }
    return want_val ? lower_const_nil_as(b, repr_storage(b->c, TY_NIL), id) : -1;
  }
  if (cp.dispatch != CP_DIRECT || cp.mi < 0 || cp.mi >= b->c->nscopes ||
      cp.bsuper != BSUP_NONE || cp.bpath != BSP_NONE ||
      cp.delegate || cp.delegate_undef || cp.method_call || cp.answers_receiver ||
      cp.vis_cell || cp.closed != 0 || cp.absent != CP_ABSENT_NONE || cp.by_name)
    return lir_fail(b, "super-plan");

  Scope *cal = &b->c->scopes[cp.mi];
  ScopeAbi cabi = repr_scope_abi(b->c, cp.mi);
  if (cal->is_cmethod || !lir_scope_callable_plain(b->c, cp.mi, 0, 0))
    return lir_fail(b, "super-callee-abi");

  int self_v = -1;
  if (cabi.takes_self) {
    self_v = lir_lower_self(b, id);
    if (b->failed) return -1;
    if (cabi.self_kind == SA_SELF_PTR) {
      Repr sr = b->fn->vals[self_v].repr;
      if (sr.kind != RK_PTR || !ty_is_object(sr.as_ty))
        return lir_fail(b, "super-self");
      int scid = ty_object_class(sr.as_ty);
      if (scid != cal->class_id) {
        if (cal->class_id < 0 || !is_descendant(b->c, scid, cal->class_id) ||
            !comp_class_is_plain_heap_obj(b->c, scid) || class_is_builtin_reopen(b->c, scid) ||
            !comp_class_is_plain_heap_obj(b->c, cal->class_id) || class_is_builtin_reopen(b->c, cal->class_id))
          return lir_fail(b, "super-self-cast");
        self_v = lower_obj_cast(b, self_v, cal->class_id, id);
      }
    }
    else if (cabi.self_kind == SA_SELF_BOXED) {
      if (!b->fn->vals[self_v].non_null) return lir_fail(b, "super-self-nil");
      self_v = lower_coerce(b, self_v, repr_storage(b->c, TY_POLY), id);
      if (b->failed) return -1;
    }
    else {
      return lir_fail(b, "super-self-kind");
    }
  }

  int *arg_vals = NULL;
  int nargs = 0;
  if (is_fwd) {
    if (!b->fn->abi.plain_positional || b->scope->nparams != cal->nparams)
      return lir_fail(b, "super-fwd-arity");
    nargs = b->scope->nparams;
    if (nargs > 0) {
      arg_vals = sp_xmalloc(sizeof(int) * (size_t)nargs);
      for (int i = 0; i < nargs; i++) {
        LocalVar *plv = cal->pnames[i] ? scope_local(cal, cal->pnames[i]) : NULL;
        if (!plv) { free(arg_vals); return lir_fail(b, "super-param-slot"); }
        Repr pr = lir_val_repr(repr_of_slot(b->c, plv));
        if (!lir_supported_repr(b->c, pr)) { free(arg_vals); return lir_fail(b, "super-param-repr"); }
        Repr lsr;
        int sid = lir_snapshot_local_by_name(b, b->scope->pnames[i], &lsr);
        if (sid < 0) { free(arg_vals); return lir_fail(b, "super-fwd-slot"); }
        int lv = lir_new_val(b->fn, lsr);
        LirInst *ld = lir_emit(b->fn, b->cur_bb, LIR_LOAD_SLOT, lv, id);
        ld->u.slot_id = sid;
        arg_vals[i] = lower_coerce(b, lv, pr, id);
        if (b->failed) { free(arg_vals); return -1; }
      }
    }
  }
  else {
    if (ac != cal->nparams) return lir_fail(b, "super-arity");
    nargs = ac;
    if (!lower_plain_call_args(b, cal, av, ac, 0, NULL, &arg_vals)) return -1;
  }

  Repr cret = cabi.ret_void ? repr_storage(b->c, TY_POLY) : lir_val_repr(cabi.ret);
  if (!cabi.ret_void && !lir_supported_repr(b->c, cret)) {
    free(arg_vals);
    return lir_fail(b, "super-ret");
  }
  int d = want_val ? lir_new_val(b->fn, cret) : -1;
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_DIRECT, d, id);
  in->u.call.callee_id = lir_snapshot_callee(b, cp.mi, -1);
  in->u.call.name = cal->name;
  in->a = cabi.takes_self ? self_v : -1;
  if (nargs > 0) lir_inst_set_args(in, arg_vals, nargs);
  free(arg_vals);
  return d;
}

static int lower_call_core(LirBuild *b, int id, int rv, const char *nm,
                           const int *av, int ac, int want_val, int recv_non_nil) {
  if (nt_ref(b->nt, id, "block") >= 0)
    return lower_iter_call(b, id, rv, -1, av, ac, want_val, recv_non_nil);
  if (nt_str(b->nt, id, "vis_enforce") || nt_str(b->nt, id, "send_blind") ||
      nt_int(b->nt, id, "dyn_arm", 0) || dedit_site_pending(b->c, id) ||
      cplan_refuse(b->c, id).dispatch == CP_REFUSE)
    return lir_fail(b, "call-context");
  for (int i = 0; i < ac; i++) {
    NodeKind ak = nt_kind(b->nt, av[i]);
    if (ak == NK_SplatNode || ak == NK_KeywordHashNode || ak == NK_BlockArgumentNode ||
        ak == NK_ForwardingArgumentsNode)
      return lir_fail(b, "call-arg-shape");
  }

  const char *written_nm = cplan_call_name(b->nt, id);
  if (!written_nm) written_nm = nm;

  /* When cplan_nil_scalar_reach(id) is true, cplan_user() skips Object/Kernel/BasicObject
     root overrides so legacy can split nil vs non-nil; decline if a root override exists. */
  if (cplan_nil_scalar_reach(b->c, id) &&
      cplan_root_method(b->c, id, core_class_name(CORE_OBJECT), written_nm, NULL) >= 0)
    return lir_fail(b, "nil-scalar-root");

  /* Visibility & runtime protected-self/vis-cell guard directly from Layer 1
     cplan_call_vis. Inside lower_call_core any `&.` nil split has already run,
     so safe-nav guard is never pending here. */
  CplanVisRefusal vis;
  cplan_call_vis(b->c, id, 0, &vis);
  if (vis.kind != CVR_NONE || vis.protected_guard >= 0 || vis.vis_guarded)
    return lir_fail(b, "visibility");

  /* 1. Direct user method call via Layer 1 CallPlan (CP_DIRECT) + ScopeAbi. */
  CallPlan cp = cplan_user(b->c, id);
  if (cp.dispatch == CP_DIRECT && cp.mi >= 0 && cp.mi < b->c->nscopes) {
    if (!cplan_is_plain_direct(&cp)) return lir_fail(b, "guarded-target");
    if (cp.via == UC_CMETH && rv >= 0) return lir_fail(b, "cmeth-expr-recv");
    Scope *cal = &b->c->scopes[cp.mi];
    ScopeAbi cabi = repr_scope_abi(b->c, cp.mi);
    int call_cls_id = -1;
    if (cabi.takes_self_cls) {
      int rn = nt_ref(b->nt, id, "receiver");
      if (rn >= 0) {
        call_cls_id = const_node_class_index(b->c, rn);
      }
      else if (b->scope->is_cmethod && b->scope->class_id >= 0 && !b->fn->abi.takes_self_cls) {
        call_cls_id = b->scope->class_id;
      }
      if (call_cls_id < 0 || cplan_rt_family(b->c, call_cls_id) ||
          (call_cls_id == comp_core_class(b->c, CORE_CLASS_REOPEN) &&
           class_reopen_own_cmethod(b->c, cp.mi)))
        return lir_fail(b, "callee-abi");
    }
    if (!lir_scope_callable_plain(b->c, cp.mi, 0, call_cls_id >= 0) || cal->nparams != ac)
      return lir_fail(b, "callee-abi");
    int rvis = SP_VIS_PUBLIC;
    if (cplan_root_closed(b->c, id, &rvis) >= 0) return lir_fail(b, "root-closed");

    if (cabi.takes_self) {
      if (rv < 0) {
        if (nt_ref(b->nt, id, "receiver") >= 0) return lir_fail(b, "implicit-recv");
        rv = lir_lower_self(b, id);
        if (b->failed) return -1;
      }
      if (cabi.self_kind != SA_SELF_PTR || b->fn->vals[rv].repr.kind != RK_PTR ||
          !ty_is_object(b->fn->vals[rv].repr.as_ty))
        return lir_fail(b, "self-type");
      int rcid = ty_object_class(b->fn->vals[rv].repr.as_ty);
      if (rcid != cal->class_id) {
        if (cal->class_id < 0 || !is_descendant(b->c, rcid, cal->class_id) ||
            !comp_class_is_plain_heap_obj(b->c, rcid) || class_is_builtin_reopen(b->c, rcid) ||
            !comp_class_is_plain_heap_obj(b->c, cal->class_id) || class_is_builtin_reopen(b->c, cal->class_id))
          return lir_fail(b, "self-type");
      }
      int nil_handled = 0;
      int nil_res = lower_nil_dispatch_guard(b, id, rv, written_nm, av, ac, want_val, recv_non_nil, 0, &nil_handled);
      if (b->failed || nil_handled) return nil_res;
      if (rcid != cal->class_id)
        rv = lower_obj_cast(b, rv, cal->class_id, id);
    }

    int is_setter = (ac == 1 && call_is_setter_assign(b->nt, id));
    int orig_rhs = -1;
    int *arg_vals = NULL;
    if (!lower_plain_call_args(b, cal, av, ac, is_setter, &orig_rhs, &arg_vals)) return -1;

    Repr cret = cabi.ret_void ? repr_storage(b->c, TY_POLY) : lir_val_repr(cabi.ret);
    if (!is_setter && !cabi.ret_void && !lir_supported_repr(b->c, cret)) {
      free(arg_vals);
      return lir_fail(b, "callee-ret");
    }
    int d = (!is_setter && want_val) ? lir_new_val(b->fn, cret) : -1;
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_DIRECT, d, id);
    in->u.call.callee_id = lir_snapshot_callee(b, cp.mi, call_cls_id);
    in->u.call.name = written_nm;
    in->a = cabi.takes_self ? rv : -1;
    if (ac > 0) lir_inst_set_args(in, arg_vals, ac);
    free(arg_vals);
    if (is_setter) return want_val ? orig_rhs : -1;
    return d;
  }
  if (cp.dispatch == CP_SWITCH || cp.dispatch == CP_PER_ARM)
    return lower_call_inst_switch(b, id, rv, written_nm, nm, av, ac, want_val, recv_non_nil);
  if (cp.dispatch != CP_NONE) return lir_fail(b, "user-dispatch");

  /* 2. Cls.new(args...) via Layer 1 CtorPlan.direct_new. */
  int recv_n = nt_ref(b->nt, id, "receiver");
  if (is_new_name(nm) && rv < 0) {
    CtorPlan ctp;
    int cid = cplan_direct_new(b->c, id, &ctp);
    if (cid < 0) return lir_fail(b, "ctor-plan");
    int imi = ctp.initm;
    Scope *isc = imi >= 0 ? &b->c->scopes[imi] : NULL;
    int need_ac = isc ? isc->nparams : 0;
    if (ac != need_ac || (isc && !lir_scope_callable_plain(b->c, imi, 0, 0)))
      return lir_fail(b, "init-abi");
    int *arg_vals = NULL;
    if (ac > 0 && !lower_plain_call_args(b, isc, av, ac, 0, NULL, &arg_vals)) return -1;
    int d = lir_new_val_ty(b, ty_object(cid));
    b->fn->vals[d].non_null = 1;
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OBJ_NEW, d, id);
    in->u.ctor_id = lir_snapshot_ctor(b, cid, imi);
    if (ac > 0) lir_inst_set_args(in, arg_vals, ac);
    free(arg_vals);
    return d;
  }

  /* 2b. Math.<fn>(x[, y]) float-returning module calls via Layer 1 cplan_math_call. */
  if (rv < 0 && recv_n >= 0) {
    CplanMathCall mc;
    if (cplan_math_call(b->c, id, ac, &mc)) {
      Repr flt_r = repr_storage(b->c, TY_FLOAT);
      int a0 = lower_val_hint(b, av[0], flt_r);
      if (b->failed || lir_terminated(b)) return -1;
      Repr a0r = b->fn->vals[a0].repr;
      if (a0r.kind != RK_SCALAR || (a0r.as_ty != TY_FLOAT && a0r.as_ty != TY_INT))
        return lir_fail(b, "math-arg");
      a0 = lower_coerce(b, a0, flt_r, av[0]);
      if (b->failed) return -1;
      int a1 = -1;
      if (ac == 2) {
        a1 = lower_val_hint(b, av[1], flt_r);
        if (b->failed || lir_terminated(b)) return -1;
        Repr a1r = b->fn->vals[a1].repr;
        if (a1r.kind != RK_SCALAR || (a1r.as_ty != TY_FLOAT && a1r.as_ty != TY_INT))
          return lir_fail(b, "math-arg");
        a1 = lower_coerce(b, a1, flt_r, av[1]);
        if (b->failed) return -1;
      }
      int d = lir_new_val_ty(b, TY_FLOAT);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_MATH, d, id);
      in->a = a0;
      in->b = a1;
      in->u.math.op = mc.op;
      return d;
    }
  }

  /* 2c. Bare Kernel#puts / Kernel#p via Layer 1 whole-hierarchy oracle + BuiltinOp.prim. */
  if (rv < 0 && recv_n < 0 && nm &&
      !std_stream_assigned(b->c, "$stdout") && !emit_io_frozen(b->c)) {
    KernelFn kf = cplan_kernel_fn(b->c, id, nm, -1, b->scope->class_id);
    int kfn_ok = (kf == KF_ALL && !(b->scope->class_id >= 0 && io_family_class(b->c, b->scope->class_id)));
    if (!kfn_ok && kf == KF_HELD && b->scope->class_id < 0 &&
        !comp_name_answered_any_side(b->c, nm) && !cplan_self_may_lack_kernel(b->c, nm)) {
      int has_io_sub = 0;
      for (int k = 0; k < b->c->nclasses; k++)
        if (io_family_class(b->c, k)) { has_io_sub = 1; break; }
      kfn_ok = !has_io_sub;
    }
    int mc_ok = 0;
    if (kfn_ok) {
      mc_ok = cplan_builtin_call(b->c, id);
      if (!mc_ok) {
        int st = cplan_main_chain_step(b->c, id, nm);
        mc_ok = (st <= EMC_CORE && st != EMC_STOP);
      }
    }
    const BuiltinOp *krow = mc_ok ? bop_kernel_fn_named(nm) : NULL;
    if (krow && krow->prim == BP_KERNEL_PUTS) {
      int *bvals = ac > 0 ? sp_xmalloc(sizeof(int) * (size_t)ac) : NULL;
      Repr poly_r = repr_storage(b->c, TY_POLY);
      for (int i = 0; i < ac; i++) {
        int v = lower_val_hint(b, av[i], poly_r);
        if (b->failed || lir_terminated(b)) { free(bvals); return -1; }
        bvals[i] = lower_coerce(b, v, poly_r, av[i]);
        if (b->failed) { free(bvals); return -1; }
      }
      if (ac == 0) {
        LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_KERNEL_PUTS, -1, id);
        in->a = -1;
      }
      else {
        for (int i = 0; i < ac; i++) {
          LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_KERNEL_PUTS, -1, id);
          in->a = bvals[i];
        }
      }
      free(bvals);
      return want_val ? lower_const_nil_as(b, poly_r, id) : -1;
    }
    if (krow && krow->prim == BP_KERNEL_P && !pp_leaves_own_inspect(b->c, nm)) {
      int *orig = ac > 0 ? sp_xmalloc(sizeof(int) * (size_t)ac) : NULL;
      int *bvals = ac > 0 ? sp_xmalloc(sizeof(int) * (size_t)ac) : NULL;
      Repr poly_r = repr_storage(b->c, TY_POLY);
      for (int i = 0; i < ac; i++) {
        int v = lower_val_hint(b, av[i], poly_r);
        if (b->failed || lir_terminated(b)) { free(orig); free(bvals); return -1; }
        orig[i] = v;
        bvals[i] = lower_coerce(b, v, poly_r, av[i]);
        if (b->failed) { free(orig); free(bvals); return -1; }
      }
      for (int i = 0; i < ac; i++) {
        LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_KERNEL_P, -1, id);
        in->a = bvals[i];
        in->u.i = (i == ac - 1) ? 1 : 0;
      }
      int ret_v = -1;
      if (want_val) {
        if (ac == 0) {
          ret_v = lower_const_nil_as(b, poly_r, id);
        }
        else if (ac == 1) {
          ret_v = orig[0];
        }
        else {
          ret_v = lir_new_val_ty(b, TY_POLY_ARRAY);
          b->fn->vals[ret_v].non_null = 1;
          LirInst *al = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_ALLOC, ret_v, id);
          al->u.alloc.ty = TY_POLY_ARRAY;
          al->u.alloc.cap = ac;
          for (int i = 0; i < ac; i++)
            lir_array_push(b, av[i], ret_v, bvals[i], NULL);
        }
      }
      free(orig);
      free(bvals);
      return ret_v;
    }
  }

  if (rv < 0 && recv_n < 0 && b->fn->abi.takes_self && nm) {
    Repr sr; int nn = 0;
    if (b->fn->abi.self_kind == SA_SELF_NIL || lir_self_repr(b->c, b->scope, b->fn->abi, &sr, &nn)) {
      rv = lir_lower_self(b, id);
      if (b->failed) return -1;
    }
  }
  if (rv < 0 || !nm) {
    char db[96];
    snprintf(db, sizeof db, "%s/%d", nm ? nm : "?", ac);
    return lir_fail_d(b, "no-recv", db);
  }
  Repr rr = b->fn->vals[rv].repr;

  /* 3. Resolve nil-receiver behavior via Layer 1 cplan_nil_lookup BEFORE
        lowering any builtin op (including nil? and !) so program-defined
        NilClass#* methods run instead of trapping or using builtin rules. */
  const BuiltinOp *any_row = (ac == 0) ? bop_find(BOP_ANY_RECV, written_nm, 0, 0) : NULL;
  int is_any_pred = any_row && (any_row->prim == BP_NIL_Q || any_row->prim == BP_NOT);
  if (is_any_pred && any_row->prim == BP_NIL_Q) {
    if (ty_is_object(rr.as_ty) &&
        class_is_blank_slate(b->c, ty_object_class(rr.as_ty)) &&
        cplan_class_kernel(b->c, ty_object_class(rr.as_ty)) != KERN_HAS)
      return lir_fail(b, "blank-slate");
    if (rr.kind == RK_BOXED && program_has_blank_slate(b->c))
      return lir_fail(b, "blank-slate");
  }
  {
    int nil_handled = 0;
    int allow_nil_bi = is_any_pred || is_eq_or_ne(written_nm);
    int nil_res = lower_nil_dispatch_guard(b, id, rv, written_nm, av, ac, want_val, recv_non_nil, allow_nil_bi, &nil_handled);
    if (b->failed || nil_handled) return nil_res;
  }

  /* 4. Universal predicates (`nil?` and `!`) via BOP_ANY_RECV BuiltinOp rows.
        cplan_user() at step 1 and cplan_nil_lookup() at step 3 already handled
        all user/Object/Kernel/BasicObject/NilClass overrides. */
  if (is_any_pred) {
    if (any_row->prim == BP_NIL_Q) return lower_is_nil(b, rv, id);
    return lir_negate_bool(b, lower_truthy(b, rv, id), id);
  }

  /* 4b. Plain user-object attr_reader / attr_writer / Struct / Data field access
         and BasicObject pointer-identity `==` / `!=` via Layer 1 plans. */
  if (rr.kind == RK_PTR && ty_is_object(rr.as_ty)) {
    int cid = ty_object_class(rr.as_ty);
    const char *call_nm = nt_str(b->nt, id, "name");
    if (!call_nm) call_nm = nm;
    int allow_private = (recv_n < 0 || nt_kind(b->nt, recv_n) == NK_SelfNode);

    if (ac == 0 || ac == 1) {
      CplanAttrAccess aa;
      if (cplan_attr_access(b->c, id, cid, call_nm, ac == 1, allow_private, &aa)) {
        if (aa.slot_ty == TY_STRING && !aa.slot_handle)
          return lir_fail(b, "attr-str-bytes");
        Repr fr = aa.has_nilbit ? lir_opt_repr(b->c, aa.slot_ty)
                                : lir_val_repr(repr_storage(b->c, aa.slot_ty));
        if (!lir_supported_repr(b->c, fr)) return lir_fail(b, "attr-repr");
        if (!aa.has_nilbit && (fr.kind == RK_PTR || fr.as_ty == TY_SYMBOL)) fr.may_nil = 1;
        int fid = lir_snapshot_field(b, &aa, fr);
        if (fid < 0) return lir_fail(b, "attr-field");
        if (ac == 0) {
          int d = lir_new_val(b->fn, fr);
          LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OBJ_FIELD_GET, d, id);
          in->a = rv;
          in->u.field.field_id = fid;
          in->u.field.nil_msg = written_nm;
          return d;
        }
        int rhs = lower_val_hint(b, av[0], fr);
        if (b->failed || lir_terminated(b)) return -1;
        int store_v = lower_coerce(b, rhs, fr, av[0]);
        if (b->failed) return -1;
        LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OBJ_FIELD_SET, -1, id);
        in->a = rv;
        in->b = store_v;
        in->u.field.field_id = fid;
        in->u.field.nil_msg = written_nm;
        return want_val ? rhs : -1;
      }
    }

    int is_ne = 0;
    if (ac == 1 && rr.kind == RK_PTR && cplan_obj_identity_eq(b->c, id, cid, allow_private, &is_ne)) {
      int rhs = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr rhr = b->fn->vals[rhs].repr;
      if (rhr.as_ty == TY_NIL) {
        int is_nil = lower_is_nil(b, rv, id);
        return is_ne ? lir_negate_bool(b, is_nil, id) : is_nil;
      }
      if (rhr.kind == RK_PTR && ty_is_object(rhr.as_ty)) {
        int d = lir_new_val_ty(b, TY_BOOL);
        LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_PTR_EQ, d, id);
        in->a = rv;
        in->b = rhs;
        in->u.i = is_ne ? 1 : 0;
        return d;
      }
      if (rhr.kind != RK_BOXED &&
          (b->fn->vals[rv].non_null || !lir_val_may_be_nil(b->fn, rhs, 0))) {
        int d = lir_new_val_ty(b, TY_BOOL);
        lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, d, id)->u.i = is_ne ? 1 : 0;
        return d;
      }
      return lir_fail(b, "obj-eq-rhs");
    }
  }

  /* 5. Single Layer 1 BuiltinOp row dispatch by written selector (zero name
        chains, zero second table, zero was_at hack, zero << shift-vs-append).
        Desugared Array#first / Array#last rewrite 0-arg calls into 1-arg `[]`
        on Arrays, so retry the desugared selector only on Arrays. */
  int row_ac = 0;
  TyKind bop_rt = ty_is_obj_array(rr.as_ty) ? BOP_ANY_ARRAY : rr.as_ty;
  const BuiltinOp *row = cplan_builtin_op_row(b->c, id, bop_rt, written_nm, 0, &row_ac);
  if ((!row || row->prim == BP_NONE || row_ac != ac) && written_nm != nm &&
      (ty_is_array(rr.as_ty) || ty_is_obj_array(rr.as_ty)))
    row = cplan_builtin_op_row(b->c, id, bop_rt, nm, 0, &row_ac);
  if (!row || row->prim == BP_NONE || row_ac != ac) {
    char db[96];
    snprintf(db, sizeof db, "%s#%s/%d", ty_name(rr.as_ty), written_nm ? written_nm : "?", ac);
    return lir_fail_d(b, "builtin-row", db);
  }

  LirBinOp binop;
  if (lir_prim_to_binop(row->prim, &binop)) {
    if (ac != 1) return lir_fail(b, "binop-arity");
    int rhs = lower_val(b, av[0]);
    if (b->failed || lir_terminated(b)) return -1;
    return lower_scalar_binop(b, id, binop, written_nm, row, rv, rhs);
  }

  switch (row->prim) {
    case BP_NEG:
    case BP_BNOT: {
      if (ac != 0) return lir_fail(b, "unop-arity");
      if (row->prim == BP_BNOT && rr.as_ty != TY_INT) return lir_fail(b, "bnot-type");
      if (rr.as_ty == TY_INT) {
        Repr nr = repr_of(b->c, id);
        if (nr.as_ty != TY_INT || nr.big || nr.kind == RK_BOXED)
          return lir_fail(b, "int-wide");
      }
      int v = lower_opt_unwrap_recv(b, rv, written_nm, id);
      if (b->failed) return -1;
      int d = lir_new_val_ty(b, rr.as_ty);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_UNOP, d, id);
      in->u.unop = (row->prim == BP_NEG) ? LUN_NEG : LUN_BNOT;
      in->a = v;
      return d;
    }
    case BP_STR_PLUS: {
      if (ac != 1) return lir_fail(b, "str-plus-arity");
      int rhs = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      return lower_scalar_binop(b, id, LBIN_ADD, written_nm, row, rv, rhs);
    }
    case BP_STR_LEN:
      if (ac != 0 || rr.kind != RK_PTR) return lir_fail(b, "str-len-shape");
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, repr_storage(b->c, TY_INT), 0);
    case BP_INT_TO_FLOAT:
      if (ac != 0 || rr.kind != RK_SCALAR || rr.as_ty != TY_INT) return lir_fail(b, "int-to-f-shape");
      return lower_coerce(b, rv, repr_storage(b->c, TY_FLOAT), id);
    case BP_FLOAT_TO_INT: {
      if (ac != 0 || rr.kind != RK_SCALAR || rr.as_ty != TY_FLOAT) return lir_fail(b, "float-to-i-shape");
      Repr nr = repr_of(b->c, id);
      Repr dr = (nr.kind == RK_BOXED || nr.big || nr.as_ty != TY_INT)
                  ? repr_storage(b->c, TY_POLY) : repr_storage(b->c, TY_INT);
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, dr, 0);
    }
    case BP_STR_GETBYTE: {
      if (ac != 1 || rr.kind != RK_PTR || rr.as_ty != TY_STRING) return lir_fail(b, "str-getbyte-shape");
      int idx = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr ir = b->fn->vals[idx].repr;
      if (ir.as_ty != TY_INT ||
          !(ir.kind == RK_SCALAR || (ir.kind == RK_OPT && b->fn->vals[rv].non_null)))
        return lir_fail(b, "str-getbyte-idx");
      idx = lower_index_int(b, idx, av[0]);
      if (b->failed) return -1;
      return emit_lir_call_op(b, id, row, written_nm, rv, idx, lir_opt_repr(b->c, TY_INT), 0);
    }
    case BP_STR_SLICE: {
      if ((ac != 1 && ac != 2) || rr.kind != RK_PTR || rr.as_ty != TY_STRING)
        return lir_fail(b, "str-slice-shape");
      int idx = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      int len = -1;
      if (ac == 2) {
        len = lower_val(b, av[1]);
        if (b->failed || lir_terminated(b)) return -1;
      }
      int rv_nn = b->fn->vals[rv].non_null;
      Repr ir = b->fn->vals[idx].repr;
      if (ir.as_ty != TY_INT || !(ir.kind == RK_SCALAR || (ir.kind == RK_OPT && rv_nn)))
        return lir_fail(b, "str-slice-idx");
      if (ac == 2) {
        Repr lr = b->fn->vals[len].repr;
        if (lr.as_ty != TY_INT || !(lr.kind == RK_SCALAR || (lr.kind == RK_OPT && rv_nn)))
          return lir_fail(b, "str-slice-len");
      }
      idx = lower_index_int(b, idx, av[0]);
      if (b->failed) return -1;
      if (ac == 2) {
        len = lower_index_int(b, len, av[1]);
        if (b->failed) return -1;
      }
      Repr ret_r = lir_val_repr(repr_storage(b->c, TY_STRING));
      ret_r.may_nil = 1;
      int d = lir_new_val(b->fn, ret_r);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_OP, d, id);
      in->u.bop.row = row;
      in->u.bop.nil_msg = written_nm;
      in->a = rv;
      in->b = idx;
      in->c_op = len;
      return d;
    }
    case BP_STR_INCLUDE:
    case BP_STR_END_WITH: {
      if (ac != 1 || rr.kind != RK_PTR || rr.as_ty != TY_STRING) return lir_fail(b, "str-pred-shape");
      int sub = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr sr = b->fn->vals[sub].repr;
      if (sr.as_ty == TY_NIL) {
        Repr sn = lir_val_repr(repr_storage(b->c, TY_STRING));
        sn.may_nil = 1;
        sub = lower_const_nil_as(b, sn, av[0]);
      }
      else if (sr.kind != RK_PTR || sr.as_ty != TY_STRING) {
        return lir_fail(b, "str-pred-arg");
      }
      return emit_lir_call_op(b, id, row, written_nm, rv, sub, repr_storage(b->c, TY_BOOL), 0);
    }
    case BP_TO_S: {
      if (ac != 0) return lir_fail(b, "to-s-arity");
      if (rr.kind == RK_PTR && rr.as_ty == TY_STRING && !lir_val_may_be_nil(b->fn, rv, recv_non_nil))
        return rv;
      if (rr.kind == RK_SCALAR && (rr.as_ty == TY_INT || rr.as_ty == TY_FLOAT)) {
        int d = lir_new_val_ty(b, TY_STRING);
        b->fn->vals[d].non_null = 1;
        LirInst *ts = lir_emit(b->fn, b->cur_bb, LIR_TO_S, d, id);
        ts->a = rv;
        return d;
      }
      return lir_fail(b, "to-s-shape");
    }
    case BP_STR_APPEND: {
      if (ac != 1 || rr.as_ty != TY_STRING || rr.kind != RK_PTR) return lir_fail(b, "str-append-shape");
      int rhs = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr rhr = b->fn->vals[rhs].repr;
      if (rhr.as_ty != TY_STRING || rhr.kind != RK_PTR) return lir_fail(b, "str-append-rhs");
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_STR_APPEND, -1, id);
      in->a = rv;
      in->b = rhs;
      in->u.str_append_allow_nil = 0;
      return rv;
    }

    case BP_ZERO_TEMPLATE: {
      if (ac != 0) return lir_fail(b, "zero-arity");
      Repr nr = repr_of(b->c, id);
      if (nr.big || (row->result == TY_INT && (nr.kind == RK_BOXED || nr.as_ty != TY_INT)))
        return lir_fail(b, "int-wide");
      int v = (rr.kind == RK_OPT) ? lower_opt_unwrap_recv(b, rv, written_nm, id) : rv;
      if (b->failed) return -1;
      Repr ret_r = lir_val_repr(repr_storage(b->c, row->result));
      if (!lir_supported_repr(b->c, ret_r)) return lir_fail(b, "zero-ret");
      if (row->flags & BOPF_MAY_NIL) ret_r.may_nil = 1;
      int d = emit_lir_call_op(b, id, row, written_nm, v, -1, ret_r, 0);
      if (d >= 0 && !(row->flags & BOPF_MAY_NIL) && (row->result == TY_STRING || row->result == TY_SYMBOL))
        b->fn->vals[d].non_null = 1;
      return d;
    }

    case BP_ARR_LEN:
      if (ac != 0 || rr.kind != RK_PTR) return lir_fail(b, "arr-len-shape");
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, repr_storage(b->c, TY_INT), 0);
    case BP_ARR_EMPTY:
      if (ac != 0 || rr.kind != RK_PTR) return lir_fail(b, "arr-empty-shape");
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, repr_storage(b->c, TY_BOOL), 0);
    case BP_ARR_FIRST:
    case BP_ARR_LAST: {
      if (ac != 0 || rr.kind != RK_PTR) return lir_fail(b, "arr-end-shape");
      TyKind et = ty_array_elem(rr.as_ty);
      Repr nr = repr_of(b->c, id);
      int opt = (et == TY_INT || et == TY_FLOAT) && nr.opt_producer;
      Repr res_r = opt ? lir_opt_repr(b->c, et) : lir_val_repr(repr_storage(b->c, et));
      if (!opt && (res_r.kind == RK_PTR || res_r.as_ty == TY_SYMBOL)) res_r.may_nil = 1;
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, res_r, (unsigned char)opt);
    }
    case BP_ARR_GET: {
      if (ac != 1 || rr.kind != RK_PTR) return lir_fail(b, "arr-get-shape");
      int iv = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      if (b->fn->vals[iv].repr.as_ty != TY_INT || b->fn->vals[iv].repr.kind != RK_SCALAR)
        return lir_fail(b, "arr-idx");
      TyKind et = ty_array_elem(rr.as_ty);
      Repr nr = repr_of(b->c, id);
      int opt = (et == TY_INT || et == TY_FLOAT) && nr.opt_producer;
      Repr res_r = opt ? lir_opt_repr(b->c, et) : lir_val_repr(repr_storage(b->c, et));
      if (!opt && (res_r.kind == RK_PTR || res_r.as_ty == TY_SYMBOL)) res_r.may_nil = 1;
      int d = lir_new_val(b->fn, res_r);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_GET, d, id);
      in->a = rv; in->b = iv;
      in->u.get.opt = (unsigned char)opt;
      in->u.get.nil_msg = written_nm;
      return d;
    }
    case BP_ARR_SET: {
      if (ac != 2 || rr.kind != RK_PTR) return lir_fail(b, "arr-set-shape");
      int iv = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      TyKind et = ty_array_elem(rr.as_ty);
      int vv = lower_val_hint(b, av[1], lir_val_repr(repr_storage(b->c, et)));
      if (b->failed || lir_terminated(b)) return -1;
      if (b->fn->vals[iv].repr.as_ty != TY_INT || b->fn->vals[iv].repr.kind != RK_SCALAR)
        return lir_fail(b, "arr-idx");
      int sv = lir_coerce_elem(b, vv, et, av[1]);
      if (b->failed) return -1;
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_SET, -1, id);
      in->a = rv; in->b = iv; in->c_op = sv;
      return vv;
    }
    case BP_ARR_PUSH: {
      if (rr.kind != RK_PTR || ac != 1) return lir_fail(b, "arr-push-shape");
      if (ty_is_ptr_array(rr.as_ty)) {
        if (cplan_user(b->c, id).dispatch != CP_NONE || repr_as_ty(b->c, id) == TY_POLY_ARRAY)
          return lir_fail(b, "arr-push-shape");
        TyKind et = ty_array_elem(rr.as_ty);
        int vv = lower_val_hint(b, av[0], lir_val_repr(repr_storage(b->c, et)));
        if (b->failed || lir_terminated(b)) return -1;
        vv = lir_coerce_elem(b, vv, et, av[0]);
        if (b->failed) return -1;
        lir_array_push(b, id, rv, vv, written_nm);
        return rv;
      }
      if (cplan_array_push(b->c, id, rr.as_ty, row) != CP_PUSH_ONE)
        return lir_fail(b, "arr-push-shape");
      int vv = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr vr = b->fn->vals[vv].repr;
      ArrayPushPlan p = repr_array_push(rr.as_ty, vr);
      if (p.input == AP_CHECK) {
        if (vr.kind != RK_BOXED) return lir_fail(b, "arr-push-check");
      }
      else if (p.input == AP_UNRESOLVED) {
        return lir_fail(b, "arr-push-unresolved");
      }
      else {
        vv = lir_coerce_elem(b, vv, p.element, av[0]);
        if (b->failed) return -1;
      }
      lir_array_push(b, id, rv, vv, written_nm);
      return rv;
    }

    case BP_HASH_LEN:
      if (ac != 0 || rr.kind != RK_PTR) return lir_fail(b, "hash-len-shape");
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, repr_storage(b->c, TY_INT), 0);
    case BP_HASH_EMPTY:
      if (ac != 0 || rr.kind != RK_PTR) return lir_fail(b, "hash-empty-shape");
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, repr_storage(b->c, TY_BOOL), 0);
    case BP_HASH_GET: {
      if (ac != 1 || rr.kind != RK_PTR) return lir_fail(b, "hash-get-shape");
      if (recv_n >= 0 && prog_has_hash_default_block(b->c)) return lir_fail(b, "hash-default-block");
      TyKind kt = ty_hash_key(rr.as_ty), vt = ty_hash_val(rr.as_ty);
      int kv = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      if (!lir_hash_key_ok(b->fn, kv, kt)) return lir_fail(b, "hash-key");
      if (kt == TY_POLY) kv = lower_coerce(b, kv, repr_storage(b->c, TY_POLY), av[0]);
      if (b->failed) return -1;
      Repr nr = repr_of(b->c, id);
      int opt = (vt == TY_INT || vt == TY_FLOAT) && nr.opt_producer;
      Repr res_r = opt ? lir_opt_repr(b->c, vt) : lir_val_repr(repr_storage(b->c, vt));
      if (!opt && (res_r.kind == RK_PTR || res_r.as_ty == TY_SYMBOL)) res_r.may_nil = 1;
      int d = lir_new_val(b->fn, res_r);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_HASH_GET, d, id);
      in->a = rv; in->b = kv;
      in->u.get.opt = (unsigned char)opt;
      in->u.get.nil_msg = written_nm;
      return d;
    }
    case BP_HASH_SET: {
      if (ac != 2 || rr.kind != RK_PTR) return lir_fail(b, "hash-set-shape");
      TyKind kt = ty_hash_key(rr.as_ty), vt = ty_hash_val(rr.as_ty);
      int kv = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      int vv = lower_val(b, av[1]);
      if (b->failed || lir_terminated(b)) return -1;
      if (!lir_hash_key_ok(b->fn, kv, kt)) return lir_fail(b, "hash-key");
      if (kt == TY_POLY) kv = lower_coerce(b, kv, repr_storage(b->c, TY_POLY), av[0]);
      int sv = lir_coerce_elem(b, vv, vt, av[1]);
      if (b->failed) return -1;
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_HASH_SET, -1, id);
      in->a = rv; in->b = kv; in->c_op = sv;
      return vv;
    }
    case BP_HASH_HAS_KEY: {
      if (ac != 1 || rr.kind != RK_PTR) return lir_fail(b, "hash-key-shape");
      TyKind kt = ty_hash_key(rr.as_ty);
      int kv = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      if (!lir_hash_key_ok(b->fn, kv, kt)) return lir_fail(b, "hash-key");
      if (kt == TY_POLY) kv = lower_coerce(b, kv, repr_storage(b->c, TY_POLY), av[0]);
      if (b->failed) return -1;
      int d = lir_new_val_ty(b, TY_BOOL);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_HASH_HAS_KEY, d, id);
      in->a = rv; in->b = kv;
      in->u.nil_msg = written_nm;
      return d;
    }
    default:
      return lir_fail(b, "builtin-prim");
  }
}

/* ---- Integer Case/When -> LIR_TERM_SWITCH ---- */

static int lower_int_case(LirBuild *b, int id, int want_val) {
  int pred_n = nt_ref(b->nt, id, "predicate");
  if (pred_n < 0) return lir_fail(b, "case-no-pred");
  int conds_n = 0;
  const int *whens = nt_arr(b->nt, id, "conditions", &conds_n);
  if (conds_n <= 0) return lir_fail(b, "case-empty");
  int else_n = nt_ref(b->nt, id, "else_clause");

  if (lir_implied_has_user(b->c, id, -1, TY_INT, "===") ||
      lir_implied_has_user(b->c, id, -1, TY_INT, "=="))
    return lir_fail(b, "case-eqq-override");

  int total_keys = 0;
  for (int i = 0; i < conds_n; i++) {
    if (nt_kind(b->nt, whens[i]) != NK_WhenNode) return lir_fail(b, "case-when");
    int nwc = 0;
    const int *wc = nt_arr(b->nt, whens[i], "conditions", &nwc);
    if (nwc <= 0) return lir_fail(b, "case-when-empty");
    for (int j = 0; j < nwc; j++) {
      if (nt_kind(b->nt, wc[j]) != NK_IntegerNode || nt_str(b->nt, wc[j], "bigval"))
        return lir_fail(b, "case-non-int");
      total_keys++;
    }
  }

  int pv = lower_val(b, pred_n);
  if (b->failed || lir_terminated(b)) return -1;
  if (b->fn->vals[pv].repr.as_ty != TY_INT || b->fn->vals[pv].repr.kind != RK_SCALAR)
    return lir_fail(b, "case-pred-type");

  int switch_bb = b->cur_bb;
  int *arm_bbs = sp_xmalloc(sizeof(int) * (size_t)conds_n);
  for (int i = 0; i < conds_n; i++) arm_bbs[i] = lir_add_block(b);
  int def_bb = lir_add_block(b);
  int merge_bb = lir_add_block(b);
  Repr res_r;
  int merge_v = lir_merge_param(b, id, want_val, merge_bb, &res_r);
  if (b->failed) { free(arm_bbs); return -1; }

  long long *seen = sp_xmalloc(sizeof(long long) * (size_t)total_keys);
  int nseen = 0;
  LirTerm *st = &b->fn->blocks[switch_bb].term;
  st->kind = LIR_TERM_SWITCH;
  st->cond = pv;
  st->node = id;
  lir_edge_set(&st->edge, def_bb, NULL, 0);

  for (int i = 0; i < conds_n; i++) {
    int nwc = 0;
    const int *wc = nt_arr(b->nt, whens[i], "conditions", &nwc);
    for (int j = 0; j < nwc; j++) {
      long long k = nt_int(b->nt, wc[j], "value", 0);
      int dup = 0;
      for (int s = 0; s < nseen; s++) if (seen[s] == k) { dup = 1; break; }
      if (!dup) {
        seen[nseen++] = k;
        lir_term_add_case(st, k, arm_bbs[i], NULL, 0);
      }
    }
  }
  free(seen);

  int any_reaches_merge = 0;
  for (int i = 0; i < conds_n; i++) {
    b->cur_bb = arm_bbs[i];
    int av = lower_stmts_hint(b, nt_ref(b->nt, whens[i], "statements"), want_val, res_r);
    if (b->failed) { free(arm_bbs); return -1; }
    if (!lir_terminated(b)) {
      lir_jmp_merge(b, merge_bb, av, want_val, res_r, whens[i]);
      if (b->failed) { free(arm_bbs); return -1; }
      any_reaches_merge = 1;
    }
  }
  free(arm_bbs);

  b->cur_bb = def_bb;
  int dv = else_n >= 0 ? lower_stmts_hint(b, nt_ref(b->nt, else_n, "statements"), want_val, res_r) : -1;
  if (b->failed) return -1;
  if (!lir_terminated(b)) {
    lir_jmp_merge(b, merge_bb, dv, want_val, res_r, id);
    if (b->failed) return -1;
    any_reaches_merge = 1;
  }

  b->cur_bb = merge_bb;
  if (!any_reaches_merge) lir_set_unreachable(b, id);
  return merge_v;
}

/* Vertical exception-region spike:
   1. `begin; body; rescue; handler; end` (bare StandardError rescue, no else/ensure/retry/binding)
   2. `begin; body; ensure; cleanup; end` (non-nested, no rescue/else; deferred `return` inside
      body carried via SSA block parameters on `ensure_bb` with zero C flag boilerplate). */
static void lir_jmp_ensure(LirBuild *b, int kind, int exc_v, int ret_v, int norm_v, int node) {
  int args[4];
  int na = 0;
  int kv = lir_new_val_ty(b, TY_INT);
  lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, kv, node)->u.i = kind;
  args[na++] = kv;
  args[na++] = (exc_v >= 0) ? exc_v : lower_const_nil_as(b, repr_storage(b->c, TY_POLY), node);
  if (!b->fn->abi.ret_void) {
    Repr rr = lir_val_repr(b->fn->abi.ret);
    args[na++] = (ret_v >= 0) ? lower_coerce(b, ret_v, rr, node) : lower_const_default_as(b, rr, node);
  }
  if (b->ensure_want_val) {
    args[na++] = (norm_v >= 0) ? lower_coerce(b, norm_v, b->ensure_norm_r, node)
                               : lower_const_default_as(b, b->ensure_norm_r, node);
  }
  if (b->failed) return;
  lir_set_jmp(b, b->ensure_bb, args, na, node);
}

static int lower_begin_exc(LirBuild *b, int id, int want_val) {
  int body_n   = nt_ref(b->nt, id, "statements");
  int rescue_n = nt_ref(b->nt, id, "rescue_clause");
  int else_n   = nt_ref(b->nt, id, "else_clause");
  int ensure_n = nt_ref(b->nt, id, "ensure_clause");
  if (else_n >= 0) return lir_fail(b, "begin-exc");
  if (rescue_n >= 0 && ensure_n >= 0) return lir_fail(b, "begin-exc");
  if (b->in_ensure_body) return lir_fail(b, "begin-exc");

  if (rescue_n >= 0) {
    int nexc = 0;
    nt_arr(b->nt, rescue_n, "exceptions", &nexc);
    if (nexc != 0 || nt_ref(b->nt, rescue_n, "reference") >= 0 ||
        nt_ref(b->nt, rescue_n, "subsequent") >= 0 ||
        vp_first_jump(b->nt, rescue_n, VJ_RETRY) >= 0)
      return lir_fail(b, "begin-exc");

    int catch_bb   = lir_add_block(b);
    int rescue_bb  = lir_add_block(b);
    int reraise_bb = lir_add_block(b);
    int merge_bb   = lir_add_block(b);
    Repr res_r;
    int merge_v = lir_merge_param(b, id, want_val, merge_bb, &res_r);
    if (b->failed) return -1;

    int sv_unwind = b->cur_unwind_bb;
    b->cur_unwind_bb = catch_bb;
    int try_bb = lir_add_block(b);
    lir_set_try(b, try_bb, catch_bb, id);

    b->cur_bb = try_bb;
    b->exc_depth++;
    int bv = lower_stmts(b, body_n, want_val);
    b->exc_depth--;
    b->cur_unwind_bb = sv_unwind;
    if (b->failed) return -1;
    int any_merge = 0;
    if (!lir_terminated(b)) {
      int mv = -1;
      if (want_val) {
        mv = (bv >= 0) ? lower_coerce(b, bv, res_r, id) : lower_const_nil_as(b, res_r, id);
        if (b->failed) return -1;
      }
      lir_emit(b->fn, b->cur_bb, LIR_EXC_POP, -1, id);
      lir_set_jmp1(b, merge_bb, mv, id);
      any_merge = 1;
    }

    b->cur_bb = catch_bb;
    lir_emit(b->fn, b->cur_bb, LIR_EXC_LAND, -1, id);
    int matched = lir_new_val_ty(b, TY_BOOL);
    lir_emit(b->fn, b->cur_bb, LIR_EXC_MATCH_STD, matched, rescue_n);
    lir_set_branch(b, matched, rescue_bb, reraise_bb, rescue_n);

    b->cur_bb = reraise_bb;
    lir_set_reraise(b, -1, rescue_n);

    b->cur_bb = rescue_bb;
    lir_emit(b->fn, b->cur_bb, LIR_EXC_RESCUE_ENTER, -1, rescue_n);
    b->rescue_depth++;
    int rv = lower_stmts(b, nt_ref(b->nt, rescue_n, "statements"), want_val);
    b->rescue_depth--;
    if (b->failed) return -1;
    if (!lir_terminated(b)) {
      int mv = -1;
      if (want_val) {
        mv = (rv >= 0) ? lower_coerce(b, rv, res_r, id) : lower_const_nil_as(b, res_r, id);
        if (b->failed) return -1;
      }
      lir_emit(b->fn, b->cur_bb, LIR_EXC_RESCUE_EXIT, -1, rescue_n);
      lir_set_jmp1(b, merge_bb, mv, id);
      any_merge = 1;
    }

    b->cur_bb = merge_bb;
    if (!any_merge) lir_set_unreachable(b, id);
    return merge_v;
  }

  /* `begin; body; ensure; cleanup; end` */
  if (b->ensure_active || g_debug) return lir_fail(b, "begin-exc");
  int ens_stmts = nt_ref(b->nt, ensure_n, "statements");
  if (ens_stmts >= 0 && vp_first_jump(b->nt, ens_stmts, VJ_ALL) >= 0)
    return lir_fail(b, "begin-exc");

  int catch_bb   = lir_add_block(b);
  int ensure_bb  = lir_add_block(b);
  int after_bb   = lir_add_block(b);
  int ret_bb     = lir_add_block(b);
  int reraise_bb = lir_add_block(b);

  Repr norm_r = {0};
  int after_v = lir_merge_param(b, id, want_val, after_bb, &norm_r);
  if (b->failed) return -1;
  int has_norm = (after_v >= 0);

  int p_kind = lir_block_add_param(b->fn, ensure_bb, repr_storage(b->c, TY_INT));
  int p_exc  = lir_block_add_param(b->fn, ensure_bb, repr_storage(b->c, TY_POLY));
  int p_ret  = !b->fn->abi.ret_void ? lir_block_add_param(b->fn, ensure_bb, lir_val_repr(b->fn->abi.ret)) : -1;
  int p_val  = has_norm ? lir_block_add_param(b->fn, ensure_bb, norm_r) : -1;

  int sv_unwind = b->cur_unwind_bb;
  b->cur_unwind_bb = catch_bb;
  int try_bb = lir_add_block(b);
  lir_set_try(b, try_bb, catch_bb, id);

  b->ensure_active      = 1;
  b->ensure_bb          = ensure_bb;
  b->ensure_want_val    = has_norm;
  b->ensure_norm_r      = norm_r;
  b->ensure_exc_base    = b->exc_depth;
  b->ensure_rescue_base = b->rescue_depth;

  b->cur_bb = try_bb;
  b->exc_depth++;
  int bv = lower_stmts(b, body_n, has_norm);
  b->exc_depth--;
  b->cur_unwind_bb = sv_unwind;
  if (b->failed) { b->ensure_active = 0; return -1; }
  int norm_reached = 0;
  if (!lir_terminated(b)) {
    int nv = -1;
    if (has_norm) {
      nv = (bv >= 0) ? lower_coerce(b, bv, norm_r, id) : lower_const_nil_as(b, norm_r, id);
      if (b->failed) { b->ensure_active = 0; return -1; }
    }
    lir_emit(b->fn, b->cur_bb, LIR_EXC_POP, -1, id);
    lir_jmp_ensure(b, 0, -1, -1, nv, id);
    if (b->failed) { b->ensure_active = 0; return -1; }
    norm_reached = 1;
  }
  b->ensure_active = 0;

  b->cur_bb = catch_bb;
  lir_emit(b->fn, b->cur_bb, LIR_EXC_LAND, -1, id);
  int sv = lir_new_val(b->fn, repr_storage(b->c, TY_POLY));
  lir_emit(b->fn, b->cur_bb, LIR_EXC_SAVE, sv, id);
  b->ensure_want_val = has_norm;
  b->ensure_norm_r   = norm_r;
  b->ensure_bb       = ensure_bb;
  lir_jmp_ensure(b, 2, sv, -1, -1, id);
  if (b->failed) return -1;

  b->cur_bb = ensure_bb;
  int eslot = b->fn->n_ensure_slots++;
  LirInst *eent = lir_emit(b->fn, b->cur_bb, LIR_ENSURE_ENTER, -1, ensure_n);
  eent->a = p_exc;
  eent->u.ensure_slot = eslot;
  b->in_ensure_body++;
  lower_stmts(b, ens_stmts, 0);
  b->in_ensure_body--;
  if (b->failed) return -1;
  if (!lir_terminated(b)) {
    LirInst *eext = lir_emit(b->fn, b->cur_bb, LIR_ENSURE_EXIT, -1, ensure_n);
    eext->u.ensure_slot = eslot;
    LirTerm *st = &b->fn->blocks[b->cur_bb].term;
    st->kind = LIR_TERM_SWITCH;
    st->cond = p_kind;
    st->node = ensure_n;
    lir_edge_set(&st->edge, reraise_bb, NULL, 0);
    if (norm_reached) {
      if (has_norm) lir_term_add_case(st, 0, after_bb, &p_val, 1);
      else lir_term_add_case(st, 0, after_bb, NULL, 0);
    }
    lir_term_add_case(st, 1, ret_bb, NULL, 0);
  }

  b->cur_bb = ret_bb;
  for (int i = 0; i < b->exc_depth; i++) lir_emit(b->fn, b->cur_bb, LIR_EXC_POP, -1, ensure_n);
  for (int i = 0; i < b->rescue_depth; i++) lir_emit(b->fn, b->cur_bb, LIR_EXC_RESCUE_EXIT, -1, ensure_n);
  lir_set_ret(b, p_ret, ensure_n);

  b->cur_bb = reraise_bb;
  lir_set_reraise(b, p_exc, ensure_n);

  b->cur_bb = after_bb;
  if (!norm_reached) lir_set_unreachable(b, id);
  return after_v;
}

static int lower_array_literal(LirBuild *b, int id, TyKind hint_at) {
  int n = 0;
  const int *el = nt_arr(b->nt, id, "elements", &n);
  Repr ar = (hint_at != TY_UNKNOWN) ? lir_val_repr(repr_storage(b->c, hint_at)) : repr_of(b->c, id);
  TyKind at = ar.as_ty;
  if (n == 0 && (ar.untyped || at == TY_UNKNOWN || at == TY_VOID)) {
    at = TY_POLY_ARRAY;
    ar = lir_val_repr(repr_storage(b->c, at));
  }
  if (!(at == TY_INT_ARRAY || at == TY_FLOAT_ARRAY ||
        at == TY_STR_ARRAY || at == TY_POLY_ARRAY ||
        (ty_is_ptr_array(at) && lir_supported_repr(b->c, ar))))
    return lir_fail(b, "array-kind");
  TyKind et = ty_array_elem(at);
  Repr elem_hint = lir_val_repr(repr_storage(b->c, et));
  int *vals = n > 0 ? sp_xmalloc(sizeof(int) * (size_t)n) : NULL;
  for (int i = 0; i < n; i++) {
    if (nt_kind(b->nt, el[i]) == NK_SplatNode) { free(vals); return lir_fail(b, "array-splat"); }
    int v = lower_val_hint(b, el[i], elem_hint);
    if (b->failed || lir_terminated(b)) { free(vals); return -1; }
    v = lir_coerce_elem(b, v, et, el[i]);
    if (b->failed) { free(vals); return -1; }
    vals[i] = v;
  }
  int d = lir_new_val_ty(b, at);
  b->fn->vals[d].non_null = 1;
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_ALLOC, d, id);
  in->u.alloc.ty = at;
  in->u.alloc.cap = n;
  for (int i = 0; i < n; i++)
    lir_array_push(b, el[i], d, vals[i], NULL);
  free(vals);
  return d;
}

static int lower_interp_string(LirBuild *b, int id) {
  int n = 0;
  const int *parts = nt_arr(b->nt, id, "parts", &n);
  int all_lit = 1;
  for (int i = 0; i < n; i++) {
    if (nt_kind(b->nt, parts[i]) != NK_StringNode) { all_lit = 0; break; }
    const char *s = nt_str(b->nt, parts[i], "content");
    size_t slen = s ? nt_str_len(b->nt, parts[i], "content") : 0;
    if (s && strlen(s) != slen) return lir_fail(b, "interp-nul");
  }
  if (all_lit) {
    Buf fold = {0};
    for (int i = 0; i < n; i++) {
      const char *s = nt_str(b->nt, parts[i], "content");
      size_t slen = s ? nt_str_len(b->nt, parts[i], "content") : 0;
      if (s && slen > 0) buf_putn(&fold, s, slen);
    }
    const char *owned = lir_intern_owned_str(b->fn, fold.p ? fold.p : "", fold.len);
    size_t flen = fold.len;
    free(fold.p);
    int d = lir_new_val_ty(b, TY_STRING);
    b->fn->vals[d].non_null = 1;
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CONST_STR, d, id);
    in->u.str.bytes = owned;
    in->u.str.len = (int)flen;
    in->u.str.frozen = (unsigned char)(nt_int(b->nt, id, "fzl", 0) != 0);
    return d;
  }
  /* Ruby evaluates every part of an InterpolatedStringNode left-to-right
     (calling objtostring on each part as it completes, keeping TY_STRING
     handles uncopied so later in-place mutations are observed) and ONLY
     concatenates all parts after the last part finishes. Adjacent nested
     InterpolatedStringNodes (`"#{a}" "#{b}"`) complete before the next one. */
  int *pvals = (int *)sp_xmalloc((size_t)(n > 0 ? n : 1) * sizeof(int));
  unsigned char *pmode = (unsigned char *)sp_xcalloc((size_t)(n > 0 ? n : 1), sizeof(unsigned char));
  int enc_decided = (n <= 1);
  int ambig_enc = 0;
  for (int i = 0; i < n; i++) {
    int p = parts[i];
    NodeKind pk = nt_kind(b->nt, p);
    pvals[i] = -2;
    if (pk == NK_StringNode) {
      const char *s = nt_str(b->nt, p, "content");
      size_t slen = s ? nt_str_len(b->nt, p, "content") : 0;
      if (s && strlen(s) != slen) { free(pvals); free(pmode); return lir_fail(b, "interp-nul"); }
      if (slen > 0) {
        pvals[i] = -1;
        enc_decided = 1;
      }
    }
    else if (pk == NK_InterpolatedStringNode) {
      if (ambig_enc && !enc_decided) { free(pvals); free(pmode); return lir_fail(b, "interp-enc-dyn"); }
      int seg = lower_interp_string(b, p);
      if (b->failed || lir_terminated(b)) { free(pvals); free(pmode); return -1; }
      pvals[i] = seg;
      if (!enc_decided) { pmode[i] = 2; enc_decided = 1; }
      else pmode[i] = 1;
    }
    else if (pk == NK_EmbeddedStatementsNode) {
      int stmts = nt_ref(b->nt, p, "statements");
      if (stmts < 0) continue;
      int v = lower_stmts(b, stmts, 1);
      if (b->failed || lir_terminated(b)) { free(pvals); free(pmode); return -1; }
      if (v < 0) continue;
      Repr vr = b->fn->vals[v].repr;
      if (vr.as_ty == TY_STRING && vr.kind == RK_PTR) {
        if (ambig_enc && !enc_decided) { free(pvals); free(pmode); return lir_fail(b, "interp-enc-dyn"); }
        if (lir_implied_has_user(b->c, p, -1, TY_STRING, "to_s")) {
          free(pvals); free(pmode); return lir_fail(b, "interp-to-s-override");
        }
        if (lir_val_may_be_nil(b->fn, v, 0) &&
            (cplan_nil_lookup(b->c, p, "to_s").mi >= 0 ||
             lir_class_implied_override(b->c, p, -1, CORE_NILCLASS, "to_s") ||
             cplan_has_method_missing(b->c, p, comp_core_class(b->c, CORE_NILCLASS), 0))) {
          free(pvals); free(pmode); return lir_fail(b, "interp-nil-to-s");
        }
        pvals[i] = v;
        if (!enc_decided) {
          pmode[i] = 2;
          if (!lir_val_may_be_nil(b->fn, v, 0)) enc_decided = 1;
          else ambig_enc = 1;
        }
        else pmode[i] = 1;
      }
      else if (vr.kind == RK_SCALAR || vr.kind == RK_OPT || vr.kind == RK_BOXED) {
        int may_carry_enc = (vr.kind == RK_BOXED || vr.as_ty == TY_SYMBOL);
        if (may_carry_enc && ambig_enc && !enc_decided) {
          free(pvals); free(pmode); return lir_fail(b, "interp-enc-dyn");
        }
        if (vr.kind == RK_BOXED) {
          if (comp_name_answered_any_side(b->c, "to_s") || program_has_blank_slate(b->c)) {
            free(pvals); free(pmode); return lir_fail(b, "interp-poly-to-s");
          }
        }
        else {
          if (lir_implied_has_user(b->c, p, -1, vr.as_ty, "to_s")) {
            free(pvals); free(pmode); return lir_fail(b, "interp-to-s-override");
          }
          if (lir_val_may_be_nil(b->fn, v, 0) &&
              (cplan_nil_lookup(b->c, p, "to_s").mi >= 0 ||
               lir_class_implied_override(b->c, p, -1, CORE_NILCLASS, "to_s") ||
               cplan_has_method_missing(b->c, p, comp_core_class(b->c, CORE_NILCLASS), 0))) {
            free(pvals); free(pmode); return lir_fail(b, "interp-nil-to-s");
          }
        }
        int sv = lir_new_val_ty(b, TY_STRING);
        b->fn->vals[sv].non_null = 1;
        LirInst *ts = lir_emit(b->fn, b->cur_bb, LIR_TO_S, sv, p);
        ts->a = v;
        pvals[i] = sv;
        /* Int/Float/Bool/nil produce neutral ASCII UTF-8; boxed values and Symbols
           may hold non-ASCII UTF-8 or binary bytes. If undecided, allow one such
           part to set binary (acc holds only neutral ASCII-7 so far), and decline if
           a second encoding-bearing part follows before a literal resolves encoding. */
        if (!enc_decided && may_carry_enc) {
          pmode[i] = 2;
          ambig_enc = 1;
        }
        else pmode[i] = 1;
      }
      else {
        free(pvals); free(pmode); return lir_fail(b, "interp-part");
      }
    }
    else {
      free(pvals); free(pmode); return lir_fail(b, "interp-part-kind");
    }
  }
  int acc = lir_new_val_ty(b, TY_STRING);
  b->fn->vals[acc].non_null = 1;
  LirInst *init = lir_emit(b->fn, b->cur_bb, LIR_CONST_STR, acc, id);
  init->u.str.bytes = "";
  init->u.str.len = 0;
  init->u.str.frozen = 0;
  for (int i = 0; i < n; i++) {
    int p = parts[i];
    if (pvals[i] == -2) continue;
    if (pvals[i] == -1) {
      const char *s = nt_str(b->nt, p, "content");
      size_t slen = s ? nt_str_len(b->nt, p, "content") : 0;
      int sv = lir_new_val_ty(b, TY_STRING);
      b->fn->vals[sv].non_null = 1;
      LirInst *cs = lir_emit(b->fn, b->cur_bb, LIR_CONST_STR, sv, p);
      cs->u.str.bytes = s;
      cs->u.str.len = (int)slen;
      cs->u.str.frozen = 1;
      LirInst *ap = lir_emit(b->fn, b->cur_bb, LIR_STR_APPEND, -1, p);
      ap->a = acc; ap->b = sv; ap->u.str_append_allow_nil = 1;
    }
    else {
      LirInst *ap = lir_emit(b->fn, b->cur_bb, LIR_STR_APPEND, -1, p);
      ap->a = acc; ap->b = pvals[i]; ap->u.str_append_allow_nil = pmode[i];
    }
  }
  free(pvals);
  free(pmode);
  return acc;
}

/* ---- Main Expression & Statement Lowerer ---- */

static int lower_expr(LirBuild *b, int id, int want_val) {
  if (b->failed || id < 0) return -1;
  NodeKind k = nt_kind(b->nt, id);
  switch (k) {
    case NK_StatementsNode:
      return lower_stmts(b, id, want_val);
    case NK_ParenthesesNode:
      return lower_stmts(b, nt_ref(b->nt, id, "body"), want_val);
    case NK_BeginNode:
      if (nt_ref(b->nt, id, "rescue_clause") >= 0 ||
          nt_ref(b->nt, id, "ensure_clause") >= 0 ||
          nt_ref(b->nt, id, "else_clause") >= 0)
        return lower_begin_exc(b, id, want_val);
      return lower_stmts(b, nt_ref(b->nt, id, "statements"), want_val);
    case NK_IntegerNode: {
      if (nt_str(b->nt, id, "bigval")) return lir_fail(b, "bigint-lit");
      int d = lir_new_val_ty(b, TY_INT);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, d, id);
      in->u.i = nt_int(b->nt, id, "value", 0);
      return d;
    }
    case NK_FloatNode: {
      const char *fs = nt_content(b->nt, id);
      int d = lir_new_val_ty(b, TY_FLOAT);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CONST_FLOAT, d, id);
      in->u.f = fs ? strtod(fs, NULL) : 0.0;
      return d;
    }
    case NK_TrueNode:
    case NK_FalseNode: {
      int d = lir_new_val_ty(b, TY_BOOL);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, d, id);
      in->u.i = (k == NK_TrueNode) ? 1 : 0;
      return d;
    }
    case NK_NilNode: {
      Repr nr = lir_val_repr(repr_of(b->c, id));
      Repr r = (nr.kind == RK_OPT || nr.kind == RK_PTR || nr.kind == RK_BOXED) &&
               lir_supported_repr(b->c, nr)
                 ? nr : repr_storage(b->c, TY_POLY);
      return lower_const_nil_as(b, r, id);
    }
    case NK_StringNode: {
      const char *s = nt_str(b->nt, id, "content");
      size_t slen = s ? nt_str_len(b->nt, id, "content") : 0;
      if (s && strlen(s) != slen) return lir_fail(b, "str-nul-lit");
      int frozen = nt_int(b->nt, id, "fzl", 0) != 0;
      int d = lir_new_val_ty(b, TY_STRING);
      b->fn->vals[d].non_null = 1;
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CONST_STR, d, id);
      in->u.str.bytes = s ? s : "";
      in->u.str.len = (int)slen;
      in->u.str.frozen = (unsigned char)frozen;
      return d;
    }
    case NK_InterpolatedStringNode:
      return lower_interp_string(b, id);
    case NK_ConstantReadNode: {
      HolderRef ch;
      if (holder_of_node(b->c, id, &ch) && ch.kind == HK_CONST && ch.lv &&
          !const_alias_reads_as_class(b->c, id) && !ch.lv->init_guarded &&
          !const_has_flag(ch.lv) && !const_read_raises(b->c, id) &&
          an_const_effect_runs_nothing(an_const_read_effect(b->c, id)) &&
          ch.lv->type != TY_UNKNOWN && !ch.r.big) {
        if (ch.lv->type == TY_NIL)
          return lower_const_nil_as(b, repr_storage(b->c, TY_POLY), id);
        int lit = ch.lv->const_lit - 1;
        if (lit >= 0 && !ch.r.handle) {
          Repr lr = repr_of(b->c, lit);
          if (ch.r.kind == RK_SCALAR && lr.kind == RK_SCALAR && !lr.big && ch.r.as_ty == lr.as_ty) {
            int lv = lower_val(b, lit);
            if (b->failed || lir_terminated(b)) return -1;
            return lower_coerce(b, lv, lir_val_repr(ch.r), id);
          }
        }
        return lower_slot_read(b, id);
      }
      return lir_fail_d(b, "syntax", "ConstantReadNode");
    }
    case NK_ConstantPathNode: {
      double mv = 0.0;
      if (cplan_math_const(b->c, id, &mv)) {
        int d = lir_new_val_ty(b, TY_FLOAT);
        lir_emit(b->fn, b->cur_bb, LIR_CONST_FLOAT, d, id)->u.f = mv;
        return d;
      }
      return lir_fail_d(b, "syntax", "ConstantPathNode");
    }
    case NK_SymbolNode: {
      const char *sv = nt_str(b->nt, id, "value");
      size_t slen = sv ? nt_str_len(b->nt, id, "value") : 0;
      if (!sv) return lir_fail(b, "sym-lit");
      int d = lir_new_val_ty(b, TY_SYMBOL);
      b->fn->vals[d].non_null = 1;
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CONST_SYM, d, id);
      in->u.sym.id = comp_sym_intern_n(b->c, sv, slen);
      in->u.sym.name = sv;
      return d;
    }
    case NK_SelfNode:
      return lir_lower_self(b, id);
    case NK_LocalVariableReadNode:
    case NK_InstanceVariableReadNode:
    case NK_GlobalVariableReadNode:
      return lower_slot_read(b, id);

    case NK_LocalVariableWriteNode:
    case NK_InstanceVariableWriteNode:
    case NK_GlobalVariableWriteNode: {
      int vn = nt_ref(b->nt, id, "value");
      HolderRef hh;
      int v = holder_of_node(b->c, id, &hh) ? lower_val_hint(b, vn, lir_val_repr(hh.r)) : lower_val(b, vn);
      if (b->failed || lir_terminated(b)) return -1;
      return lower_slot_write(b, id, v);
    }
    case NK_LocalVariableOperatorWriteNode:
    case NK_InstanceVariableOperatorWriteNode:
    case NK_GlobalVariableOperatorWriteNode: {
      const char *op = nt_str(b->nt, id, "binary_operator");
      int cur = lower_slot_read(b, id);
      if (b->failed) return -1;
      int rhs = lower_val(b, nt_ref(b->nt, id, "value"));
      if (b->failed || lir_terminated(b)) return -1;
      TyKind ct = b->fn->vals[cur].repr.as_ty;
      TyKind rt = b->fn->vals[rhs].repr.as_ty;
      const BuiltinOp *row = op ? bop_find_arg(ct, op, 1, 0, lir_single_arg_kind, &rt) : NULL;
      LirBinOp bop;
      if (row && row->prim == BP_STR_PLUS) bop = LBIN_ADD;
      else if (!row || !lir_prim_to_binop(row->prim, &bop)) return lir_fail(b, "opw-binop");
      if (lir_implied_has_user(b->c, id, -1, ct, op))
        return lir_fail(b, "opw-override");
      if (lir_val_may_be_nil(b->fn, cur, 0)) {
        if (cplan_has_method_missing(b->c, id, comp_core_class(b->c, CORE_NILCLASS), 0) ||
            cplan_nil_lookup(b->c, id, op).mi >= 0 || is_nil_method(op))
          return lir_fail(b, "opw-nil");
      }
      int res = lower_scalar_binop(b, id, bop, op, row, cur, rhs);
      if (b->failed) return -1;
      return lower_slot_write(b, id, res);
    }
    case NK_LocalVariableOrWriteNode:
    case NK_LocalVariableAndWriteNode:
    case NK_InstanceVariableOrWriteNode:
    case NK_InstanceVariableAndWriteNode:
    case NK_GlobalVariableOrWriteNode:
    case NK_GlobalVariableAndWriteNode: {
      int is_or = (k == NK_LocalVariableOrWriteNode ||
                   k == NK_InstanceVariableOrWriteNode ||
                   k == NK_GlobalVariableOrWriteNode);
      int cur = lower_slot_read(b, id);
      if (b->failed) return -1;
      Repr sr = b->fn->vals[cur].repr;
      int tr = lower_truthy(b, cur, id);
      int cond = is_or ? lir_negate_bool(b, tr, id) : tr;
      int write_bb = lir_add_block(b);
      int merge_bb = lir_add_block(b);
      int merge_v = want_val ? lir_block_add_param(b->fn, merge_bb, sr) : -1;
      LirTerm *br = &b->fn->blocks[b->cur_bb].term;
      br->kind = LIR_TERM_BRANCH;
      br->cond = cond;
      br->node = id;
      lir_edge_set(&br->edge, write_bb, NULL, 0);
      lir_edge_set(&br->else_edge, merge_bb, want_val ? &cur : NULL, want_val ? 1 : 0);

      b->cur_bb = write_bb;
      int rhs = lower_val_hint(b, nt_ref(b->nt, id, "value"), sr);
      if (b->failed) return -1;
      if (!lir_terminated(b)) {
        int wr = lower_slot_write(b, id, rhs);
        if (b->failed) return -1;
        if (want_val && b->fn->vals[wr].repr.as_ty == TY_INT && sr.as_ty == TY_FLOAT)
          return lir_fail(b, "orw-num");
        int ev = want_val ? lower_coerce(b, wr, sr, id) : -1;
        if (b->failed) return -1;
        lir_set_jmp1(b, merge_bb, ev, id);
      }
      b->cur_bb = merge_bb;
      return merge_v;
    }
    case NK_IndexOperatorWriteNode:
      return lower_index_op_write(b, id, want_val);
    case NK_IndexOrWriteNode:
      return lower_index_or_and_write(b, id, 1, want_val);
    case NK_IndexAndWriteNode:
      return lower_index_or_and_write(b, id, 0, want_val);

    case NK_ArrayNode:
      return lower_array_literal(b, id, TY_UNKNOWN);
    case NK_HashNode: {
      int n = 0;
      const int *el = nt_arr(b->nt, id, "elements", &n);
      Repr hr = repr_of(b->c, id);
      TyKind ht = hr.as_ty;
      if (n == 0 && (hr.untyped || ht == TY_UNKNOWN || ht == TY_VOID)) {
        ht = TY_POLY_POLY_HASH;
      }
      if (ht != TY_STR_INT_HASH && ht != TY_STR_STR_HASH &&
          ht != TY_INT_INT_HASH && ht != TY_INT_STR_HASH &&
          ht != TY_STR_POLY_HASH && ht != TY_POLY_POLY_HASH)
        return lir_fail(b, "hash-kind");
      TyKind kt = ty_hash_key(ht), vt = ty_hash_val(ht);
      int *vals = n > 0 ? sp_xmalloc(sizeof(int) * (size_t)(2 * n)) : NULL;
      for (int i = 0; i < n; i++) {
        if (nt_kind(b->nt, el[i]) != NK_AssocNode) { free(vals); return lir_fail(b, "hash-splat"); }
        int kn = nt_ref(b->nt, el[i], "key"), vn = nt_ref(b->nt, el[i], "value");
        int kv = lower_val(b, kn);
        if (b->failed || lir_terminated(b)) { free(vals); return -1; }
        int vv = lower_val(b, vn);
        if (b->failed || lir_terminated(b)) { free(vals); return -1; }
        if (!lir_hash_key_ok(b->fn, kv, kt)) { free(vals); return lir_fail(b, "hash-key"); }
        if (kt == TY_POLY) kv = lower_coerce(b, kv, repr_storage(b->c, TY_POLY), kn);
        vv = lir_coerce_elem(b, vv, vt, vn);
        if (b->failed) { free(vals); return -1; }
        vals[2 * i] = kv;
        vals[2 * i + 1] = vv;
      }
      int d = lir_new_val_ty(b, ht);
      b->fn->vals[d].non_null = 1;
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_HASH_ALLOC, d, id);
      in->u.ty = ht;
      for (int i = 0; i < n; i++) {
        LirInst *st = lir_emit(b->fn, b->cur_bb, LIR_HASH_SET, -1, el[i]);
        st->a = d; st->b = vals[2 * i]; st->c_op = vals[2 * i + 1];
        st->u.skip_frozen = 1;
      }
      free(vals);
      return d;
    }
    case NK_IfNode:
    case NK_UnlessNode: {
      int pred_n = nt_ref(b->nt, id, "predicate");
      int then_n = nt_ref(b->nt, id, "statements");
      int else_n = nt_ref(b->nt, id, k == NK_UnlessNode ? "else_clause" : "subsequent");
      if (else_n >= 0 && nt_kind(b->nt, else_n) == NK_ElseNode)
        else_n = nt_ref(b->nt, else_n, "statements");

      int pv = lower_val(b, pred_n);
      if (b->failed || lir_terminated(b)) return lir_fail(b, "if-pred");
      int cond = lower_truthy(b, pv, pred_n);
      if (b->failed) return -1;
      if (k == NK_UnlessNode) cond = lir_negate_bool(b, cond, pred_n);

      int then_bb = lir_add_block(b);
      int else_bb = lir_add_block(b);
      int merge_bb = lir_add_block(b);
      Repr res_r;
      int merge_v = lir_merge_param(b, id, want_val, merge_bb, &res_r);
      if (b->failed) return -1;

      lir_set_branch(b, cond, then_bb, else_bb, id);

      int any_merge = 0;
      b->cur_bb = then_bb;
      int tv = lower_stmts_hint(b, then_n, want_val, res_r);
      if (b->failed) return -1;
      if (!lir_terminated(b)) {
        lir_jmp_merge(b, merge_bb, tv, want_val, res_r, id);
        if (b->failed) return -1;
        any_merge = 1;
      }

      b->cur_bb = else_bb;
      int fv = else_n >= 0 ? lower_stmts_hint(b, else_n, want_val, res_r) : -1;
      if (b->failed) return -1;
      if (!lir_terminated(b)) {
        lir_jmp_merge(b, merge_bb, fv, want_val, res_r, id);
        if (b->failed) return -1;
        any_merge = 1;
      }

      b->cur_bb = merge_bb;
      if (!any_merge) lir_set_unreachable(b, id);
      return merge_v;
    }
    case NK_CaseNode:
      return lower_int_case(b, id, want_val);

    case NK_AndNode:
    case NK_OrNode: {
      int is_and = (k == NK_AndNode);
      int lv = lower_val(b, nt_ref(b->nt, id, "left"));
      if (b->failed || lir_terminated(b)) return -1;
      int cond = lower_truthy(b, lv, id);
      if (b->failed) return -1;

      int rhs_bb = lir_add_block(b);
      int sc_bb  = lir_add_block(b);
      int merge_bb = lir_add_block(b);
      Repr res_r;
      int merge_v = lir_merge_param(b, id, want_val, merge_bb, &res_r);
      if (b->failed) return -1;

      if (is_and) lir_set_branch(b, cond, rhs_bb, sc_bb, id);
      else lir_set_branch(b, cond, sc_bb, rhs_bb, id);

      b->cur_bb = sc_bb;
      lir_jmp_merge(b, merge_bb, lv, want_val, res_r, id);
      if (b->failed) return -1;

      b->cur_bb = rhs_bb;
      int rv = lower_stmts_hint(b, nt_ref(b->nt, id, "right"), want_val, res_r);
      if (b->failed) return -1;
      if (!lir_terminated(b)) {
        if (want_val && rv < 0) return lir_fail(b, "logic-rhs");
        lir_jmp_merge(b, merge_bb, rv, want_val, res_r, id);
        if (b->failed) return -1;
      }
      b->cur_bb = merge_bb;
      return merge_v;
    }
    case NK_WhileNode:
    case NK_UntilNode: {
      if (b->loop_depth >= LIR_MAX_LOOP_DEPTH) return lir_fail(b, "loop-depth");
      int pred_n = nt_ref(b->nt, id, "predicate");
      int body_n = nt_ref(b->nt, id, "statements");
      int hdr_bb  = lir_add_block(b);
      int body_bb = lir_add_block(b);
      int exit_bb = lir_add_block(b);

      Repr res_r;
      int exit_v = lir_merge_param(b, id, want_val, exit_bb, &res_r);
      if (b->failed) return -1;

      lir_set_jmp(b, nt_loop_post(b->nt, id) ? body_bb : hdr_bb, NULL, 0, id);

      /* Register loop lexical owner BEFORE lowering predicate so `break` and
         `next` inside the loop condition bind to THIS loop (Review 2 §1). */
      Repr no_next;
      memset(&no_next, 0, sizeof no_next);
      b->loops[b->loop_depth++] = (LirLoop){
        .header_bb = hdr_bb,
        .redo_bb = body_bb,
        .exit_bb = exit_bb,
        .want_val = want_val,
        .res_r = res_r,
        .next_want_val = 0,
        .next_r = no_next,
        .exc_depth = b->exc_depth,
        .rescue_depth = b->rescue_depth,
        .ensure_active = b->ensure_active
      };

      b->cur_bb = hdr_bb;
      lir_emit_loop_poll(b, body_n >= 0 ? body_n : id);
      int pv = lower_expr(b, pred_n, 1);
      if (b->failed) { b->loop_depth--; return -1; }
      if (!lir_terminated(b)) {
        if (pv < 0) { b->loop_depth--; return lir_fail(b, "loop-pred"); }
        int cond = lower_truthy(b, pv, pred_n);
        if (b->failed) { b->loop_depth--; return -1; }
        if (k == NK_UntilNode) cond = lir_negate_bool(b, cond, pred_n);
        if (want_val) {
          int nil_exit_bb = lir_add_block(b);
          lir_set_branch(b, cond, body_bb, nil_exit_bb, id);
          b->cur_bb = nil_exit_bb;
          int nv = lower_const_nil_as(b, res_r, id);
          if (b->failed) { b->loop_depth--; return -1; }
          lir_set_jmp1(b, exit_bb, nv, id);
        }
        else {
          lir_set_branch(b, cond, body_bb, exit_bb, id);
        }
      }

      b->cur_bb = body_bb;
      if (body_n >= 0 && nt_subtree_has_kind(b->nt, body_n, NK_RedoNode))
        lir_emit_loop_poll(b, body_n);
      lower_stmts(b, body_n, 0);
      b->loop_depth--;
      if (b->failed) return -1;
      if (!lir_terminated(b)) lir_set_jmp(b, hdr_bb, NULL, 0, id);

      b->cur_bb = exit_bb;
      return exit_v;
    }
    case NK_BreakNode: {
      if (b->loop_depth <= 0) return lir_fail(b, "break-outer");
      const LirLoop *lp = &b->loops[b->loop_depth - 1];
      if (b->ensure_active != lp->ensure_active || b->exc_depth != lp->exc_depth ||
          b->rescue_depth != lp->rescue_depth)
        return lir_fail(b, "jump-across-exc");
      int args_n = nt_ref(b->nt, id, "arguments");
      int ac = 0;
      const int *av = args_n >= 0 ? nt_arr(b->nt, args_n, "arguments", &ac) : NULL;
      if (ac > 1) return lir_fail(b, "break-arity");
      int bv = -1;
      if (ac == 1) {
        if (nt_kind(b->nt, av[0]) == NK_SplatNode) return lir_fail(b, "break-splat");
        bv = lp->want_val ? lower_val_hint(b, av[0], lp->res_r) : lower_expr(b, av[0], 0);
        if (b->failed || lir_terminated(b)) return -1;
      }
      if (lp->want_val) {
        int ev = bv >= 0 ? lower_coerce(b, bv, lp->res_r, id) : lower_const_nil_as(b, lp->res_r, id);
        if (b->failed) return -1;
        lir_set_jmp1(b, lp->exit_bb, ev, id);
      }
      else {
        lir_set_jmp(b, lp->exit_bb, NULL, 0, id);
      }
      return -1;
    }
    case NK_NextNode: {
      if (b->loop_depth <= 0) return lir_fail(b, "next-outer");
      const LirLoop *lp = &b->loops[b->loop_depth - 1];
      if (b->ensure_active != lp->ensure_active || b->exc_depth != lp->exc_depth ||
          b->rescue_depth != lp->rescue_depth)
        return lir_fail(b, "jump-across-exc");
      int args_n = nt_ref(b->nt, id, "arguments");
      int ac = 0;
      const int *av = args_n >= 0 ? nt_arr(b->nt, args_n, "arguments", &ac) : NULL;
      if (ac > 1) return lir_fail(b, "next-arity");
      int nv = -1;
      if (ac == 1) {
        if (nt_kind(b->nt, av[0]) == NK_SplatNode) return lir_fail(b, "next-splat");
        if (lp->next_want_val == 1)
          nv = lower_val_hint(b, av[0], lp->next_r);
        else if (lp->next_want_val == 2)
          nv = lower_val(b, av[0]);
        else
          lower_expr(b, av[0], 0);
        if (b->failed || lir_terminated(b)) return -1;
      }
      if (lp->next_want_val == 1) {
        int ev = nv >= 0 ? lower_coerce(b, nv, lp->next_r, id) : lower_const_nil_as(b, lp->next_r, id);
        if (b->failed) return -1;
        lir_set_jmp1(b, lp->header_bb, ev, id);
      }
      else if (lp->next_want_val == 2) {
        int tv = -1;
        if (nv >= 0) {
          tv = lower_truthy(b, nv, id);
        }
        else {
          tv = lir_new_val_ty(b, TY_BOOL);
          LirInst *cf = lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, tv, id);
          cf->u.i = 0;
        }
        if (b->failed) return -1;
        lir_set_jmp1(b, lp->header_bb, tv, id);
      }
      else {
        lir_set_jmp(b, lp->header_bb, NULL, 0, id);
      }
      return -1;
    }
    case NK_RedoNode: {
      if (b->loop_depth <= 0) return lir_fail(b, "redo-outer");
      const LirLoop *lp = &b->loops[b->loop_depth - 1];
      if (b->ensure_active != lp->ensure_active || b->exc_depth != lp->exc_depth ||
          b->rescue_depth != lp->rescue_depth)
        return lir_fail(b, "jump-across-exc");
      lir_set_jmp(b, lp->redo_bb, NULL, 0, id);
      return -1;
    }
    case NK_ReturnNode: {
      if (b->in_ensure_body) return lir_fail(b, "return-in-ensure");
      int args_n = nt_ref(b->nt, id, "arguments");
      int ac = 0;
      const int *av = args_n >= 0 ? nt_arr(b->nt, args_n, "arguments", &ac) : NULL;
      if (ac > 1) return lir_fail(b, "return-arity");
      int rv = -1;
      if (b->fn->abi.ret_void) {
        if (ac == 1) {
          lower_expr(b, av[0], 0);
          if (b->failed || lir_terminated(b)) return -1;
        }
      }
      else {
        Repr ret_r = lir_val_repr(b->fn->abi.ret);
        if (ac == 0) {
          rv = lower_const_nil_as(b, ret_r, id);
        }
        else {
          if (nt_kind(b->nt, av[0]) == NK_SplatNode) return lir_fail(b, "return-splat");
          rv = lower_val_hint(b, av[0], ret_r);
          if (b->failed || lir_terminated(b)) return -1;
          rv = lower_coerce(b, rv, ret_r, id);
        }
        if (b->failed) return -1;
      }
      if (b->ensure_active) {
        for (int i = b->ensure_exc_base; i < b->exc_depth; i++)
          lir_emit(b->fn, b->cur_bb, LIR_EXC_POP, -1, id);
        for (int i = b->ensure_rescue_base; i < b->rescue_depth; i++)
          lir_emit(b->fn, b->cur_bb, LIR_EXC_RESCUE_EXIT, -1, id);
        lir_jmp_ensure(b, 1, -1, rv, -1, id);
        return -1;
      }
      for (int i = 0; i < b->exc_depth; i++)
        lir_emit(b->fn, b->cur_bb, LIR_EXC_POP, -1, id);
      for (int i = 0; i < b->rescue_depth; i++)
        lir_emit(b->fn, b->cur_bb, LIR_EXC_RESCUE_EXIT, -1, id);
      lir_set_ret(b, rv, id);
      return -1;
    }
    case NK_SuperNode:
    case NK_ForwardingSuperNode:
      return lower_super(b, id, want_val);
    case NK_CallNode: {
      Repr call_iter_hint = b->iter_hint;
      memset(&b->iter_hint, 0, sizeof b->iter_hint);
      const char *nm = nt_str(b->nt, id, "name");
      int recv_n = nt_ref(b->nt, id, "receiver");
      int args_n = nt_ref(b->nt, id, "arguments");
      int ac = 0;
      const int *av = args_n >= 0 ? nt_arr(b->nt, args_n, "arguments", &ac) : NULL;
      int safe_nav = nt_safe_nav(b->nt, id);

      if (recv_n >= 0 && nt_kind(b->nt, recv_n) == NK_ConstantReadNode && is_new_name(nm)) {
        if (safe_nav) return lir_fail(b, "safe-new");
        return lower_call_core(b, id, -1, nm, av, ac, want_val, 0);
      }

      if (recv_n >= 0 && !safe_nav) {
        /* Walk the full ConstantReadNode / ConstantPathNode chain to ensure no segment
           has side effects, class-presence guards, init_guarded, or raises. */
        int cur = recv_n, pure_const_chain = 1;
        while (cur >= 0) {
          NodeKind ck = nt_kind(b->nt, cur);
          if (ck != NK_ConstantReadNode && ck != NK_ConstantPathNode) { pure_const_chain = 0; break; }
          if (const_read_raises(b->c, cur) ||
              !an_const_effect_runs_nothing(an_const_read_effect(b->c, cur))) {
            pure_const_chain = 0; break;
          }
          HolderRef rch;
          if (holder_of_node(b->c, cur, &rch) && rch.lv &&
              (rch.lv->init_guarded || const_has_flag(rch.lv))) {
            pure_const_chain = 0; break;
          }
          cur = (ck == NK_ConstantPathNode) ? nt_ref(b->nt, cur, "parent") : -1;
        }
        if (pure_const_chain) {
          CallPlan ccm = cplan_user(b->c, id);
          if (ccm.dispatch == CP_DIRECT && ccm.mi >= 0 && ccm.mi < b->c->nscopes &&
              b->c->scopes[ccm.mi].is_cmethod)
            return lower_call_core(b, id, -1, nm, av, ac, want_val, 0);
          CplanMathCall mc;
          if (cplan_math_call(b->c, id, ac, &mc))
            return lower_call_core(b, id, -1, nm, av, ac, want_val, 0);
        }
      }

      if (recv_n >= 0 && !safe_nav && nt_ref(b->nt, id, "block") >= 0) {
        int rnode = lir_iter_unwrap_range(b->nt, recv_n);
        if (rnode >= 0) {
          b->iter_hint = call_iter_hint;
          return lower_iter_call(b, id, -1, rnode, av, ac, want_val, 1);
        }
      }

      if (safe_nav) {
        if (recv_n < 0) return lir_fail(b, "safe-no-recv");
        int rv = lower_val(b, recv_n);
        if (b->failed || lir_terminated(b)) return -1;
        int is_nil = lower_is_nil(b, rv, id);
        if (b->failed) return -1;

        int nil_bb = lir_add_block(b);
        int call_bb = lir_add_block(b);
        int merge_bb = lir_add_block(b);
        Repr res_r;
        int merge_v = lir_merge_param(b, id, want_val, merge_bb, &res_r);
        if (b->failed) return -1;

        lir_set_branch(b, is_nil, nil_bb, call_bb, id);

        b->cur_bb = nil_bb;
        lir_jmp_merge(b, merge_bb, -1, want_val, res_r, id);
        if (b->failed) return -1;

        b->cur_bb = call_bb;
        int cv = lower_call_core(b, id, rv, nm, av, ac, want_val, 1);
        if (b->failed) return -1;
        if (!lir_terminated(b)) {
          if (want_val && cv < 0) return lir_fail(b, "safe-val");
          lir_jmp_merge(b, merge_bb, cv, want_val, res_r, id);
          if (b->failed) return -1;
        }
        b->cur_bb = merge_bb;
        return merge_v;
      }

      int rv = -1;
      if (recv_n >= 0) {
        rv = lower_val(b, recv_n);
        if (b->failed || lir_terminated(b)) return -1;
      }
      b->iter_hint = call_iter_hint;
      return lower_call_core(b, id, rv, nm, av, ac, want_val, 0);
    }
    default:
      return lir_fail_d(b, "syntax", nt_type(b->nt, id));
  }
}

LirFunc *lir_lower_method(Compiler *c, Scope *s, const char **reason_out) {
  if (reason_out) *reason_out = NULL;
  if (!c || !s || !s->name || s->def_node < 0 || s->body < 0) {
    if (reason_out) *reason_out = "no-body";
    return NULL;
  }

  ScopeAbi abi = repr_scope_abi(c, s->idx);
  const char *abi_refusal = NULL;
  if (s->yields || s->is_proc_form || s->is_lowered_yield) abi_refusal = "entry-yield";
  else if (s->env_host || s->has_env_child) abi_refusal = "entry-env";
  else if (s->fwd_target1 > 0) abi_refusal = "entry-fwd";
  else if (abi.has_blk_param) abi_refusal = "entry-blk";
  else if (s->cs_synth || s->is_ext_entry || s->entry != ENTRY_NONE) abi_refusal = "entry-synth";
  else if (s->ret_rbs_cont || s->ret_rbs_seeded) abi_refusal = "entry-rbs";
  else if (scope_reads_callee(c, s->idx) || scope_creates_returning_proc(c, s->idx)) abi_refusal = "entry-callee";
  if (abi_refusal) {
    if (reason_out) *reason_out = abi_refusal;
    return NULL;
  }
  for (int i = 0; i < s->nlocals; i++) {
    LocalVar *lv = &s->locals[i];
    if (lv->is_cell || lv->type == TY_BIGINT || repr_of_slot(c, lv).big ||
        !lv->name || strlen(lv->name) >= LIR_MAX_C_NAME_LEN) {
      if (reason_out) *reason_out = "local-slot";
      return NULL;
    }
  }
  if (!abi.ret_void) {
    if (abi.ret.kind == RK_VOBJ || abi.ret.big) {
      if (reason_out) *reason_out = "ret-repr";
      return NULL;
    }
    Repr ret_r = lir_val_repr(abi.ret);
    if (!lir_supported_repr(c, ret_r)) {
      if (reason_out) *reason_out = "ret-repr";
      return NULL;
    }
    abi.ret = ret_r;
  }

  LirFunc *fn = lir_func_new(s, abi, s->nlocals);
  fn->has_prologue_roots = (abi.takes_self &&
                            abi.self_kind != SA_SELF_INT && abi.self_kind != SA_SELF_FLOAT &&
                            abi.self_kind != SA_SELF_SYM && abi.self_kind != SA_SELF_BOOL &&
                            abi.self_kind != SA_SELF_NIL && abi.self_kind != SA_SELF_VOBJ) ? 1 : 0;
  for (int i = 0; i < s->nlocals; i++) {
    char lbuf[256];
    snprintf(lbuf, sizeof lbuf, "lv_%s", rename_local(s->locals[i].name));
    lir_set_local_cname(fn, i, lbuf);
    Repr slr = repr_of_slot(c, &s->locals[i]);
    if (!fn->has_prologue_roots &&
        (lir_gc_kind_for(slr) != LIR_GC_NONE || (needs_root(slr.as_ty) && !comp_ty_value_obj(c, slr.as_ty))))
      fn->has_prologue_roots = 1;
  }
  LirBuild b;
  memset(&b, 0, sizeof b);
  b.c = c;
  b.nt = c->nt;
  b.scope = s;
  b.fn = fn;
  b.cur_unwind_bb = -1;
  b.cur_bb = lir_new_block(fn);

  int res = abi.ret_void ? lower_stmts(&b, s->body, 0) : lower_stmts_hint(&b, s->body, 1, abi.ret);
  if (b.failed) {
    if (reason_out) *reason_out = b.reason ? b.reason : "unsupported";
    if (g_lir_trace && b.detail[0] && getenv("LIR_DETAIL"))
      fprintf(stderr, "lir-detail reason=%s detail=%s\n", b.reason ? b.reason : "?", b.detail);
    lir_func_free(fn);
    return NULL;
  }
  if (!lir_terminated(&b)) {
    if (abi.ret_void) {
      lir_set_ret(&b, -1, -1);
    }
    else {
      if (res < 0) {
        if (reason_out) *reason_out = "empty-ret";
        lir_func_free(fn);
        return NULL;
      }
      res = lower_coerce(&b, res, abi.ret, s->body);
      if (b.failed) {
        if (reason_out) *reason_out = b.reason ? b.reason : "ret-coerce";
        lir_func_free(fn);
        return NULL;
      }
      lir_set_ret(&b, res, -1);
    }
  }
  /* Pre-simplify structural check (IDs, counts, edge targets/arity), then simplify,
     then full SSA/dominance/type/proof verification. Any failure is a compiler bug. */
  const char *verr = lir_verify_structure(fn);
  if (!verr) {
    lir_simplify_cfg(fn);
    verr = lir_verify(fn);
  }
  if (verr) {
    fprintf(stderr, "spinel: LIR verification failed in %s (%s): %s\n",
            s->name, mc_method(c, s), verr);
    Buf dmp; memset(&dmp, 0, sizeof dmp);
    lir_dump_func(c, fn, &dmp);
    if (dmp.p) { fputs(dmp.p, stderr); free(dmp.p); }
    lir_func_free(fn);
    exit(1);
  }
  /* Intern frozen string literal IDs once on committed LIR so lir_emit_c is pure
     and deterministic (never mutating compiler tables at print time). */
  for (int bi = 0; bi < fn->nblocks; bi++) {
    LirBlock *bb = &fn->blocks[bi];
    for (int ii = 0; ii < bb->ninsts; ii++) {
      LirInst *in = &bb->insts[ii];
      if (in->op == LIR_CONST_STR && in->u.str.frozen) {
        int fid = fzl_intern_raw(in->u.str.bytes ? in->u.str.bytes : "",
                                 in->u.str.bytes ? (size_t)in->u.str.len : 0);
        in->u.str.fzl_name = fzl_id_name(fid);
      }
    }
  }
  return fn;
}
