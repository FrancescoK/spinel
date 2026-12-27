/* lir_lower.c -- AST (NodeTable) -> strict-SSA flat typed CFG LIR lowering.
   Consumes settled Layer 1 contracts directly (Repr, ScopeAbi, HolderRef,
   CallPlan, CtorPlan.direct_new, cplan_nil_lookup, cplan_builtin_op_row,
   BuiltinOp.prim/eff_flags) with zero second builtin table, zero C-template
   string scraping, and fatal lir_verify() on invalid graphs. */
#include "lir_lower_internal.h"
#include "poll_plan.h"

int lir_add_block(LirBuild *b) {
  int bb = lir_new_block(b->fn);
  b->fn->blocks[bb].unwind_bb = b->cur_unwind_bb;
  return bb;
}

int lir_fail(LirBuild *b, const char *reason) {
  if (!b->failed) {
    b->failed = 1;
    b->reason = reason ? reason : "unsupported";
    b->detail[0] = '\0';
  }
  return -1;
}

int lir_fail_d(LirBuild *b, const char *reason, const char *detail) {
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

int lir_terminated(const LirBuild *b) {
  return b->fn->blocks[b->cur_bb].term.kind != LIR_TERM_NONE;
}

void lir_set_jmp(LirBuild *b, int target, const int *args, int nargs, int node) {
  LirTerm *t = &b->fn->blocks[b->cur_bb].term;
  t->kind = LIR_TERM_JMP;
  lir_edge_set(&t->edge, target, args, nargs);
  t->node = node;
}

void lir_set_jmp1(LirBuild *b, int target, int arg, int node) {
  if (arg >= 0) lir_set_jmp(b, target, &arg, 1, node);
  else lir_set_jmp(b, target, NULL, 0, node);
}

void lir_set_branch(LirBuild *b, int cond, int then_bb, int else_bb, int node) {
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

void lir_set_try(LirBuild *b, int try_bb, int catch_bb, int node) {
  LirTerm *t = &b->fn->blocks[b->cur_bb].term;
  t->kind = LIR_TERM_TRY;
  lir_edge_set(&t->edge, try_bb, NULL, 0);
  lir_edge_set(&t->else_edge, catch_bb, NULL, 0);
  t->node = node;
}

static const char *lir_snap_raise_site(LirBuild *b, int node, const char *label) {
  Buf sb;
  memset(&sb, 0, sizeof sb);
  if (!emit_raise_site(b->c, node, label, &sb) || !sb.p || !sb.len) {
    free(sb.p);
    return NULL;
  }
  const char *s = lir_intern_owned_str(b->fn, sb.p, sb.len);
  free(sb.p);
  return s;
}

void lir_set_raise_cls(LirBuild *b, int msg_v, const char *exc_cls, int node) {
  LirTerm *t = &b->fn->blocks[b->cur_bb].term;
  t->kind = LIR_TERM_RAISE;
  t->ret_val = msg_v;
  t->exc_cls = exc_cls;
  t->raise_site = lir_snap_raise_site(b, node, NULL);
  t->node = node;
}

void lir_set_raise(LirBuild *b, int msg_v, int node) {
  lir_set_raise_cls(b, msg_v, NULL, node);
}

void lir_set_raise_nomethod(LirBuild *b, int recv_v, const char *sel, int node) {
  LirTerm *t = &b->fn->blocks[b->cur_bb].term;
  t->kind = LIR_TERM_RAISE_NOMETHOD;
  t->ret_val = recv_v;
  t->exc_cls = sel;
  t->node = node;
}

static void lir_set_reraise(LirBuild *b, int saved_exc, int node) {
  LirTerm *t = &b->fn->blocks[b->cur_bb].term;
  t->kind = LIR_TERM_RERAISE;
  t->ret_val = saved_exc;
  t->node = node;
}

void lir_set_unreachable(LirBuild *b, int node) {
  LirTerm *t = &b->fn->blocks[b->cur_bb].term;
  t->kind = LIR_TERM_UNREACHABLE;
  t->node = node;
}

/* ---- Layer 1 Repr Preservation Helpers ---- */

/* Preserve Layer 1 Repr fields intact; promote TY_NIL storage (which has
   no dedicated C value type) to RK_BOXED and mark single-face TY_STRING
   values as handle=1 (sp_String *) so LIR_BOX/LIR_UNBOX match emitted C. */
Repr lir_val_repr(Repr r) {
  if (r.as_ty == TY_NIL) r.kind = RK_BOXED;
  if (r.as_ty == TY_STRING && r.kind == RK_PTR) r.handle = 1;
  return r;
}

Repr lir_opt_repr(const Compiler *c, TyKind t) {
  Repr r = repr_storage(c, t);
  r.kind = RK_OPT;
  r.may_nil = 1;
  return r;
}

Repr lir_bop_result_repr(const Compiler *c, int id, TyKind ty, int opt, int may_nil) {
  if (opt) return lir_opt_repr(c, ty);
  Repr nr = repr_of(c, id);
  Repr r = (nr.as_ty == ty && nr.kind != RK_OPT && nr.kind != RK_BOXED)
             ? lir_val_repr(nr)
             : lir_val_repr(repr_storage(c, ty));
  if (may_nil && (r.kind == RK_PTR || r.as_ty == TY_SYMBOL))
    r.may_nil = 1;
  return r;
}

int lir_supported_repr(Compiler *c, Repr r) {
  if (r.big) return 0;
  TyKind t = r.as_ty;
  ReprKind rk = (ReprKind)r.kind;
  if (rk == RK_BOXED || t == TY_POLY || t == TY_NIL) return 1;
  if (rk == RK_OPT) return t == TY_INT || t == TY_FLOAT;
  if (rk == RK_SCALAR) return t == TY_INT || t == TY_FLOAT || t == TY_BOOL || t == TY_SYMBOL;
  if (rk == RK_STRUCT) return t == TY_CLASS || t == TY_RANGE;
  if (rk == RK_PTR) {
    if (t == TY_STRING || t == TY_FIBER || t == TY_METHOD || t == TY_EXCEPTION || t == TY_PROC) return 1;
    if (t == TY_INT_ARRAY || t == TY_FLOAT_ARRAY || t == TY_STR_ARRAY || t == TY_POLY_ARRAY ||
        t == TY_INT_ARRAY_ARRAY || t == TY_FLOAT_ARRAY_ARRAY) return 1;
    if (ty_is_obj_array(t) && comp_class_is_plain_heap_obj(c, ty_obj_array_class(t))) return 1;
    if (t == TY_STR_INT_HASH || t == TY_STR_STR_HASH || t == TY_INT_INT_HASH ||
        t == TY_INT_STR_HASH || t == TY_STR_POLY_HASH || t == TY_POLY_POLY_HASH ||
        t == TY_SYM_POLY_HASH)
      return 1;
    if (ty_is_object(t) && comp_class_is_plain_heap_obj(c, ty_object_class(t)))
      return 1;
  }
  return 0;
}

int lir_new_val_ty(LirBuild *b, TyKind t) {
  return lir_new_val(b->fn, lir_val_repr(repr_storage(b->c, t)));
}

int lower_coerce(LirBuild *b, int vid, Repr want, int node);
int lower_const_nil_as(LirBuild *b, Repr r, int node);

int lir_negate_bool(LirBuild *b, int cond, int node) {
  int d = lir_new_val_ty(b, TY_BOOL);
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_UNOP, d, node);
  in->u.unop = LUN_NOT;
  in->a = cond;
  return d;
}

int lir_merge_param(LirBuild *b, int id, int want_val, int merge_bb, Repr *out_r) {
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

void lir_jmp_merge(LirBuild *b, int merge_bb, int val, int want_val, Repr res_r, int node) {
  int ev = -1;
  if (want_val) {
    if (res_r.kind == RK_NONE) { lir_fail(b, "merge-none"); return; }
    ev = val >= 0 ? lower_coerce(b, val, res_r, node) : lower_const_nil_as(b, res_r, node);
    if (b->failed) return;
  }
  lir_set_jmp1(b, merge_bb, ev, node);
}

int lower_coerce(LirBuild *b, int vid, Repr want, int node) {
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
    if (want.as_ty == TY_EXCEPTION) return lir_fail(b, "unbox-exc");
    if (want.kind == RK_PTR || want.as_ty == TY_SYMBOL) want.may_nil = 1;
    int d = lir_new_val(b->fn, want);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_UNBOX, d, node);
    in->a = vid;
    in->u.unbox.ty = want.as_ty;
    in->u.unbox.arg_int_chk = 0;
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
  if (have.kind == RK_PTR && want.kind == RK_PTR &&
      repr_coerce_text_form(b->c, node, have.as_ty, want.as_ty, CO_HOLD) == CF_ARRAY_WIDEN) {
    Repr dst_r = want;
    if (!b->fn->vals[vid].non_null && have.may_nil) dst_r.may_nil = 1;
    int d = lir_new_val(b->fn, dst_r);
    b->fn->vals[d].non_null = b->fn->vals[vid].non_null;
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_WIDEN, d, node);
    in->a = vid;
    return d;
  }
  return lir_fail(b, "coerce");
}

int lower_truthy(LirBuild *b, int vid, int node) {
  if (b->failed || vid < 0) return -1;
  Repr r = b->fn->vals[vid].repr;
  if (r.as_ty == TY_BOOL && r.kind == RK_SCALAR) return vid;
  int d = lir_new_val_ty(b, TY_BOOL);
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_TRUTHY, d, node);
  in->a = vid;
  return d;
}

int lower_is_nil(LirBuild *b, int vid, int node) {
  if (b->failed || vid < 0) return -1;
  int d = lir_new_val_ty(b, TY_BOOL);
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_IS_NIL, d, node);
  in->a = vid;
  return d;
}

int lower_const_nil_as(LirBuild *b, Repr r, int node) {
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

int lir_implied_has_user(Compiler *c, int site, int op_node, TyKind t, const char *nm) {
  if (t == TY_BOOL) {
    return lir_class_implied_override(c, site, op_node, CORE_TRUECLASS, nm) ||
           lir_class_implied_override(c, site, op_node, CORE_FALSECLASS, nm);
  }
  if (t == TY_CLASS) {
    return lir_class_implied_override(c, site, op_node, CORE_CLASS, nm) ||
           lir_class_implied_override(c, site, op_node, CORE_MODULE, nm);
  }
  int core = core_of_type(t);
  return core >= 0 && lir_class_implied_override(c, site, op_node, core, nm);
}

int lir_coerce_elem(LirBuild *b, int vid, TyKind et, int node) {
  if (b->failed || vid < 0) return -1;
  Repr vr = b->fn->vals[vid].repr;
  if (et == TY_POLY) return lower_coerce(b, vid, repr_storage(b->c, TY_POLY), node);
  /* Typed containers must validate boxed elements (sp_poly_elem_e/i/f -> TypeError),
     never silently coerce via sp_poly_as_strbuf / sp_poly_to_i. */
  if (vr.kind == RK_BOXED) return lir_fail(b, "elem-box");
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

void lir_array_push(LirBuild *b, int node, int array, int value, const char *selector) {
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_PUSH, -1, node);
  in->a = array; in->b = value; in->u.nil_msg = selector;
}

int lir_hash_key_ok(const LirFunc *fn, int kv, TyKind kt) {
  Repr r = fn->vals[kv].repr;
  if (kt == TY_POLY) return 1;
  if (kt == TY_STRING) return r.as_ty == TY_STRING && r.kind == RK_PTR;
  if (kt == TY_INT) return r.as_ty == TY_INT && r.kind == RK_SCALAR;
  if (kt == TY_SYMBOL) return r.as_ty == TY_SYMBOL && r.kind == RK_SCALAR;
  return 0;
}

int lower_expr(LirBuild *b, int id, int want_val);

int lower_val(LirBuild *b, int id) {
  int v = lower_expr(b, id, 1);
  if (!b->failed && !lir_terminated(b) && v < 0) return lir_fail(b, "missing-val");
  return v;
}


int lower_stmts_from(LirBuild *b, int stmts_id, int want_val, Repr hint, int start) {
  if (stmts_id < 0)
    return want_val ? lower_const_nil_as(b, repr_storage(b->c, TY_POLY), -1) : -1;
  if (nt_kind(b->nt, stmts_id) != NK_StatementsNode) {
    if (start > 0)
      return want_val ? lower_const_nil_as(b, repr_storage(b->c, TY_POLY), stmts_id) : -1;
    if (want_val) {
      int hv = lower_empty_container_hint(b, stmts_id, hint);
      if (hv >= 0) return hv;
    }
    return lower_expr(b, stmts_id, want_val);
  }
  int n = 0;
  const int *body = nt_arr(b->nt, stmts_id, "body", &n);
  if (start >= n)
    return want_val ? lower_const_nil_as(b, repr_storage(b->c, TY_POLY), stmts_id) : -1;
  int last = -1;
  for (int i = start; i < n; i++) {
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

static int lower_stmts_hint(LirBuild *b, int stmts_id, int want_val, Repr hint) {
  return lower_stmts_from(b, stmts_id, want_val, hint, 0);
}

static int lower_stmts(LirBuild *b, int stmts_id, int want_val) {
  Repr none;
  memset(&none, 0, sizeof none);
  none.ty = none.as_ty = TY_UNKNOWN;
  none.kind = RK_NONE;
  return lower_stmts_hint(b, stmts_id, want_val, none);
}

/* ---- Unified HolderRef -> Frozen Method-Local LirSlotDesc Resolution ---- */

static int lir_is_scope_blk_param(const Scope *s, const LocalVar *lv) {
  if (!s || !lv || !s->blk_param || !s->blk_param[0] || !lv->is_param || lv->type != TY_PROC || lv->cell_shadow)
    return 0;
  return scope_local((Scope *)s, s->blk_param) == lv;
}

static int lir_cell_local_supported(Compiler *c, const Scope *s, LocalVar *lv) {
  if (!lv || !lv->is_cell) return 1;
  if (lir_is_scope_blk_param(s, lv)) return 1;
  if (lv->cell_shadow || lv->type == TY_PROC) return 0;
  Repr r = repr_of_slot(c, lv);
  if (r.big || (r.as_ty == TY_STRING && !r.handle)) return 0;
  if (lv->type == TY_INT || lv->type == TY_BOOL || lv->type == TY_SYMBOL ||
      lv->type == TY_FLOAT || lv->type == TY_POLY ||
      slot_is_oint(lv) || cell_is_typed_ptr(c, lv))
    return 1;
  return 0;
}

int lir_snapshot_slot(LirBuild *b, int id, Repr *slot_repr) {
  HolderRef h;
  if (!holder_of_node_in(b->c, id, b->class_body_id, &h)) return -1;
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
    if (!h.lv || !lir_cell_local_supported(b->c, b->scope, h.lv) || comp_scope_of(b->c, id) != b->scope) return -1;
    int idx = (int)(h.lv - b->scope->locals);
    if (idx < 0 || idx >= b->scope->nlocals) return -1;
    desc.idx = idx;
    if (h.lv->is_cell && !lir_is_scope_blk_param(b->scope, h.lv)) {
      desc.is_cell = 1;
      snprintf(cbuf, sizeof cbuf, "(*_cell_%s)", rename_local(b->scope->locals[idx].name));
    }
    else {
      snprintf(cbuf, sizeof cbuf, "lv_%s", rename_local(b->scope->locals[idx].name));
    }
    desc.c_name = cbuf;
    desc.debug_name = b->scope->locals[idx].name;
  }
  else if (h.kind == HK_IVAR) {
    if (h.cls_slot || !b->fn->abi.takes_self ||
        (b->fn->abi.self_kind != SA_SELF_PTR && b->fn->abi.self_kind != SA_SELF_VOBJ) ||
        h.cid != b->scope->class_id || h.cid < 0 || h.idx < 0) return -1;
    if (class_is_builtin_reopen(b->c, h.cid)) return -1;
    if (b->fn->abi.self_kind == SA_SELF_PTR &&
        !comp_class_is_plain_heap_obj(b->c, h.cid) && !repr_value_obj(b->c, ty_object(h.cid)))
      return -1;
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
      if (repr_value_obj(b->c, ty_object(h.cid))) {
        desc.skip_wb = 1;
      }
      else {
        emit_frozen_obj_guard(b->c, h.cid, "self", &fg);
        desc.frozen_guard = (fg.p && fg.p[0]) ? fg.p : NULL;
      }
      mark_p = ci->ivars[h.idx] ? ivar_set_mark(b->c, h.cid, ci->ivars[h.idx], "self", sd, mk, sizeof mk) : NULL;
      desc.ivar_mark = (char *)mark_p;
    }
  }
  else if (h.kind == HK_GVAR) {
    if (!h.lv || !h.lv->name || h.runtime_owned || cplan_cell_dropped(b->c, h.lv) ||
        strlen(h.lv->name) >= LIR_MAX_C_NAME_LEN) return -1;
    int idx = (int)(h.lv - b->c->gvars);
    if (idx < 0 || idx >= b->c->ngvars) return -1;
    desc.idx = idx;
    snprintf(cbuf, sizeof cbuf, "gv_%s", b->c->gvars[idx].name);
    desc.c_name = cbuf;
    desc.debug_name = b->c->gvars[idx].name;
    if (gvar_defined_probed(b->c, b->c->gvars[idx].name)) {
      snprintf(gdef, sizeof gdef, "gvdef_%s", b->c->gvars[idx].name);
      desc.gvar_def_flag = gdef;
    }
  }
  else if (h.kind == HK_CONST) {
    if (!h.lv || h.lv->type == TY_UNKNOWN || ty_is_nil_or_void(h.lv->type) ||
        const_alias_reads_as_class(b->c, id) || const_value_recv(b->c, id) >= 0 ||
        const_read_raises(b->c, id) || !an_const_read_plain_or_flagged(b->c, id) ||
        cg_const_pruned(b->c, (int)(h.lv - b->c->consts)) || h.r.big)
      return -1;
    if (h.r.as_ty == TY_STRING && !h.r.handle) return -1;
    const char *nm = (b->class_body_id >= 0 && h.lv->name) ? h.lv->name : const_key_at(b->c, id);
    if (!nm || strlen(nm) >= LIR_MAX_C_NAME_LEN) return -1;
    desc.idx = 0;
    snprintf(cbuf, sizeof cbuf, "cst_%s", nm);
    desc.c_name = cbuf;
    SP_NAME(dname_n);
    const char *dname = const_read_name_in(b->c, id, b->class_body_id, &dname_n);
    desc.debug_name = lir_intern_owned_str(b->fn, dname, strlen(dname));
    int has_flag = const_has_flag(h.lv);
    if (has_flag && h.lv->init_guarded) {
      snprintf(gdef, sizeof gdef, "!cst_%s__set || sp_init_in_progress_%s", nm, nm);
      desc.const_init_guard = gdef;
    }
    else if (has_flag) {
      snprintf(gdef, sizeof gdef, "!cst_%s__set", nm);
      desc.const_init_guard = gdef;
    }
    else if (h.lv->init_guarded) {
      snprintf(gdef, sizeof gdef, "sp_init_in_progress_%s", nm);
      desc.const_init_guard = gdef;
    }
  }
  else {
    return -1;
  }

  int sid = lir_add_slot(b->fn, &desc);
  free(fg.p);
  if (mark_p && mark_p != mk) free((void *)mark_p);
  if (slot_repr) *slot_repr = r;
  return sid;
}

static int lir_snapshot_const_write(LirBuild *b, int id, Repr *slot_repr) {
  if (!b->fn->is_toplevel) return -1;
  if (elab_builder_class(b->c, id) >= 0 || an_class_presence_write(b->c, id)) return -1;
  HolderRef h;
  if (!holder_of_node_in(b->c, id, b->class_body_id, &h) || h.kind != HK_CONST || !h.lv)
    return -1;
  if (h.lv->type == TY_UNKNOWN || ty_is_nil_or_void(h.lv->type) ||
      h.lv->init_guarded || h.lv->type == TY_CLASS ||
      (h.lv->type == TY_POLY && b->c->has_anonymous_classes) ||
      h.r.big || h.r.kind == RK_OPT)
    return -1;
  if (h.r.as_ty == TY_STRING && !h.r.handle) return -1;
  Repr r = lir_val_repr(h.r);
  if (!lir_supported_repr(b->c, r)) return -1;
  const char *nm = h.lv->name;
  if (!nm || strlen(nm) >= LIR_MAX_C_NAME_LEN) return -1;

  LirSlotDesc desc;
  memset(&desc, 0, sizeof desc);
  desc.kind = HK_CONST;
  desc.cid = -1;
  desc.idx = 0;
  desc.ivar_nilbit_idx = -1;
  desc.ty = r.as_ty;
  desc.is_opt = (unsigned char)(r.kind == RK_OPT);
  desc.repr = r;

  char cbuf[256], sflag[272];
  snprintf(cbuf, sizeof cbuf, "cst_%s", nm);
  desc.c_name = cbuf;
  desc.debug_name = nm;
  if (const_has_flag(h.lv)) {
    snprintf(sflag, sizeof sflag, "cst_%s__set", nm);
    desc.const_set_flag = sflag;
  }
  int sid = lir_add_slot(b->fn, &desc);
  if (slot_repr) *slot_repr = r;
  return sid;
}

int lir_snapshot_local_by_name(LirBuild *b, const char *name, Repr *slot_repr) {
  if (!name || !b->scope) return -1;
  LocalVar *lv = scope_local(b->scope, name);
  if (!lv || !lir_cell_local_supported(b->c, b->scope, lv) || lv->type == TY_UNKNOWN || ty_is_nil_or_void(lv->type))
    return -1;
  Repr raw = repr_of_slot(b->c, lv);
  if (raw.big || (raw.as_ty == TY_STRING && !raw.handle)) return -1;
  Repr r = lir_val_repr(raw);
  if (!lir_supported_repr(b->c, r)) return -1;
  int idx = (int)(lv - b->scope->locals);
  if (idx < 0 || idx >= b->scope->nlocals) return -1;
  int use_cell = lv->is_cell && !lir_is_scope_blk_param(b->scope, lv);
  char cbuf[256];
  if (use_cell) snprintf(cbuf, sizeof cbuf, "(*_cell_%s)", rename_local(lv->name));
  else snprintf(cbuf, sizeof cbuf, "lv_%s", rename_local(lv->name));
  LirSlotDesc desc;
  memset(&desc, 0, sizeof desc);
  desc.kind = HK_LOCAL;
  desc.is_cell = (unsigned char)(use_cell != 0);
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

void lir_emit_loop_poll_ex(LirBuild *b, int pnode, int counted, int eager_sig) {
  unsigned char pf = 0;
  if (g_cgp.uses_threads) pf |= LIR_POLL_THREADS;
  if (g_cgp.uses_finalizers) pf |= LIR_POLL_FINALIZERS;
  if (sig_polls() && !poll_in_pure(b->c, pnode) &&
      (!counted || b->loop_depth <= 1 || loop_keeps_sig_poll(b->c, pnode))) {
    pf |= LIR_POLL_SIGNALS;
    if (eager_sig || loop_pass_grows(b->c, pnode)) pf |= LIR_POLL_SIGNALS_EAGER;
  }
  LirInst *poll = lir_emit(b->fn, b->cur_bb, LIR_LOOP_POLL, -1, pnode);
  poll->u.poll_flags = pf;
}

static void lir_emit_loop_poll(LirBuild *b, int pnode) {
  lir_emit_loop_poll_ex(b, pnode, 0, 0);
}

int lir_snapshot_callee(LirBuild *b, int mi, int self_cls_id) {
  Scope *cal = &b->c->scopes[mi];
  ScopeAbi cabi = repr_scope_abi(b->c, mi);
  LirCalleeDesc cd;
  memset(&cd, 0, sizeof cd);
  cd.mi = mi;
  cd.c_name = (char *)mc_method(b->c, cal);
  cd.abi = cabi;
  cd.self_ty = cal->class_id >= 0 ? ty_object(cal->class_id) : TY_UNKNOWN;
  cd.self_cls_id = cabi.takes_self_cls ? self_cls_id : -1;
  cd.no_gc = (unsigned char)scope_cannot_collect(b->c, mi);
  cd.nparams = cal->nparams + (cabi.has_blk_param ? 1 : 0);
  Repr *prs = cd.nparams > 0 ? sp_xcalloc((size_t)cd.nparams, sizeof(Repr)) : NULL;
  for (int k = 0; k < cal->nparams; k++) {
    const LocalVar *plv = cal->pnames[k] ? scope_local(cal, cal->pnames[k]) : NULL;
    prs[k] = plv ? lir_val_repr(repr_of_slot(b->c, plv)) : repr_storage(b->c, TY_POLY);
  }
  if (cabi.has_blk_param)
    prs[cal->nparams] = repr_storage(b->c, TY_PROC);
  cd.param_reprs = prs;
  int id = lir_add_callee(b->fn, &cd);
  free(prs);
  return id;
}

int lir_snapshot_ctor(LirBuild *b, int cid, int initm) {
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

int lir_snapshot_field(LirBuild *b, const CplanAttrAccess *aa, Repr field_r) {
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
  if (b->in_default_expr) {
    HolderRef dh;
    if (!holder_of_node(b->c, id, &dh)) return lir_fail(b, "opt-default-slot");
    if (dh.kind == HK_LOCAL) return lir_fail(b, "opt-default-local");
    if (dh.kind == HK_IVAR) {
      if (b->override_self_val < 0 || dh.cid < 0 || dh.idx < 0 ||
          b->fn->vals[b->override_self_val].repr.kind != RK_PTR ||
          !ty_is_object(b->fn->vals[b->override_self_val].repr.as_ty) ||
          ty_object_class(b->fn->vals[b->override_self_val].repr.as_ty) != dh.cid)
        return lir_fail(b, "opt-default-ivar");
      if (dh.r.big || (dh.r.as_ty == TY_STRING && !dh.r.handle))
        return lir_fail(b, "opt-default-ivar");
      Repr fr = lir_val_repr(dh.r);
      if (!lir_supported_repr(b->c, fr)) return lir_fail(b, "opt-default-ivar");
      ClassInfo *ci = &b->c->classes[dh.cid];
      if (dh.idx >= ci->nivars) return lir_fail(b, "opt-default-ivar");
      int nb = ivar_nilbit_index(b->c, dh.cid, dh.idx);
      if (fr.kind == RK_OPT && nb < 0) return lir_fail(b, "opt-default-ivar");
      char fbuf[160];
      snprintf(fbuf, sizeof fbuf, "iv_%s", iv_c(ci->ivars[dh.idx] + 1));
      LirFieldDesc fd;
      memset(&fd, 0, sizeof fd);
      fd.recv_cid = dh.cid;
      fd.ivar_idx = dh.idx;
      fd.obj_ty = ty_object(dh.cid);
      fd.repr = fr;
      fd.ivar_nilbit_idx = (fr.kind == RK_OPT) ? nb : -1;
      fd.is_opt = (unsigned char)(fr.kind == RK_OPT);
      fd.c_field = fbuf;
      fd.ruby_cls_name = class_ruby_name(b->c, dh.cid) ? class_ruby_name(b->c, dh.cid) : ci->name;
      int fid = lir_add_field(b->fn, &fd);
      int d = lir_new_val(b->fn, fr);
      if (fr.kind == RK_PTR && !fr.may_nil && !cplan_scope_is_init(b->scope)) b->fn->vals[d].non_null = 1;
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OBJ_FIELD_GET, d, id);
      in->a = b->override_self_val;
      in->u.field.field_id = fid;
      in->u.field.nil_msg = ci->ivars[dh.idx];
      return d;
    }
  }
  Repr sr;
  int sid = lir_snapshot_slot(b, id, &sr);
  if (sid < 0) return lir_fail(b, "slot-read");
  int d = lir_new_val(b->fn, sr);
  NodeKind slk = nt_kind(b->nt, id);
  int is_plain_read = (slk == NK_LocalVariableReadNode || slk == NK_InstanceVariableReadNode ||
                       slk == NK_ConstantReadNode || slk == NK_ConstantPathNode);
  if (is_plain_read && sr.kind == RK_PTR && !sr.may_nil && !repr_of(b->c, id).may_nil &&
      !(b->fn->slots[sid].kind == HK_IVAR && cplan_scope_is_init(b->scope)))
    b->fn->vals[d].non_null = 1;
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_LOAD_SLOT, d, id);
  in->u.slot_id = sid;
  if (sr.kind == RK_BOXED && b->fn->slots[sid].kind == HK_LOCAL) {
    TyKind nn = comp_nilnarrow_of(b->c, id);
    if (nn != TY_UNKNOWN && nn != TY_POLY && nn != TY_NIL && nn != TY_VOID &&
        !(nn == TY_INT && repr_of(b->c, id).big)) {
      Repr nr = lir_val_repr(repr_storage(b->c, nn));
      if (nr.kind != RK_BOXED && !nr.big && lir_supported_repr(b->c, nr)) {
        int ud = lir_new_val(b->fn, nr);
        LirInst *un = lir_emit(b->fn, b->cur_bb, LIR_UNBOX, ud, id);
        un->a = d;
        un->u.unbox.ty = nr.as_ty;
        un->u.unbox.arg_int_chk = 0;
        return ud;
      }
    }
  }
  return d;
}

static int lower_slot_write(LirBuild *b, int id, int val, int val_node) {
  if (b->in_default_expr) return lir_fail(b, "opt-default-write");
  Repr sr;
  int sid = lir_snapshot_slot(b, id, &sr);
  if (sid < 0) return lir_fail(b, "slot-write");
  if (b->fn->slots[sid].kind == HK_IVAR && b->fn->abi.self_kind == SA_SELF_VOBJ)
    return lir_fail(b, "vobj-ivar-write");
  int cv = lower_coerce(b, val, sr, val_node >= 0 ? val_node : id);
  if (b->failed) return -1;
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_STORE_SLOT, -1, id);
  in->u.slot_id = sid;
  in->a = cv;
  if (lir_is_array_widened(b->fn, val, cv))
    return cv;
  return val;
}

int lir_self_repr(Compiler *c, const Scope *s, ScopeAbi abi, Repr *out, int *non_null_out) {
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

int lir_lower_self(LirBuild *b, int id) {
  if (b->override_self_val >= 0) return b->override_self_val;
  if (b->in_default_expr) return lir_fail(b, "opt-default-self");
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

int lir_prim_to_binop(BopPrim p, LirBinOp *out) {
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

int lower_opt_unwrap_recv(LirBuild *b, int vid, const char *op_nm, int node) {
  if (b->failed || vid < 0) return -1;
  Repr sr = b->fn->vals[vid].repr;
  if (sr.kind != RK_OPT) return vid;
  int d = lir_new_val_ty(b, sr.as_ty);
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OPT_UNWRAP, d, node);
  in->a = vid;
  in->u.unwrap.nil_msg = op_nm;
  in->u.unwrap.kind = 0;
  return d;
}

int lower_opt_unwrap_kind(LirBuild *b, int vid, unsigned char kind, const char *msg, int node) {
  if (b->failed || vid < 0) return -1;
  Repr sr = b->fn->vals[vid].repr;
  if (sr.kind != RK_OPT) return vid;
  int d = lir_new_val_ty(b, sr.as_ty);
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_OPT_UNWRAP, d, node);
  in->a = vid;
  in->u.unwrap.nil_msg = msg;
  in->u.unwrap.kind = kind;
  return d;
}

int emit_lir_call_op(LirBuild *b, int id, const BuiltinOp *row, const char *nil_msg,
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

int lower_poly_binop(LirBuild *b, int id, const BuiltinOp *prow,
                            const char *written_nm, int lv, int rv) {
  if (!prow || prow->prim == BP_NONE) return lir_fail(b, "poly-binop-row");
  /* Always bind the canonical boxed row (TY_POLY for ==/!=, BOP_POLY_BINOP for
     others) so GC/protection effects never inherit a scalar/TY_NIL NO_GC row. */
  const BuiltinOp *brow = (prow->prim == BP_EQ || prow->prim == BP_NE)
    ? bop_find(TY_POLY, prow->name, 1, 0)
    : bop_find(BOP_POLY_BINOP, prow->name, 1, 0);
  if (!brow || brow->prim != prow->prim) return lir_fail(b, "poly-binop-row");
  prow = brow;
  if (prow->prim == BP_EQ || prow->prim == BP_NE) {
    if (!cplan_poly_eq_plain(b->c, id, prow->prim == BP_NE))
      return lir_fail(b, "poly-eq");
  }
  else if (!cplan_poly_binop_plain(b->c, id, prow->name, id == b->cond_node_id)) {
    return lower_poly_binop_switch(b, id, prow, written_nm, lv, rv);
  }
  Repr poly_r = repr_storage(b->c, TY_POLY);
  lv = lower_coerce(b, lv, poly_r, id);
  if (b->failed) return -1;
  rv = lower_coerce(b, rv, poly_r, id);
  if (b->failed) return -1;
  int is_bool = (prow->prim == BP_EQ || prow->prim == BP_NE ||
                 prow->prim == BP_LT || prow->prim == BP_LE ||
                 prow->prim == BP_GT || prow->prim == BP_GE);
  return emit_lir_call_op(b, id, prow, written_nm, lv, rv,
                          is_bool ? repr_storage(b->c, TY_BOOL) : poly_r, 0);
}

int lower_scalar_binop(LirBuild *b, int id, LirBinOp bop, const char *nm,
                              const BuiltinOp *row, int lv, int rv);

int lir_opt_int_bitop_ok(LirBuild *b, int id, int rv, const char *op) {
  if (!op || rv < 0) return 0;
  Repr rr = b->fn->vals[rv].repr;
  if (rr.kind != RK_OPT || rr.as_ty != TY_INT) return 0;
  TyKind tk = TY_INT;
  const BuiltinOp *row = bop_find_arg(TY_INT, op, 1, 0, lir_single_arg_kind, &tk);
  if (!row || (row->prim != BP_BAND && row->prim != BP_BOR && row->prim != BP_BXOR))
    return 0;
  Repr nr = repr_of(b->c, id);
  if (nr.big || nr.kind == RK_BOXED || nr.as_ty != TY_INT) return 0;
  if (cplan_has_method_missing(b->c, id, comp_core_class(b->c, CORE_NILCLASS), 0) ||
      cplan_nil_lookup(b->c, id, op).mi >= 0 ||
      cplan_nil_builtin_altered(b->c, id, op))
    return 0;
  return 1;
}

static int lower_opw_binop(LirBuild *b, int id, int cur_val, int rhs,
                           const char *op, const char *err_binop,
                           const char *err_ov, const char *err_nil) {
  if (!op) return lir_fail(b, err_binop);
  Repr cr = b->fn->vals[cur_val].repr;
  Repr rr = b->fn->vals[rhs].repr;
  if (cr.kind == RK_BOXED || rr.kind == RK_BOXED) {
    const BuiltinOp *prow = bop_find(BOP_POLY_BINOP, op, 1, 0);
    if (!prow || prow->prim == BP_NONE) return lir_fail(b, err_binop);
    return lower_poly_binop(b, id, prow, op, cur_val, rhs);
  }
  TyKind ct = cr.as_ty;
  TyKind rt = rr.as_ty;
  const BuiltinOp *row = bop_find_arg(ct, op, 1, 0, lir_single_arg_kind, &rt);
  LirBinOp bop;
  if (row && row->prim == BP_STR_PLUS) bop = LBIN_ADD;
  else if (!row || !lir_prim_to_binop(row->prim, &bop)) return lir_fail(b, err_binop);
  if (lir_implied_has_user(b->c, id, -1, ct, op)) return lir_fail(b, err_ov);
  if (lir_val_may_be_nil(b->fn, cur_val, 0)) {
    if (cplan_has_method_missing(b->c, id, comp_core_class(b->c, CORE_NILCLASS), 0) ||
        cplan_nil_lookup(b->c, id, op).mi >= 0 ||
        (is_nil_method(op) && !lir_opt_int_bitop_ok(b, id, cur_val, op)))
      return lir_fail(b, err_nil);
  }
  return lower_scalar_binop(b, id, bop, op, row, cur_val, rhs);
}

int lower_nullable_str_arg(LirBuild *b, int arg_node, const char *err_reason) {
  int v = lower_val(b, arg_node);
  if (b->failed || lir_terminated(b)) return -1;
  Repr sr = b->fn->vals[v].repr;
  if (sr.as_ty == TY_NIL)
    return lower_const_nil_as(b, repr_storage(b->c, TY_STRING), arg_node);
  if (sr.kind != RK_PTR || sr.as_ty != TY_STRING)
    return lir_fail(b, err_reason);
  return v;
}

int lir_check_str_nil_bytesize(LirBuild *b, int id, int rv,
                                      const char *written_nm, const char *err_reason) {
  if (b->fn->vals[rv].non_null) return 0;
  const BuiltinOp *brow = bop_find(TY_STRING, "bytesize", 0, 0);
  if (!brow || brow->prim != BP_ZERO_TEMPLATE) return lir_fail(b, err_reason);
  emit_lir_call_op(b, id, brow, written_nm, rv, -1, repr_storage(b->c, TY_INT), 0);
  return b->failed ? -1 : 0;
}

int lower_scalar_binop(LirBuild *b, int id, LirBinOp bop, const char *nm,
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
    int r_is_nil = (rr.as_ty == TY_NIL);
    if (!r_is_nil && rr.kind == RK_BOXED) {
      /* Check if rv is a direct LIR_CONST_NIL in the current block. */
      LirBlock *cbb = &b->fn->blocks[b->cur_bb];
      for (int ii = cbb->ninsts - 1; ii >= 0; ii--) {
        if (cbb->insts[ii].dst == rv) {
          r_is_nil = (cbb->insts[ii].op == LIR_CONST_NIL);
          break;
        }
      }
    }
    if (lr.kind == RK_OPT && r_is_nil) {
      int is_n = lower_is_nil(b, lv, id);
      return (bop == LBIN_NE) ? lir_negate_bool(b, is_n, id) : is_n;
    }
    if (lr.kind == RK_OPT && rr.kind == RK_BOXED) {
      const BuiltinOp *prow = bop_find(TY_POLY, nm, 1, 0);
      if (prow) {
        int blv = lower_coerce(b, lv, repr_storage(b->c, TY_POLY), id);
        if (b->failed) return -1;
        return lower_poly_binop(b, id, prow, nm, blv, rv);
      }
    }
    return lir_fail(b, "opt-eq");
  }
  if (lr.kind == RK_OPT) {
    if (lr.as_ty == TY_INT && rr.kind != RK_BOXED &&
        (bop == LBIN_BAND || bop == LBIN_BOR || bop == LBIN_BXOR))
      lv = lower_opt_unwrap_kind(b, lv, 4, nm, id);
    else
      lv = lower_opt_unwrap_recv(b, lv, nm, id);
    if (b->failed || lv < 0) return -1;
    lr = b->fn->vals[lv].repr;
  }
  if (is_ord && rr.kind == RK_OPT) {
    if ((lr.as_ty != TY_INT && lr.as_ty != TY_FLOAT) || (rr.as_ty != TY_INT && rr.as_ty != TY_FLOAT))
      return lir_fail(b, "opt-ord-rhs");
    rv = lower_opt_unwrap_kind(b, rv, lr.as_ty == TY_FLOAT ? 2 : 1, NULL, id);
    if (b->failed || rv < 0) return -1;
    rr = b->fn->vals[rv].repr;
  }
  if (rr.kind == RK_OPT) {
    if (lr.as_ty != rr.as_ty) return lir_fail(b, "opt-rhs");
    if (bop == LBIN_SHL || bop == LBIN_SHR)
      rv = lower_opt_unwrap_kind(b, rv, 3, NULL, id);
    else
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
    if (is_eq || is_ord) {
      if (is_ord && lir_implied_has_user(b->c, id, -1, TY_STRING, "<=>"))
        return lir_fail(b, "str-cmp-override");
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
    int bool_bit = (lr.as_ty == TY_BOOL &&
                    (bop == LBIN_BAND || bop == LBIN_BOR || bop == LBIN_BXOR));
    if (!is_eq && !bool_bit) return lir_fail(b, "bool-sym-binop");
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
    if (bop == LBIN_DIV || bop == LBIN_MOD) {
      int nonzero_const = 0;
      LirBlock *cbb = &b->fn->blocks[b->cur_bb];
      for (int ii = cbb->ninsts - 2; ii >= 0; ii--) {
        if (cbb->insts[ii].dst == rv) {
          nonzero_const = (cbb->insts[ii].op == LIR_CONST_INT && cbb->insts[ii].u.i != 0);
          break;
        }
      }
      if (!nonzero_const)
        in->raise_site = lir_snap_raise_site(b, id, bop == LBIN_DIV ? "Integer#/" : "Integer#%");
    }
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
  if ((lr.kind == RK_BOXED || rr.kind == RK_BOXED) && nm) {
    const BuiltinOp *prow = bop_find(BOP_POLY_BINOP, nm, 1, 0);
    if (!prow || prow->prim == BP_NONE) prow = bop_find(TY_POLY, nm, 1, 0);
    if (prow && prow->prim != BP_NONE)
      return lower_poly_binop(b, id, prow, nm, lv, rv);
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
    if (!cplan_hash_no_default_block(b->c, recv_n)) return lir_fail(b, "hash-default-block");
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
    if (!cplan_hash_no_default_block(b->c, recv_n)) return lir_fail(b, "hash-default-block");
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
  int res = lower_opw_binop(b, id, cur_val, rhs, op, "index-opw-binop", "index-opw-override", "index-opw-nil");
  if (b->failed) return -1;
  int store_v = lir_coerce_elem(b, res, vt, id);
  if (b->failed) return -1;
  LirInst *st = lir_emit(b->fn, b->cur_bb, is_arr ? LIR_ARRAY_SET : LIR_HASH_SET, -1, id);
  st->a = rv; st->b = kv; st->c_op = store_v;
  return want_val ? res : -1;
}

/* ---- Integer, Range+Integer, or Class-Dispatch Case/When -> LIR_TERM_SWITCH ---- */

static int lir_const_int_range(const NodeTable *nt, int n, long long *lo, long long *hi, int *excl) {
  if (n < 0 || nt_kind(nt, n) != NK_RangeNode) return 0;
  int ln = nt_ref(nt, n, "left"), rn = nt_ref(nt, n, "right");
  if (ln < 0 || rn < 0) return 0;
  if (nt_kind(nt, ln) != NK_IntegerNode || nt_str(nt, ln, "bigval")) return 0;
  if (nt_kind(nt, rn) != NK_IntegerNode || nt_str(nt, rn, "bigval")) return 0;
  if (lo) *lo = nt_int(nt, ln, "value", 0);
  if (hi) *hi = nt_int(nt, rn, "value", 0);
  if (excl) *excl = nt_range_excl(nt, n) ? 1 : 0;
  return 1;
}

static int lower_int_range_case(LirBuild *b, int id, int pred_n, const int *whens,
                                int conds_n, int else_n, int last_range_arm, int want_val) {
  if (lir_implied_has_user(b->c, id, -1, TY_INT, "===") ||
      lir_implied_has_user(b->c, id, -1, TY_INT, "==") ||
      lir_implied_has_user(b->c, id, -1, TY_RANGE, "==="))
    return lir_fail(b, "case-eqq-override");
  int pv = lower_val(b, pred_n);
  if (b->failed || lir_terminated(b)) return -1;
  Repr pr = b->fn->vals[pv].repr;
  int is_poly = 0, is_opt = 0;
  const BuiltinOp *rcov_row = NULL, *peq_row = NULL;
  if (pr.as_ty == TY_INT && pr.kind == RK_SCALAR) {
    /* direct scalar int comparisons */
  }
  else if (pr.as_ty == TY_INT && pr.kind == RK_OPT) {
    is_opt = 1;
  }
  else if (pr.kind == RK_BOXED && cplan_poly_case_int_plain(b->c, id)) {
    TyKind pt = TY_POLY;
    rcov_row = bop_find_arg(TY_RANGE, "===", 1, 0, lir_single_arg_kind, &pt);
    peq_row = bop_find(TY_POLY, "==", 1, 0);
    if (!rcov_row || rcov_row->prim != BP_RANGE_COVER_POLY ||
        !peq_row || peq_row->prim != BP_EQ)
      return lir_fail(b, "case-pred-type");
    is_poly = 1;
  }
  else {
    return lir_fail(b, "case-pred-type");
  }

  int *arm_bbs = sp_xmalloc(sizeof(int) * (size_t)conds_n);
  for (int i = 0; i < conds_n; i++) arm_bbs[i] = lir_add_block(b);
  int def_bb = lir_add_block(b);
  int merge_bb = lir_add_block(b);
  Repr res_r;
  int merge_v = lir_merge_param(b, id, want_val, merge_bb, &res_r);
  if (b->failed) { free(arm_bbs); return -1; }

  int subj = pv;
  if (is_opt) {
    int is_n = lower_is_nil(b, pv, id);
    if (b->failed) { free(arm_bbs); return -1; }
    int nonnil_bb = lir_add_block(b);
    lir_set_branch(b, is_n, def_bb, nonnil_bb, id);
    b->cur_bb = nonnil_bb;
    subj = lower_opt_unwrap_kind(b, pv, 0, NULL, id);
    if (b->failed) { free(arm_bbs); return -1; }
  }

  /* Lower when[0..last_range_arm] in exact Ruby clause order. */
  for (int wi = 0; wi <= last_range_arm; wi++) {
    int nwc = 0;
    const int *wc = nt_arr(b->nt, whens[wi], "conditions", &nwc);
    for (int j = 0; j < nwc; j++) {
      int next_bb = lir_add_block(b);
      long long lo = 0, hi = 0;
      int excl = 0;
      if (lir_const_int_range(b->nt, wc[j], &lo, &hi, &excl)) {
        int vlo = lir_new_val_ty(b, TY_INT);
        lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, vlo, wc[j])->u.i = lo;
        int vhi = lir_new_val_ty(b, TY_INT);
        lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, vhi, wc[j])->u.i = hi;
        if (is_poly) {
          int vrng = lir_new_val(b->fn, lir_val_repr(repr_storage(b->c, TY_RANGE)));
          LirInst *rn = lir_emit(b->fn, b->cur_bb, LIR_RANGE_NEW, vrng, wc[j]);
          rn->a = vlo; rn->b = vhi; rn->u.i = excl;
          int hit = emit_lir_call_op(b, wc[j], rcov_row, "===", vrng, subj,
                                     repr_storage(b->c, TY_BOOL), 0);
          if (b->failed) { free(arm_bbs); return -1; }
          lir_set_branch(b, hit, arm_bbs[wi], next_bb, wc[j]);
        }
        else {
          int ge_v = lir_new_val_ty(b, TY_BOOL);
          LirInst *ge = lir_emit(b->fn, b->cur_bb, LIR_BINOP, ge_v, wc[j]);
          ge->u.binop = LBIN_GE; ge->a = subj; ge->b = vlo;
          int hi_bb = lir_add_block(b);
          lir_set_branch(b, ge_v, hi_bb, next_bb, wc[j]);
          b->cur_bb = hi_bb;
          int le_v = lir_new_val_ty(b, TY_BOOL);
          LirInst *le = lir_emit(b->fn, b->cur_bb, LIR_BINOP, le_v, wc[j]);
          le->u.binop = excl ? LBIN_LT : LBIN_LE; le->a = subj; le->b = vhi;
          lir_set_branch(b, le_v, arm_bbs[wi], next_bb, wc[j]);
        }
      }
      else {
        long long k = nt_int(b->nt, wc[j], "value", 0);
        int vk = lir_new_val_ty(b, TY_INT);
        lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, vk, wc[j])->u.i = k;
        if (is_poly) {
          int bk = lower_coerce(b, vk, repr_storage(b->c, TY_POLY), wc[j]);
          if (b->failed) { free(arm_bbs); return -1; }
          int eq_v = emit_lir_call_op(b, wc[j], peq_row, "==", subj, bk,
                                      repr_storage(b->c, TY_BOOL), 0);
          if (b->failed) { free(arm_bbs); return -1; }
          lir_set_branch(b, eq_v, arm_bbs[wi], next_bb, wc[j]);
        }
        else {
          int eq_v = lir_new_val_ty(b, TY_BOOL);
          LirInst *eq = lir_emit(b->fn, b->cur_bb, LIR_BINOP, eq_v, wc[j]);
          eq->u.binop = LBIN_EQ; eq->a = subj; eq->b = vk;
          lir_set_branch(b, eq_v, arm_bbs[wi], next_bb, wc[j]);
        }
      }
      b->cur_bb = next_bb;
    }
  }

  /* Collapse any trailing pure-integer-literal arms into one LIR_TERM_SWITCH. */
  if (last_range_arm + 1 < conds_n) {
    int cap = 16, ncase_keys = 0;
    long long *case_keys = sp_xmalloc(sizeof(long long) * (size_t)cap);
    int *case_arm = sp_xmalloc(sizeof(int) * (size_t)cap);
    for (int wi = last_range_arm + 1; wi < conds_n; wi++) {
      int nwc = 0;
      const int *wc = nt_arr(b->nt, whens[wi], "conditions", &nwc);
      for (int j = 0; j < nwc; j++) {
        long long k = nt_int(b->nt, wc[j], "value", 0);
        int dup = 0;
        for (int s = 0; s < ncase_keys; s++) if (case_keys[s] == k) { dup = 1; break; }
        if (!dup) {
          if (ncase_keys == cap) {
            cap *= 2;
            case_keys = sp_xrealloc(case_keys, sizeof(long long) * (size_t)cap);
            case_arm = sp_xrealloc(case_arm, sizeof(int) * (size_t)cap);
          }
          case_keys[ncase_keys] = k;
          case_arm[ncase_keys++] = wi;
        }
      }
    }
    int sw_val = subj;
    if (is_poly) {
      long long miss = 0;
      for (;;) {
        int hit = 0;
        for (int s = 0; s < ncase_keys; s++) if (case_keys[s] == miss) { hit = 1; break; }
        if (!hit) break;
        miss++;
      }
      sw_val = lir_new_val_ty(b, TY_INT);
      LirInst *pci = lir_emit(b->fn, b->cur_bb, LIR_POLY_CASE_INT, sw_val, id);
      pci->a = subj;
      pci->u.poly_case.nkeys = ncase_keys;
      pci->u.poly_case.keys = sp_xmalloc(sizeof(long long) * (size_t)ncase_keys);
      memcpy(pci->u.poly_case.keys, case_keys, sizeof(long long) * (size_t)ncase_keys);
      pci->u.poly_case.miss = miss;
    }
    LirTerm *st = &b->fn->blocks[b->cur_bb].term;
    st->kind = LIR_TERM_SWITCH;
    st->cond = sw_val;
    st->node = id;
    lir_edge_set(&st->edge, def_bb, NULL, 0);
    for (int s = 0; s < ncase_keys; s++)
      lir_term_add_case(st, case_keys[s], arm_bbs[case_arm[s]], NULL, 0);
    free(case_keys);
    free(case_arm);
  }
  else {
    lir_set_jmp(b, def_bb, NULL, 0, id);
  }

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

/* Sequential `if`/`else` lowering for `case pred when expr1 ...` where `pred`
   and every `when` condition are plain Integer (scalar or opt) or Symbol
   expressions (plus optional constant Integer ranges when `pred` is Integer).
   Evaluates `pred` once and each `when` condition in exact Ruby source order. */
static int lower_expr_case(LirBuild *b, int id, int pred_n, const int *whens,
                           int conds_n, int else_n, int want_val) {
  Repr pr0 = repr_of(b->c, pred_n);
  TyKind key_ty = TY_UNKNOWN;
  int any_opt = 0, any_rng = 0;
  if (pr0.as_ty == TY_INT && !pr0.big && (pr0.kind == RK_SCALAR || pr0.kind == RK_OPT)) {
    key_ty = TY_INT;
    if (pr0.kind == RK_OPT) any_opt = 1;
  }
  else if (pr0.as_ty == TY_SYMBOL && pr0.kind == RK_SCALAR && !pr0.may_nil) {
    key_ty = TY_SYMBOL;
  }
  else {
    return lir_fail(b, "case-non-int");
  }

  for (int i = 0; i < conds_n; i++) {
    int nwc = 0;
    const int *wc = nt_arr(b->nt, whens[i], "conditions", &nwc);
    for (int j = 0; j < nwc; j++) {
      if (nt_kind(b->nt, wc[j]) == NK_SplatNode) return lir_fail(b, "case-non-int");
      if (key_ty == TY_INT && lir_const_int_range(b->nt, wc[j], NULL, NULL, NULL)) {
        any_rng = 1;
        continue;
      }
      Repr wr = repr_of(b->c, wc[j]);
      if (key_ty == TY_INT) {
        if (wr.as_ty != TY_INT || wr.big || (wr.kind != RK_SCALAR && wr.kind != RK_OPT))
          return lir_fail(b, "case-non-int");
        if (wr.kind == RK_OPT) any_opt = 1;
      }
      else {
        if (wr.as_ty != TY_SYMBOL || wr.kind != RK_SCALAR || wr.may_nil)
          return lir_fail(b, "case-non-int");
      }
    }
  }

  if (lir_implied_has_user(b->c, id, -1, key_ty, "===") ||
      lir_implied_has_user(b->c, id, -1, key_ty, "=="))
    return lir_fail(b, "case-eqq-override");
  if (any_rng && (lir_implied_has_user(b->c, id, -1, TY_RANGE, "===") ||
                  lir_implied_has_user(b->c, id, -1, TY_INT, "<=>")))
    return lir_fail(b, "case-eqq-override");
  if (any_opt && (lir_implied_has_user(b->c, id, -1, TY_NIL, "===") ||
                  lir_implied_has_user(b->c, id, -1, TY_NIL, "==") ||
                  cplan_nil_builtin_altered(b->c, id, "===") ||
                  cplan_nil_builtin_altered(b->c, id, "==")))
    return lir_fail(b, "case-eqq-override");

  int pv = lower_val(b, pred_n);
  if (b->failed || lir_terminated(b)) return -1;
  Repr pr = b->fn->vals[pv].repr;
  if (pr.as_ty != key_ty || (key_ty == TY_INT ? (pr.big || (pr.kind != RK_SCALAR && !(any_opt && pr.kind == RK_OPT)))
                                              : (pr.kind != RK_SCALAR || pr.may_nil)))
    return lir_fail(b, "case-pred-type");

  int pv_is_nil = -1, pv_raw = pv;
  if (pr.kind == RK_OPT) {
    pv_is_nil = lower_is_nil(b, pv, id);
    if (b->failed) return -1;
  }

  int *arm_bbs = sp_xmalloc(sizeof(int) * (size_t)conds_n);
  for (int i = 0; i < conds_n; i++) arm_bbs[i] = lir_add_block(b);
  int def_bb = lir_add_block(b);
  int merge_bb = lir_add_block(b);
  Repr res_r;
  int merge_v = lir_merge_param(b, id, want_val, merge_bb, &res_r);
  if (b->failed) { free(arm_bbs); return -1; }

  int tests_live = 1;
  for (int wi = 0; wi < conds_n && tests_live; wi++) {
    int nwc = 0;
    const int *wc = nt_arr(b->nt, whens[wi], "conditions", &nwc);
    for (int j = 0; j < nwc && tests_live; j++) {
      int next_bb = lir_add_block(b);
      long long lo = 0, hi = 0;
      int excl = 0;
      if (key_ty == TY_INT && lir_const_int_range(b->nt, wc[j], &lo, &hi, &excl)) {
        if (pr.kind == RK_OPT) {
          int chk_bb = lir_add_block(b);
          lir_set_branch(b, pv_is_nil, next_bb, chk_bb, wc[j]);
          b->cur_bb = chk_bb;
          pv_raw = lower_opt_unwrap_kind(b, pv, 0, NULL, wc[j]);
          if (b->failed) { free(arm_bbs); return -1; }
        }
        int vlo = lir_new_val_ty(b, TY_INT);
        lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, vlo, wc[j])->u.i = lo;
        int vhi = lir_new_val_ty(b, TY_INT);
        lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, vhi, wc[j])->u.i = hi;
        int ge_v = lir_new_val_ty(b, TY_BOOL);
        LirInst *ge = lir_emit(b->fn, b->cur_bb, LIR_BINOP, ge_v, wc[j]);
        ge->u.binop = LBIN_GE; ge->a = pv_raw; ge->b = vlo;
        int hi_bb = lir_add_block(b);
        lir_set_branch(b, ge_v, hi_bb, next_bb, wc[j]);
        b->cur_bb = hi_bb;
        int le_v = lir_new_val_ty(b, TY_BOOL);
        LirInst *le = lir_emit(b->fn, b->cur_bb, LIR_BINOP, le_v, wc[j]);
        le->u.binop = excl ? LBIN_LT : LBIN_LE; le->a = pv_raw; le->b = vhi;
        lir_set_branch(b, le_v, arm_bbs[wi], next_bb, wc[j]);
      }
      else {
        int cv = lower_val(b, wc[j]);
        if (b->failed) { free(arm_bbs); return -1; }
        if (lir_terminated(b)) {
          b->cur_bb = next_bb;
          lir_set_unreachable(b, wc[j]);
          tests_live = 0;
          break;
        }
        Repr cr = b->fn->vals[cv].repr;
        if (cr.as_ty != key_ty || (key_ty == TY_INT ? (cr.big || (cr.kind != RK_SCALAR && !(any_opt && cr.kind == RK_OPT)))
                                                    : (cr.kind != RK_SCALAR || cr.may_nil))) {
          free(arm_bbs);
          return lir_fail(b, "case-non-int");
        }
        int cv_raw = cv;
        if (cr.kind == RK_OPT) {
          int cv_nil = lower_is_nil(b, cv, wc[j]);
          if (b->failed) { free(arm_bbs); return -1; }
          int cv_ok_bb = lir_add_block(b);
          if (pr.kind == RK_OPT) {
            int nil_chk_bb = lir_add_block(b);
            lir_set_branch(b, cv_nil, nil_chk_bb, cv_ok_bb, wc[j]);
            b->cur_bb = nil_chk_bb;
            lir_set_branch(b, pv_is_nil, arm_bbs[wi], next_bb, wc[j]);
          }
          else {
            lir_set_branch(b, cv_nil, next_bb, cv_ok_bb, wc[j]);
          }
          b->cur_bb = cv_ok_bb;
          cv_raw = lower_opt_unwrap_kind(b, cv, 0, NULL, wc[j]);
          if (b->failed) { free(arm_bbs); return -1; }
        }
        if (pr.kind == RK_OPT) {
          int pv_ok_bb = lir_add_block(b);
          lir_set_branch(b, pv_is_nil, next_bb, pv_ok_bb, wc[j]);
          b->cur_bb = pv_ok_bb;
          pv_raw = lower_opt_unwrap_kind(b, pv, 0, NULL, wc[j]);
          if (b->failed) { free(arm_bbs); return -1; }
        }
        int eq_v = lir_new_val_ty(b, TY_BOOL);
        LirInst *eq = lir_emit(b->fn, b->cur_bb, LIR_BINOP, eq_v, wc[j]);
        eq->u.binop = LBIN_EQ; eq->a = cv_raw; eq->b = pv_raw;
        lir_set_branch(b, eq_v, arm_bbs[wi], next_bb, wc[j]);
      }
      b->cur_bb = next_bb;
    }
  }
  if (tests_live) lir_set_jmp(b, def_bb, NULL, 0, id);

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

static int lower_int_case(LirBuild *b, int id, int want_val) {
  int pred_n = nt_ref(b->nt, id, "predicate");
  if (pred_n < 0) return lir_fail(b, "case-no-pred");
  int conds_n = 0;
  const int *whens = nt_arr(b->nt, id, "conditions", &conds_n);
  if (conds_n <= 0) return lir_fail(b, "case-empty");
  int else_n = nt_ref(b->nt, id, "else_clause");

  int all_int = 1, all_int_range = 1, all_sym = 1, last_range_arm = -1, total_keys = 0;
  for (int i = 0; i < conds_n; i++) {
    if (nt_kind(b->nt, whens[i]) != NK_WhenNode) return lir_fail(b, "case-when");
    int nwc = 0;
    const int *wc = nt_arr(b->nt, whens[i], "conditions", &nwc);
    if (nwc <= 0) return lir_fail(b, "case-when-empty");
    for (int j = 0; j < nwc; j++) {
      NodeKind wk = nt_kind(b->nt, wc[j]);
      int is_int = (wk == NK_IntegerNode && !nt_str(b->nt, wc[j], "bigval"));
      int is_rng = (!is_int && lir_const_int_range(b->nt, wc[j], NULL, NULL, NULL));
      if (!is_int) all_int = 0;
      if (is_rng) last_range_arm = i;
      if (!is_int && !is_rng) all_int_range = 0;
      if (wk != NK_SymbolNode || !nt_str(b->nt, wc[j], "value"))
        all_sym = 0;
      total_keys++;
    }
  }
  if (!all_int && all_int_range && last_range_arm >= 0)
    return lower_int_range_case(b, id, pred_n, whens, conds_n, else_n, last_range_arm, want_val);

  int switch_val = -1;
  int opt_pred_nil_val = -1;
  long long *case_keys = NULL;
  int *case_arm = NULL;
  int ncase_keys = 0;

  if (all_int || all_sym) {
    TyKind key_ty = all_int ? TY_INT : TY_SYMBOL;
    if (lir_implied_has_user(b->c, id, -1, key_ty, "===") ||
        lir_implied_has_user(b->c, id, -1, key_ty, "=="))
      return lir_fail(b, "case-eqq-override");
    int pv = lower_val(b, pred_n);
    if (b->failed || lir_terminated(b)) return -1;
    Repr pr = b->fn->vals[pv].repr;
    int poly_pred_val = -1;
    if (all_int && pr.as_ty == TY_INT && pr.kind == RK_OPT) {
      opt_pred_nil_val = pv;
    }
    else if (all_int && pr.kind == RK_BOXED && cplan_poly_case_int_plain(b->c, id)) {
      poly_pred_val = pv;
    }
    else if (pr.as_ty != key_ty || pr.kind != RK_SCALAR) {
      return lir_fail(b, "case-pred-type");
    }
    else {
      switch_val = pv;
    }
    case_keys = sp_xmalloc(sizeof(long long) * (size_t)total_keys);
    case_arm = sp_xmalloc(sizeof(int) * (size_t)total_keys);
    for (int i = 0; i < conds_n; i++) {
      int nwc = 0;
      const int *wc = nt_arr(b->nt, whens[i], "conditions", &nwc);
      for (int j = 0; j < nwc; j++) {
        long long k;
        if (all_int) {
          k = nt_int(b->nt, wc[j], "value", 0);
        }
        else {
          const char *sv = nt_str(b->nt, wc[j], "value");
          k = comp_sym_intern_n(b->c, sv, nt_str_len(b->nt, wc[j], "value"));
        }
        int dup = 0;
        for (int s = 0; s < ncase_keys; s++) if (case_keys[s] == k) { dup = 1; break; }
        if (!dup) {
          case_keys[ncase_keys] = k;
          case_arm[ncase_keys++] = i;
        }
      }
    }
    if (poly_pred_val >= 0) {
      long long miss = 0;
      for (;;) {
        int hit = 0;
        for (int s = 0; s < ncase_keys; s++) if (case_keys[s] == miss) { hit = 1; break; }
        if (!hit) break;
        miss++;
      }
      switch_val = lir_new_val_ty(b, TY_INT);
      LirInst *pci = lir_emit(b->fn, b->cur_bb, LIR_POLY_CASE_INT, switch_val, id);
      pci->a = poly_pred_val;
      pci->u.poly_case.nkeys = ncase_keys;
      pci->u.poly_case.keys = sp_xmalloc(sizeof(long long) * (size_t)ncase_keys);
      memcpy(pci->u.poly_case.keys, case_keys, sizeof(long long) * (size_t)ncase_keys);
      pci->u.poly_case.miss = miss;
    }
  }
  else {
    /* Class-dispatch `case obj when Cls1 ... when Cls2 ...`: every when condition
       must statically resolve via Layer 1 cplan_case_class_arm. */
    int cap = 32;
    case_keys = sp_xmalloc(sizeof(long long) * (size_t)cap);
    case_arm = sp_xmalloc(sizeof(int) * (size_t)cap);
    int cids[64];
    for (int i = 0; i < conds_n; i++) {
      int nwc = 0;
      const int *wc = nt_arr(b->nt, whens[i], "conditions", &nwc);
      for (int j = 0; j < nwc; j++) {
        int nc = cplan_case_class_arm(b->c, id, wc[j], cids, 64);
        if (nc <= 0) {
          free(case_keys); free(case_arm);
          return lower_expr_case(b, id, pred_n, whens, conds_n, else_n, want_val);
        }
        for (int m = 0; m < nc; m++) {
          long long k = cids[m];
          int dup = 0;
          for (int s = 0; s < ncase_keys; s++) if (case_keys[s] == k) { dup = 1; break; }
          if (!dup) {
            if (ncase_keys == cap) {
              cap *= 2;
              case_keys = sp_xrealloc(case_keys, sizeof(long long) * (size_t)cap);
              case_arm = sp_xrealloc(case_arm, sizeof(int) * (size_t)cap);
            }
            case_keys[ncase_keys] = k;
            case_arm[ncase_keys++] = i;
          }
        }
      }
    }
    int pv = lower_val(b, pred_n);
    if (b->failed || lir_terminated(b)) { free(case_keys); free(case_arm); return -1; }
    Repr pr = b->fn->vals[pv].repr;
    if (!(pr.kind == RK_BOXED || (pr.kind == RK_PTR && ty_is_object(pr.as_ty)))) {
      free(case_keys); free(case_arm);
      return lir_fail(b, "case-pred-type");
    }
    switch_val = lir_new_val_ty(b, TY_INT);
    LirInst *ci = lir_emit(b->fn, b->cur_bb, LIR_OBJ_CLS_ID, switch_val, id);
    ci->a = pv;
    ci->u.nil_msg = NULL;
  }

  int *arm_bbs = sp_xmalloc(sizeof(int) * (size_t)conds_n);
  for (int i = 0; i < conds_n; i++) arm_bbs[i] = lir_add_block(b);
  int def_bb = lir_add_block(b);
  int merge_bb = lir_add_block(b);
  Repr res_r;
  int merge_v = lir_merge_param(b, id, want_val, merge_bb, &res_r);
  if (b->failed) { free(case_keys); free(case_arm); free(arm_bbs); return -1; }

  int switch_bb = b->cur_bb;
  if (opt_pred_nil_val >= 0) {
    int is_n = lower_is_nil(b, opt_pred_nil_val, id);
    if (b->failed) { free(case_keys); free(case_arm); free(arm_bbs); return -1; }
    int sw_bb = lir_add_block(b);
    lir_set_branch(b, is_n, def_bb, sw_bb, id);
    b->cur_bb = sw_bb;
    switch_val = lower_opt_unwrap_kind(b, opt_pred_nil_val, 0, NULL, id);
    if (b->failed) { free(case_keys); free(case_arm); free(arm_bbs); return -1; }
    switch_bb = sw_bb;
  }

  LirTerm *st = &b->fn->blocks[switch_bb].term;
  st->kind = LIR_TERM_SWITCH;
  st->cond = switch_val;
  st->node = id;
  lir_edge_set(&st->edge, def_bb, NULL, 0);
  for (int s = 0; s < ncase_keys; s++)
    lir_term_add_case(st, case_keys[s], arm_bbs[case_arm[s]], NULL, 0);
  free(case_keys);
  free(case_arm);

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

/* Exception-region lowering:
   1. `begin; body; rescue [Cls1, Cls2 => e]; handler; [else; ...]; end` (bare, typed,
      multi-clause rescue chains with optional `TY_EXCEPTION`/`TY_POLY` binding and `else`;
      no `retry`).
   2. `begin; body; [rescue ...; [else; ...];] ensure; cleanup; end` (non-nested ensure;
      when combined with `rescue`, the inner `rescue[/else]` region nests cleanly inside
      the outer `ensure` `try` region; deferred `return` inside body/rescue/else is carried
      via SSA block parameters on `ensure_bb` with zero C flag boilerplate). */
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

static int lower_rescue_region(LirBuild *b, int id, int body_n, int rescue_n, int else_n, int want_val) {
  /* Pre-validate the entire rescue clause chain via Layer 1 cplan_rescue_clause. */
  CplanRescueClause clauses[16];
  int rnodes[16];
  int bind_sids[16];
  Repr bind_reprs[16];
  int ncl = 0;
  for (int rn = rescue_n; rn >= 0; rn = nt_ref(b->nt, rn, "subsequent")) {
    if (ncl >= 16) return lir_fail(b, "begin-exc");
    if (vp_first_jump(b->nt, rn, VJ_RETRY) >= 0) return lir_fail(b, "begin-exc");
    if (!cplan_rescue_clause(b->c, rn, &clauses[ncl])) return lir_fail(b, "begin-exc");
    int bsid = -1;
    Repr br = {0};
    int ref = nt_ref(b->nt, rn, "reference");
    if (ref >= 0) {
      if (nt_kind(b->nt, ref) != NK_LocalVariableTargetNode) return lir_fail(b, "begin-exc");
      const char *bnm = nt_str(b->nt, ref, "name");
      LocalVar *blv = bnm ? scope_local(b->scope, bnm) : NULL;
      if (!blv || (blv->type != TY_POLY && blv->type != TY_EXCEPTION))
        return lir_fail(b, "begin-exc");
      bsid = lir_snapshot_local_by_name(b, bnm, &br);
      if (bsid < 0 ||
          (br.kind != RK_BOXED && !(br.kind == RK_PTR && br.as_ty == TY_EXCEPTION)))
        return lir_fail(b, "begin-exc");
    }
    rnodes[ncl] = rn;
    bind_sids[ncl] = bsid;
    bind_reprs[ncl] = br;
    ncl++;
  }

  int catch_bb   = lir_add_block(b);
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
  int bv = lower_stmts(b, body_n, (else_n >= 0) ? 0 : want_val);
  b->exc_depth--;
  b->cur_unwind_bb = sv_unwind;
  if (b->failed) return -1;
  int any_merge = 0;
  if (!lir_terminated(b)) {
    int post_node = (else_n >= 0) ? else_n : id;
    lir_emit(b->fn, b->cur_bb, LIR_EXC_POP, -1, id);
    int post_bb = lir_add_block(b);
    lir_set_jmp(b, post_bb, NULL, 0, post_node);
    b->cur_bb = post_bb;
    int nv = bv;
    if (else_n >= 0) {
      nv = lower_stmts(b, nt_ref(b->nt, else_n, "statements"), want_val);
      if (b->failed) return -1;
    }
    if (!lir_terminated(b)) {
      int mv = -1;
      if (want_val) {
        mv = (nv >= 0) ? lower_coerce(b, nv, res_r, post_node) : lower_const_nil_as(b, res_r, post_node);
        if (b->failed) return -1;
      }
      lir_set_jmp1(b, merge_bb, mv, post_node);
      any_merge = 1;
    }
  }

  b->cur_bb = catch_bb;
  lir_emit(b->fn, b->cur_bb, LIR_EXC_LAND, -1, id);

  for (int ci = 0; ci < ncl; ci++) {
    int rn = rnodes[ci];
    const CplanRescueClause *cl = &clauses[ci];
    int body_bb = lir_add_block(b);
    int next_bb = (ci + 1 < ncl) ? lir_add_block(b) : reraise_bb;

    if (cl->kind == RC_BARE) {
      int m = lir_new_val_ty(b, TY_BOOL);
      LirInst *mi = lir_emit(b->fn, b->cur_bb, LIR_EXC_MATCH_STD, m, rn);
      mi->u.exc_cls = NULL;
      lir_set_branch(b, m, body_bb, next_bb, rn);
    }
    else {
      for (int ni = 0; ni < cl->n; ni++) {
        int m = lir_new_val_ty(b, TY_BOOL);
        LirInst *mi = lir_emit(b->fn, b->cur_bb, LIR_EXC_MATCH_STD, m, rn);
        mi->u.exc_cls = lir_intern_owned_str(b->fn, cl->names[ni], strlen(cl->names[ni]));
        int fail_bb = (ni + 1 < cl->n) ? lir_add_block(b) : next_bb;
        lir_set_branch(b, m, body_bb, fail_bb, rn);
        if (ni + 1 < cl->n) b->cur_bb = fail_bb;
      }
    }

    b->cur_bb = body_bb;
    if (bind_sids[ci] >= 0) {
      int ev = lir_new_val(b->fn, bind_reprs[ci]);
      if (bind_reprs[ci].kind == RK_PTR) b->fn->vals[ev].non_null = 1;
      lir_emit(b->fn, b->cur_bb, LIR_EXC_RESCUE_ENTER, ev, rn);
      LirInst *st = lir_emit(b->fn, b->cur_bb, LIR_STORE_SLOT, -1, rn);
      st->u.slot_id = bind_sids[ci];
      st->a = ev;
    }
    else {
      lir_emit(b->fn, b->cur_bb, LIR_EXC_RESCUE_ENTER, -1, rn);
    }
    b->rescue_depth++;
    int rv = lower_stmts(b, nt_ref(b->nt, rn, "statements"), want_val);
    b->rescue_depth--;
    if (b->failed) return -1;
    if (!lir_terminated(b)) {
      int mv = -1;
      if (want_val) {
        mv = (rv >= 0) ? lower_coerce(b, rv, res_r, rn) : lower_const_nil_as(b, res_r, rn);
        if (b->failed) return -1;
      }
      lir_emit(b->fn, b->cur_bb, LIR_EXC_RESCUE_EXIT, -1, rn);
      lir_set_jmp1(b, merge_bb, mv, rn);
      any_merge = 1;
    }

    if (ci + 1 < ncl) b->cur_bb = next_bb;
  }

  b->cur_bb = reraise_bb;
  lir_set_reraise(b, -1, rescue_n);

  b->cur_bb = merge_bb;
  if (!any_merge) lir_set_unreachable(b, id);
  return merge_v;
}

static int lower_begin_exc(LirBuild *b, int id, int want_val) {
  int body_n   = nt_ref(b->nt, id, "statements");
  int rescue_n = nt_ref(b->nt, id, "rescue_clause");
  int else_n   = nt_ref(b->nt, id, "else_clause");
  int ensure_n = nt_ref(b->nt, id, "ensure_clause");
  if (else_n >= 0 && rescue_n < 0) return lir_fail(b, "begin-exc");
  if (b->in_ensure_body) return lir_fail(b, "begin-exc");

  if (rescue_n >= 0 && ensure_n < 0)
    return lower_rescue_region(b, id, body_n, rescue_n, else_n, want_val);

  /* `begin; body; [rescue ...; [else; ...];] ensure; cleanup; end` */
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
  int bv = (rescue_n >= 0)
             ? lower_rescue_region(b, id, body_n, rescue_n, else_n, has_norm)
             : lower_stmts(b, body_n, has_norm);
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

int lower_array_literal(LirBuild *b, int id, TyKind hint_at) {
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
      else if (vr.kind == RK_SCALAR || vr.kind == RK_OPT || vr.kind == RK_BOXED ||
               (vr.kind == RK_STRUCT && vr.as_ty == TY_CLASS)) {
        int may_carry_enc = (vr.kind == RK_BOXED || vr.as_ty == TY_SYMBOL);
        if (may_carry_enc && ambig_enc && !enc_decided) {
          free(pvals); free(pmode); return lir_fail(b, "interp-enc-dyn");
        }
        if (vr.kind == RK_BOXED) {
          if (!cplan_boxed_display_plain(b->c, p)) {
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

static int lower_const_slot_read(LirBuild *b, int id, const char *detail_name) {
  HolderRef ch;
  if (holder_of_node_in(b->c, id, b->class_body_id, &ch) && ch.kind == HK_CONST && ch.lv &&
      !const_alias_reads_as_class(b->c, id) &&
      !const_read_raises(b->c, id) &&
      an_const_read_plain_or_flagged(b->c, id) &&
      ch.lv->type != TY_UNKNOWN && !ch.r.big) {
    int has_flag = const_has_flag(ch.lv);
    if (ch.lv->type == TY_NIL) {
      if (ch.lv->init_guarded || has_flag) return lir_fail_d(b, "syntax", detail_name);
      return lower_const_nil_as(b, repr_storage(b->c, TY_POLY), id);
    }
    int lit = ch.lv->const_lit - 1;
    if (lit >= 0 && !ch.r.handle && !ch.lv->init_guarded && !has_flag) {
      Repr lr = repr_of(b->c, lit);
      if (ch.r.kind == RK_SCALAR && lr.kind == RK_SCALAR && !lr.big && ch.r.as_ty == lr.as_ty) {
        int lv = lower_val(b, lit);
        if (b->failed || lir_terminated(b)) return -1;
        return lower_coerce(b, lv, lir_val_repr(ch.r), id);
      }
    }
    return lower_slot_read(b, id);
  }
  return lir_fail_d(b, "syntax", detail_name);
}

/* Match `x & a` / `x | a` / `x ^ a` where x is a nullable-Integer local/ivar
   evaluated in boolean condition position (NilClass#& -> false, NilClass#|/^ -> !!a).
   Returns the unwrapped CallNode id (with *prim_out set to BP_BAND/BOR/BXOR), or -1. */
static int lir_cond_nil_bitop_node(LirBuild *b, int id, BopPrim *prim_out) {
  const NodeTable *nt = b->nt;
  while (id >= 0 && nt_kind(nt, id) == NK_ParenthesesNode) {
    int pb = nt_ref(nt, id, "body"), pn = 0;
    const int *pv = pb >= 0 && nt_kind(nt, pb) == NK_StatementsNode ? nt_arr(nt, pb, "body", &pn) : NULL;
    id = pn == 1 ? pv[0] : -1;
  }
  if (id < 0 || nt_kind(nt, id) != NK_CallNode) return -1;
  if (nt_ref(nt, id, "block") >= 0 || nt_safe_nav(nt, id)) return -1;
  Repr r = repr_of(b->c, id);
  if (r.as_ty != TY_INT || r.kind == RK_BOXED) return -1;
  const char *nm = nt_str(nt, id, "name");
  int recv = nt_ref(nt, id, "receiver"), argc = 0;
  call_args(nt, id, &argc);
  if (!nm || recv < 0 || argc != 1) return -1;
  TyKind tk = TY_INT;
  const BuiltinOp *row = bop_find_arg(TY_INT, nm, 1, 0, lir_single_arg_kind, &tk);
  if (!row || (row->prim != BP_BAND && row->prim != BP_BOR && row->prim != BP_BXOR)) return -1;
  if (!nt_is_lvar_or_ivar_read_kind(nt_kind(nt, recv)) || repr_as_ty(b->c, recv) != TY_INT ||
      repr_opt_kind(b->c, recv) != TY_INT || !an_name_binder_free(b->c, nm))
    return -1;
  if (cplan_has_method_missing(b->c, id, comp_core_class(b->c, CORE_NILCLASS), 0) ||
      cplan_nil_lookup(b->c, id, nm).mi >= 0 || cplan_nil_builtin_altered(b->c, id, nm))
    return -1;
  if (prim_out) *prim_out = row->prim;
  return id;
}

static int lower_cond_val(LirBuild *b, int node) {
  while (node >= 0 && nt_kind(b->nt, node) == NK_ParenthesesNode) {
    int pb = nt_ref(b->nt, node, "body"), pn = 0;
    const int *pv = pb >= 0 && nt_kind(b->nt, pb) == NK_StatementsNode ? nt_arr(b->nt, pb, "body", &pn) : NULL;
    if (pn != 1) break;
    node = pv[0];
  }
  BopPrim prim = BP_NONE;
  int bo = lir_cond_nil_bitop_node(b, node, &prim);
  if (bo >= 0) {
    const char *nm = nt_str(b->nt, bo, "name");
    int recv_n = nt_ref(b->nt, bo, "receiver"), ac = 0;
    const int *av = call_args(b->nt, bo, &ac);
    int rv = lower_val(b, recv_n);
    if (b->failed || lir_terminated(b)) return -1;
    int is_nil = lower_is_nil(b, rv, bo);
    if (b->failed) return -1;

    int nil_bb = lir_add_block(b);
    int int_bb = lir_add_block(b);
    int merge_bb = lir_add_block(b);
    int merge_v = lir_block_add_param(b->fn, merge_bb, repr_storage(b->c, TY_BOOL));
    lir_set_branch(b, is_nil, nil_bb, int_bb, bo);

    int any_merge = 0;
    b->cur_bb = nil_bb;
    int nv;
    if (prim == BP_BAND) {
      lower_expr(b, av[0], 0);
      if (b->failed) return -1;
      if (!lir_terminated(b)) {
        nv = lir_new_val_ty(b, TY_BOOL);
        lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, nv, bo)->u.i = 0;
        lir_set_jmp1(b, merge_bb, nv, bo);
        any_merge = 1;
      }
    }
    else {
      nv = lower_cond_val(b, av[0]);
      if (b->failed) return -1;
      if (!lir_terminated(b)) {
        lir_set_jmp1(b, merge_bb, nv, bo);
        any_merge = 1;
      }
    }

    b->cur_bb = int_bb;
    lower_call_core(b, bo, rv, nm, av, ac, 0, 1);
    if (b->failed) return -1;
    if (!lir_terminated(b)) {
      int tv = lir_new_val_ty(b, TY_BOOL);
      lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, tv, bo)->u.i = 1;
      lir_set_jmp1(b, merge_bb, tv, bo);
      any_merge = 1;
    }

    b->cur_bb = merge_bb;
    if (!any_merge) lir_set_unreachable(b, bo);
    return merge_v;
  }

  NodeKind nk = nt_kind(b->nt, node);
  if (nk == NK_AndNode || nk == NK_OrNode) {
    int is_and = (nk == NK_AndNode);
    int lc = lower_cond_val(b, nt_ref(b->nt, node, "left"));
    if (b->failed || lir_terminated(b)) return -1;
    int rhs_bb = lir_add_block(b);
    int sc_bb = lir_add_block(b);
    int merge_bb = lir_add_block(b);
    int merge_v = lir_block_add_param(b->fn, merge_bb, repr_storage(b->c, TY_BOOL));
    if (is_and) lir_set_branch(b, lc, rhs_bb, sc_bb, node);
    else lir_set_branch(b, lc, sc_bb, rhs_bb, node);

    b->cur_bb = sc_bb;
    int sc_v = lir_new_val_ty(b, TY_BOOL);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, sc_v, node)->u.i = is_and ? 0 : 1;
    lir_set_jmp1(b, merge_bb, sc_v, node);

    b->cur_bb = rhs_bb;
    int rc = lower_cond_val(b, nt_ref(b->nt, node, "right"));
    if (b->failed) return -1;
    if (!lir_terminated(b)) lir_set_jmp1(b, merge_bb, rc, node);

    b->cur_bb = merge_bb;
    return merge_v;
  }

  int sv_cond = b->cond_node_id;
  b->cond_node_id = node;
  int pv = lower_expr(b, node, 1);
  b->cond_node_id = sv_cond;
  if (b->failed || lir_terminated(b)) return -1;
  if (pv < 0) return lir_fail(b, "cond-val");
  return lower_truthy(b, pv, node);
}

/* Branch directly to `true_bb` / `false_bb` without materializing intermediate
   boolean SSA values for short-circuit `&&` / `||` conditions. */
static void lower_cond_branch(LirBuild *b, int node, int true_bb, int false_bb) {
  while (node >= 0 && nt_kind(b->nt, node) == NK_ParenthesesNode) {
    int pb = nt_ref(b->nt, node, "body"), pn = 0;
    const int *pv = pb >= 0 && nt_kind(b->nt, pb) == NK_StatementsNode ? nt_arr(b->nt, pb, "body", &pn) : NULL;
    if (pn != 1) break;
    node = pv[0];
  }
  NodeKind nk = nt_kind(b->nt, node);
  if (nk == NK_AndNode || nk == NK_OrNode) {
    int rhs_bb = lir_add_block(b);
    if (nk == NK_AndNode) lower_cond_branch(b, nt_ref(b->nt, node, "left"), rhs_bb, false_bb);
    else lower_cond_branch(b, nt_ref(b->nt, node, "left"), true_bb, rhs_bb);
    if (b->failed) return;
    b->cur_bb = rhs_bb;
    lower_cond_branch(b, nt_ref(b->nt, node, "right"), true_bb, false_bb);
    return;
  }
  int cond = lower_cond_val(b, node);
  if (b->failed || lir_terminated(b)) return;
  if (cond < 0) { lir_fail(b, "cond-br"); return; }
  lir_set_branch(b, cond, true_bb, false_bb, node);
}

static int lower_multi_write_expr(LirBuild *b, int id, int want_val) {
  int nlefts = 0, nrights = 0;
  const int *lefts = nt_arr(b->nt, id, "lefts", &nlefts);
  nt_arr(b->nt, id, "rights", &nrights);
  int rest_n = nt_ref(b->nt, id, "rest");
  int rest_ok = (rest_n < 0 || nt_kind(b->nt, rest_n) == NK_ImplicitRestNode);
  if (nlefts <= 0 || nrights != 0 || !rest_ok)
    return lir_fail_d(b, "syntax", "MultiWriteNode");
  int val_n = nt_ref(b->nt, id, "value");
  if (val_n < 0) return lir_fail_d(b, "syntax", "MultiWriteNode");
  int is_lit_ary = (nt_kind(b->nt, val_n) == NK_ArrayNode && rest_n < 0);
  int nel = 0;
  const int *elems = is_lit_ary ? nt_arr(b->nt, val_n, "elements", &nel) : NULL;
  if (is_lit_ary) {
    if (nel != nlefts) is_lit_ary = 0;
    else {
      for (int i = 0; i < nlefts; i++) {
        if (nt_kind(b->nt, elems[i]) == NK_SplatNode) { is_lit_ary = 0; break; }
      }
    }
  }
  int has_call_tgt = 0;
  for (int i = 0; i < nlefts; i++) {
    NodeKind lk = nt_kind(b->nt, lefts[i]);
    if (lk == NK_CallTargetNode) {
      if (nt_safe_nav(b->nt, lefts[i])) return lir_fail_d(b, "syntax", "MultiWriteNode");
      has_call_tgt = 1;
    }
    else if (lk != NK_LocalVariableTargetNode && lk != NK_InstanceVariableTargetNode &&
             lk != NK_GlobalVariableTargetNode)
      return lir_fail_d(b, "syntax", "MultiWriteNode");
  }
  /* Evaluate CallTargetNode receivers left-to-right BEFORE the RHS (Ruby order). */
  int *ct_recvs = has_call_tgt ? sp_xmalloc(sizeof(int) * (size_t)nlefts) : NULL;
  if (has_call_tgt) {
    for (int i = 0; i < nlefts; i++) {
      ct_recvs[i] = -1;
      if (nt_kind(b->nt, lefts[i]) == NK_CallTargetNode) {
        int rn = nt_ref(b->nt, lefts[i], "receiver");
        if (rn < 0) { free(ct_recvs); return lir_fail_d(b, "syntax", "MultiWriteNode"); }
        ct_recvs[i] = lower_val(b, rn);
        if (b->failed || lir_terminated(b)) { free(ct_recvs); return -1; }
      }
    }
  }
  int *rvals = sp_xmalloc(sizeof(int) * (size_t)nlefts);
  int rhs_orig = -1;
  if (is_lit_ary) {
    for (int i = 0; i < nlefts; i++) {
      HolderRef hh;
      int v = (nt_kind(b->nt, lefts[i]) != NK_CallTargetNode && holder_of_node(b->c, lefts[i], &hh))
                ? lower_val_hint(b, elems[i], lir_val_repr(hh.r))
                : lower_val(b, elems[i]);
      if (b->failed || lir_terminated(b)) { free(ct_recvs); free(rvals); return -1; }
      rvals[i] = v;
    }
  }
  else {
    /* If to_ary is defined anywhere, non-literal MultiWriteNode may either
       dispatch implicit to_ary or rely on desugar_masgn's nil-fallback temp. */
    if (comp_name_answered_any_side(b->c, "to_ary")) {
      free(ct_recvs); free(rvals); return lir_fail_d(b, "syntax", "MultiWriteNode");
    }
    rhs_orig = lower_val(b, val_n);
    if (b->failed || lir_terminated(b)) { free(ct_recvs); free(rvals); return -1; }
    /* Check typed non-poly ivar targets: allow matching primitive array, strict
       RK_OPT int/float (sp_slot_oint_ck/sp_slot_ofloat_ck), and plain user-object
       pointers (sp_poly_unbox_cls). Decline other typed ivars conservatively. */
    TyKind rhs_ty = b->fn->vals[rhs_orig].repr.as_ty;
    for (int i = 0; i < nlefts; i++) {
      if (nt_kind(b->nt, lefts[i]) == NK_InstanceVariableTargetNode) {
        HolderRef ih;
        int ok_iv = 0;
        if (holder_of_node(b->c, lefts[i], &ih)) {
          int pinned = (ih.kind == HK_IVAR && ih.cid >= 0 && ih.cid < b->c->nclasses &&
                        ih.name && class_ivar_pinned(&b->c->classes[ih.cid], ih.name));
          if (ih.r.kind == RK_BOXED ||
              (ty_is_prim_array(rhs_ty) && ty_array_elem(rhs_ty) == ih.r.as_ty))
            ok_iv = 1;
          else if (ih.r.kind == RK_OPT && !pinned &&
                   (ih.r.as_ty == TY_INT || ih.r.as_ty == TY_FLOAT) && ih.name)
            ok_iv = 1;
          else if (ih.r.kind == RK_PTR && !pinned && ty_is_object(ih.r.as_ty) &&
                   lir_supported_repr(b->c, lir_val_repr(ih.r)))
            ok_iv = 1;
        }
        if (!ok_iv) {
          free(ct_recvs); free(rvals); return lir_fail_d(b, "syntax", "MultiWriteNode");
        }
      }
    }
    int rhs_box = lower_coerce(b, rhs_orig, repr_storage(b->c, TY_POLY), val_n);
    if (b->failed) { free(ct_recvs); free(rvals); return -1; }
    for (int i = 0; i < nlefts; i++) {
      int iv = lir_new_val_ty(b, TY_INT);
      lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, iv, lefts[i])->u.i = i;
      int ev = lir_new_val(b->fn, repr_storage(b->c, TY_POLY));
      LirInst *mg = lir_emit(b->fn, b->cur_bb, LIR_RT_CALL, ev, lefts[i]);
      mg->u.rt_op = LIR_RT_MASSIGN_GET;
      mg->a = rhs_box;
      mg->b = iv;
      rvals[i] = ev;
    }
  }
  for (int i = 0; i < nlefts; i++) {
    if (nt_kind(b->nt, lefts[i]) == NK_CallTargetNode) {
      int tid = lefts[i];
      int rv = ct_recvs[i];
      const char *tnm = nt_str(b->nt, tid, "name");
      int rcid = (b->fn->vals[rv].repr.kind == RK_PTR && ty_is_object(b->fn->vals[rv].repr.as_ty))
                   ? ty_object_class(b->fn->vals[rv].repr.as_ty) : -1;
      int tmi = (rcid >= 0) ? cplan_call_target_direct(b->c, tid, rcid, tnm) : -1;
      if (tmi >= 0 && lir_scope_callable_plain(b->c, tmi, 0, 0)) {
        Scope *tcal = &b->c->scopes[tmi];
        ScopeAbi tabi = repr_scope_abi(b->c, tmi);
        int rvis = SP_VIS_PUBLIC;
        if (!tabi.takes_self || tabi.self_kind != SA_SELF_PTR || tabi.has_synth_self ||
            tcal->nparams != 1 || cplan_root_closed(b->c, tid, &rvis) >= 0 ||
            param_strict(b->c, tmi, 0, NULL, NULL) ||
            cplan_nil_lookup(b->c, tid, tnm).mi >= 0) {
          free(ct_recvs); free(rvals); return lir_fail_d(b, "syntax", "MultiWriteNode");
        }
        LocalVar *plv = tcal->pnames[0] ? scope_local(tcal, tcal->pnames[0]) : NULL;
        Repr pr = plv ? lir_val_repr(repr_of_slot(b->c, plv)) : repr_storage(b->c, TY_POLY);
        if (!plv || !lir_supported_repr(b->c, pr)) {
          free(ct_recvs); free(rvals); return lir_fail_d(b, "syntax", "MultiWriteNode");
        }
        int av0 = lower_coerce(b, rvals[i], pr, tid);
        if (b->failed) { free(ct_recvs); free(rvals); return -1; }
        LirInst *ci = lir_emit(b->fn, b->cur_bb, LIR_CALL_DIRECT, -1, tid);
        ci->u.call.callee_id = lir_snapshot_callee(b, tmi, -1);
        ci->u.call.name = tnm;
        ci->a = rv;
        lir_inst_set_args(ci, &av0, 1);
      }
      else if (rcid >= 0) {
        CplanAttrAccess aa;
        if (!cplan_attr_access(b->c, tid, rcid, tnm, 1, 0, &aa) ||
            (aa.slot_ty == TY_STRING && !aa.slot_handle)) {
          free(ct_recvs); free(rvals); return lir_fail_d(b, "syntax", "MultiWriteNode");
        }
        Repr fr = aa.has_nilbit ? lir_opt_repr(b->c, aa.slot_ty)
                                : lir_val_repr(repr_storage(b->c, aa.slot_ty));
        if (!lir_supported_repr(b->c, fr)) {
          free(ct_recvs); free(rvals); return lir_fail_d(b, "syntax", "MultiWriteNode");
        }
        int fid = lir_snapshot_field(b, &aa, fr);
        if (fid < 0) { free(ct_recvs); free(rvals); return lir_fail_d(b, "syntax", "MultiWriteNode"); }
        int cv = lower_coerce(b, rvals[i], fr, tid);
        if (b->failed) { free(ct_recvs); free(rvals); return -1; }
        LirInst *fs = lir_emit(b->fn, b->cur_bb, LIR_OBJ_FIELD_SET, -1, tid);
        fs->a = rv;
        fs->b = cv;
        fs->u.field.field_id = fid;
        fs->u.field.nil_msg = tnm;
      }
      else {
        free(ct_recvs); free(rvals); return lir_fail_d(b, "syntax", "MultiWriteNode");
      }
    }
    else {
      int sv = rvals[i];
      if (!is_lit_ary && nt_kind(b->nt, lefts[i]) == NK_InstanceVariableTargetNode) {
        HolderRef ih;
        if (holder_of_node(b->c, lefts[i], &ih) && ih.r.kind == RK_OPT &&
            (ih.r.as_ty == TY_INT || ih.r.as_ty == TY_FLOAT) && ih.name) {
          Repr orr = lir_opt_repr(b->c, ih.r.as_ty);
          int uv = lir_new_val(b->fn, orr);
          LirInst *un = lir_emit(b->fn, b->cur_bb, LIR_UNBOX, uv, lefts[i]);
          un->a = sv;
          un->u.unbox.ty = ih.r.as_ty;
          un->u.unbox.slot_ck = 1;
          un->u.unbox.slot_name = ih.name;
          sv = uv;
        }
      }
      lower_slot_write(b, lefts[i], sv, -1);
      if (b->failed) { free(ct_recvs); free(rvals); return -1; }
    }
  }
  int ret_v = -1;
  if (want_val) {
    if (!is_lit_ary) {
      ret_v = rhs_orig;
    }
    else {
      Repr mr = repr_of(b->c, id);
      TyKind at = (mr.kind == RK_PTR && ty_is_array(mr.as_ty) && !ty_is_ptr_array(mr.as_ty))
                    ? mr.as_ty : TY_POLY_ARRAY;
      TyKind et = ty_array_elem(at);
      ret_v = lir_new_val_ty(b, at);
      b->fn->vals[ret_v].non_null = 1;
      LirInst *al = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_ALLOC, ret_v, id);
      al->u.alloc.ty = at;
      al->u.alloc.cap = nlefts;
      for (int i = 0; i < nlefts; i++) {
        int sv = lir_coerce_elem(b, rvals[i], et, elems[i]);
        if (b->failed) { free(ct_recvs); free(rvals); return -1; }
        lir_array_push(b, elems[i], ret_v, sv, NULL);
      }
    }
  }
  free(ct_recvs);
  free(rvals);
  return ret_v;
}

static int lower_while_until_expr(LirBuild *b, int id, int is_until, int want_val) {
  if (b->loop_depth >= LIR_MAX_LOOP_DEPTH) return lir_fail(b, "loop-depth");
  int pred_n = nt_ref(b->nt, id, "predicate");
  int body_n = nt_ref(b->nt, id, "statements");

  int wc_iv_node = -1, wc_bound_node = -1;
  if (!want_val && !poll_in_pure(b->c, body_n) && !loop_pass_grows(b->c, body_n) &&
      poll_while_counted_chunk_plan(b->c, id, &wc_iv_node, &wc_bound_node)) {
    int pre_chk_bb  = lir_add_block(b);
    int pre_cand_bb = lir_add_block(b);
    int pre_fit_bb  = lir_add_block(b);
    int outer_bb    = lir_add_block(b);
    int chunk_bb    = lir_add_block(b);
    int cand_bb     = lir_add_block(b);
    int use_cand_bb = lir_add_block(b);
    int lim_bb      = lir_add_block(b);
    int inner_bb    = lir_add_block(b);
    int done_bb     = lir_add_block(b);
    int body_bb     = lir_add_block(b);
    int exit_bb     = lir_add_block(b);
    int ce_v = lir_block_add_param(b->fn, inner_bb, repr_storage(b->c, TY_INT));
    int poll_next_v = lir_block_add_param(b->fn, inner_bb, repr_storage(b->c, TY_BOOL));

    /* Short-loop fast path (matches SP_CHUNK_FITS): when bound - i <= 1024,
       enter the inner loop directly without an eager atomic signal poll. */
    int piv = lower_slot_read(b, wc_iv_node);
    int plim = lower_slot_read(b, wc_bound_node);
    if (b->failed) return -1;
    int pmore = lir_new_val_ty(b, TY_BOOL);
    LirInst *pcmp0 = lir_emit(b->fn, b->cur_bb, LIR_BINOP, pmore, pred_n);
    pcmp0->u.binop = LBIN_LT; pcmp0->a = piv; pcmp0->b = plim;
    lir_set_branch(b, pmore, pre_chk_bb, exit_bb, id);

    b->cur_bb = pre_chk_bb;
    int pmax_s = lir_new_val_ty(b, TY_INT);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, pmax_s, id)->u.i = LLONG_MAX - 1024LL;
    int psafe = lir_new_val_ty(b, TY_BOOL);
    LirInst *pscmp = lir_emit(b->fn, b->cur_bb, LIR_BINOP, psafe, id);
    pscmp->u.binop = LBIN_LE; pscmp->a = piv; pscmp->b = pmax_s;
    lir_set_branch(b, psafe, pre_cand_bb, pre_fit_bb, id);

    b->cur_bb = pre_cand_bb;
    int pc1024 = lir_new_val_ty(b, TY_INT);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, pc1024, id)->u.i = 1024LL;
    int pcand = lir_new_val_ty(b, TY_INT);
    LirInst *pcadd = lir_emit(b->fn, b->cur_bb, LIR_BINOP, pcand, id);
    pcadd->u.binop = LBIN_ADD; pcadd->a = piv; pcadd->b = pc1024;
    int pclt = lir_new_val_ty(b, TY_BOOL);
    LirInst *pccmp = lir_emit(b->fn, b->cur_bb, LIR_BINOP, pclt, id);
    pccmp->u.binop = LBIN_LT; pccmp->a = pcand; pccmp->b = plim;
    lir_set_branch(b, pclt, outer_bb, pre_fit_bb, id);

    b->cur_bb = pre_fit_bb;
    int pfalse = lir_new_val_ty(b, TY_BOOL);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, pfalse, id)->u.i = 0;
    { int ea[2] = { plim, pfalse }; lir_set_jmp(b, inner_bb, ea, 2, id); }

    Repr no_next;
    memset(&no_next, 0, sizeof no_next);
    b->loops[b->loop_depth++] = (LirLoop){
      .header_bb = outer_bb,
      .redo_bb = body_bb,
      .exit_bb = exit_bb,
      .want_val = 0,
      .res_r = no_next,
      .next_want_val = 0,
      .next_r = no_next,
      .exc_depth = b->exc_depth,
      .rescue_depth = b->rescue_depth,
      .ensure_active = b->ensure_active
    };

    b->cur_bb = outer_bb;
    lir_emit_loop_poll_ex(b, body_n, 0, 1);
    int iv0 = lower_slot_read(b, wc_iv_node);
    int lim0 = lower_slot_read(b, wc_bound_node);
    if (b->failed) { b->loop_depth--; return -1; }
    int more = lir_new_val_ty(b, TY_BOOL);
    LirInst *cmp0 = lir_emit(b->fn, b->cur_bb, LIR_BINOP, more, pred_n);
    cmp0->u.binop = LBIN_LT; cmp0->a = iv0; cmp0->b = lim0;
    lir_set_branch(b, more, chunk_bb, exit_bb, id);

    b->cur_bb = chunk_bb;
    int max_s = lir_new_val_ty(b, TY_INT);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, max_s, id)->u.i = LLONG_MAX - 1024LL;
    int safe = lir_new_val_ty(b, TY_BOOL);
    LirInst *scmp = lir_emit(b->fn, b->cur_bb, LIR_BINOP, safe, id);
    scmp->u.binop = LBIN_LE; scmp->a = iv0; scmp->b = max_s;
    lir_set_branch(b, safe, cand_bb, lim_bb, id);

    b->cur_bb = cand_bb;
    int c1024 = lir_new_val_ty(b, TY_INT);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, c1024, id)->u.i = 1024LL;
    int cand = lir_new_val_ty(b, TY_INT);
    LirInst *cadd = lir_emit(b->fn, b->cur_bb, LIR_BINOP, cand, id);
    cadd->u.binop = LBIN_ADD; cadd->a = iv0; cadd->b = c1024;
    int clt = lir_new_val_ty(b, TY_BOOL);
    LirInst *ccmp = lir_emit(b->fn, b->cur_bb, LIR_BINOP, clt, id);
    ccmp->u.binop = LBIN_LT; ccmp->a = cand; ccmp->b = lim0;
    lir_set_branch(b, clt, use_cand_bb, lim_bb, id);

    b->cur_bb = use_cand_bb;
    int ctrue = lir_new_val_ty(b, TY_BOOL);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, ctrue, id)->u.i = 1;
    { int ea[2] = { cand, ctrue }; lir_set_jmp(b, inner_bb, ea, 2, id); }
    b->cur_bb = lim_bb;
    int cfalse = lir_new_val_ty(b, TY_BOOL);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, cfalse, id)->u.i = 0;
    { int ea[2] = { lim0, cfalse }; lir_set_jmp(b, inner_bb, ea, 2, id); }

    b->cur_bb = inner_bb;
    int cur_i = lower_slot_read(b, wc_iv_node);
    if (b->failed) { b->loop_depth--; return -1; }
    int icond = lir_new_val_ty(b, TY_BOOL);
    LirInst *icmp = lir_emit(b->fn, b->cur_bb, LIR_BINOP, icond, pred_n);
    icmp->u.binop = LBIN_LT; icmp->a = cur_i; icmp->b = ce_v;
    lir_set_branch(b, icond, body_bb, done_bb, id);

    b->cur_bb = done_bb;
    lir_set_branch(b, poll_next_v, outer_bb, exit_bb, id);

    b->cur_bb = body_bb;
    lower_stmts(b, body_n, 0);
    b->loop_depth--;
    if (b->failed) return -1;
    if (!lir_terminated(b)) {
      int ea[2] = { ce_v, poll_next_v };
      lir_set_jmp(b, inner_bb, ea, 2, id);
    }

    b->cur_bb = exit_bb;
    return -1;
  }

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
  int cond = lower_cond_val(b, pred_n);
  if (b->failed) { b->loop_depth--; return -1; }
  if (!lir_terminated(b)) {
    if (cond < 0) { b->loop_depth--; return lir_fail(b, "loop-pred"); }
    if (is_until) cond = lir_negate_bool(b, cond, pred_n);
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

static int lower_return_expr(LirBuild *b, int id) {
  if (b->in_default_expr) return lir_fail(b, "opt-default-cf");
  if (b->in_ensure_body) return lir_fail(b, "return-in-ensure");
  int args_n = nt_ref(b->nt, id, "arguments");
  int ac = 0;
  const int *av = args_n >= 0 ? nt_arr(b->nt, args_n, "arguments", &ac) : NULL;
  int rv = -1;
  if (b->fn->abi.ret_void) {
    for (int i = 0; i < ac; i++) {
      if (nt_kind(b->nt, av[i]) == NK_SplatNode) return lir_fail(b, "return-splat");
      lower_expr(b, av[i], 0);
      if (b->failed || lir_terminated(b)) return -1;
    }
  }
  else {
    Repr ret_r = lir_val_repr(b->fn->abi.ret);
    if (ac == 0) {
      rv = lower_const_nil_as(b, ret_r, id);
    }
    else if (ac == 1) {
      if (nt_kind(b->nt, av[0]) == NK_SplatNode) return lir_fail(b, "return-splat");
      rv = lower_val_hint(b, av[0], ret_r);
      if (b->failed || lir_terminated(b)) return -1;
      rv = lower_coerce(b, rv, ret_r, av[0]);
    }
    else {
      for (int i = 0; i < ac; i++) {
        if (nt_kind(b->nt, av[i]) == NK_SplatNode) return lir_fail(b, "return-splat");
      }
      TyKind at = (ret_r.kind == RK_PTR && ty_is_array(ret_r.as_ty) && !ty_is_ptr_array(ret_r.as_ty))
                    ? ret_r.as_ty : TY_POLY_ARRAY;
      TyKind et = ty_array_elem(at);
      int *vals = sp_xmalloc(sizeof(int) * (size_t)ac);
      for (int i = 0; i < ac; i++) {
        vals[i] = lower_val_hint(b, av[i], lir_val_repr(repr_storage(b->c, et)));
        if (b->failed || lir_terminated(b)) { free(vals); return -1; }
      }
      int av_arr = lir_new_val_ty(b, at);
      b->fn->vals[av_arr].non_null = 1;
      LirInst *al = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_ALLOC, av_arr, id);
      al->u.alloc.ty = at;
      al->u.alloc.cap = ac;
      for (int i = 0; i < ac; i++) {
        int sv = lir_coerce_elem(b, vals[i], et, av[i]);
        if (b->failed) { free(vals); return -1; }
        lir_array_push(b, av[i], av_arr, sv, NULL);
      }
      free(vals);
      rv = lower_coerce(b, av_arr, ret_r, id);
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

static int lir_c_lit_safe_str(const char *s) {
  if (!s || !s[0]) return 0;
  for (const char *p = s; *p; p++) {
    unsigned char ch = (unsigned char)*p;
    if (ch < 0x20 || ch >= 0x7f || ch == '"' || ch == '\\') return 0;
  }
  return 1;
}

/* Validate a ConstantReadNode / ConstantPathNode chain and collect any pure
   `sp_class_present_<cid>` guards (in parent-to-child order) without emitting. */
static int lir_check_const_chain(LirBuild *b, int recv_n,
                                 int *seg_nodes, int *seg_cids, int *nseg_out) {
  int n = 0;
  int cur = recv_n;
  while (cur >= 0) {
    NodeKind ck = nt_kind(b->nt, cur);
    if (ck != NK_ConstantReadNode && ck != NK_ConstantPathNode) return 0;
    if (const_read_raises(b->c, cur)) return 0;
    HolderRef rch;
    if (holder_of_node_in(b->c, cur, b->class_body_id, &rch) && rch.lv &&
        (rch.lv->init_guarded || const_has_flag(rch.lv)))
      return 0;
    ConstReadEffect ce = an_const_read_effect(b->c, cur);
    if (!an_const_effect_runs_nothing(ce)) {
      if (ce.class_presence <= 0 || ce.presence || ce.mixin_guard ||
          !an_class_presence_is_read(b->c, ce.class_presence - 1) || n >= 8)
        return 0;
      SP_NAME(nm_n);
      const char *nm = const_read_name_in(b->c, cur, b->class_body_id, &nm_n);
      if (!lir_c_lit_safe_str(nm)) return 0;
      seg_nodes[n] = cur;
      seg_cids[n] = ce.class_presence - 1;
      n++;
    }
    cur = (ck == NK_ConstantPathNode) ? nt_ref(b->nt, cur, "parent") : -1;
  }
  *nseg_out = n;
  return 1;
}

static void lir_emit_const_present_chks(LirBuild *b, const int *seg_nodes,
                                        const int *seg_cids, int nseg, int call_id) {
  for (int i = nseg - 1; i >= 0; i--) {
    SP_NAME(nm_n);
    const char *nm = const_read_name_in(b->c, seg_nodes[i], b->class_body_id, &nm_n);
    LirInst *chk = lir_emit(b->fn, b->cur_bb, LIR_CLASS_PRESENT_CHK, -1, call_id);
    chk->u.cls.id = seg_cids[i];
    chk->u.cls.name = lir_intern_owned_str(b->fn, nm, strlen(nm));
  }
}

static int lower_call_expr(LirBuild *b, int id, int want_val) {
  Repr call_iter_hint = b->iter_hint;
  memset(&b->iter_hint, 0, sizeof b->iter_hint);
  if (nt_int(b->nt, id, "upl_id", 0) > 0) return lir_fail(b, "warn-uplevel");
  const char *nm = nt_str(b->nt, id, "name");
  int recv_n = nt_ref(b->nt, id, "receiver");
  int args_n = nt_ref(b->nt, id, "arguments");
  int ac = 0;
  const int *av = args_n >= 0 ? nt_arr(b->nt, args_n, "arguments", &ac) : NULL;
  int safe_nav = nt_safe_nav(b->nt, id);

  if (recv_n >= 0 && nt_kind(b->nt, recv_n) == NK_ConstantReadNode && is_new_name(nm)) {
    if (safe_nav) return lir_fail(b, "safe-new");
    int seg_nodes[8], seg_cids[8], nseg = 0;
    if (!lir_check_const_chain(b, recv_n, seg_nodes, seg_cids, &nseg))
      return lir_fail(b, "new-const-guard");
    lir_emit_const_present_chks(b, seg_nodes, seg_cids, nseg, id);
    b->iter_hint = call_iter_hint;
    return lower_call_core(b, id, -1, nm, av, ac, want_val, 0);
  }

  if (recv_n >= 0 && !safe_nav) {
    /* Walk the full ConstantReadNode / ConstantPathNode chain to ensure no segment
       has side effects, init_guarded, or raises (collecting pure class_presence guards). */
    int seg_nodes[8], seg_cids[8], nseg = 0;
    if (lir_check_const_chain(b, recv_n, seg_nodes, seg_cids, &nseg)) {
      CallPlan ccm = cplan_user(b->c, id);
      if (ccm.dispatch == CP_DIRECT && ccm.mi >= 0 && ccm.mi < b->c->nscopes &&
          b->c->scopes[ccm.mi].is_cmethod) {
        lir_emit_const_present_chks(b, seg_nodes, seg_cids, nseg, id);
        return lower_call_core(b, id, -1, nm, av, ac, want_val, 0);
      }
      CplanMathCall mc;
      if (nseg == 0 && cplan_math_call(b->c, id, ac, &mc))
        return lower_call_core(b, id, -1, nm, av, ac, want_val, 0);
      if (nseg == 0 && cplan_fiber_yield(b->c, id, ac))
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

  if (recv_n >= 0 && !safe_nav && ac == 0 && nt_ref(b->nt, id, "block") < 0 &&
      !dedit_site_pending(b->c, id) && cplan_refuse(b->c, id).dispatch != CP_REFUSE) {
    const char *wn = cplan_call_name(b->nt, id);
    if (!wn) wn = nm;
    const BuiltinOp *nr = bop_find(BOP_ANY_RECV, wn, 0, 0);
    int ci_int = comp_core_class(b->c, CORE_INTEGER);
    int ci_false = comp_core_class(b->c, CORE_FALSECLASS);
    int ci_true = comp_core_class(b->c, CORE_TRUECLASS);
    int ci_nil = comp_core_class(b->c, CORE_NILCLASS);
    if (nr && nr->prim == BP_NOT && lir_cond_nil_bitop_node(b, recv_n, NULL) >= 0 &&
        an_name_binder_free(b->c, wn) &&
        cplan_user(b->c, id).dispatch == CP_NONE &&
        !cplan_has_method_missing(b->c, id, ci_nil, 0) &&
        cplan_nil_lookup(b->c, id, wn).mi < 0 && !cplan_nil_builtin_altered(b->c, id, wn) &&
        !(ci_int >= 0 && cplan_undefined(b->c, ci_int, 0, wn)) &&
        !(ci_false >= 0 && cplan_undefined(b->c, ci_false, 0, wn)) &&
        !(ci_true >= 0 && cplan_undefined(b->c, ci_true, 0, wn)) &&
        !(ci_nil >= 0 && cplan_undefined(b->c, ci_nil, 0, wn))) {
      int cv = lower_cond_val(b, recv_n);
      if (b->failed || lir_terminated(b)) return -1;
      return lir_negate_bool(b, cv, id);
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

int lower_expr(LirBuild *b, int id, int want_val) {
  if (b->failed || id < 0) return -1;
  if (repr_array_box_lift(b->c, id, repr_as_ty(b->c, id)))
    return lir_fail(b, "array-box-lift");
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
      TyKind argv_ty = TY_UNKNOWN;
      if (cplan_const_is_argv(b->c, id, b->class_body_id, &argv_ty)) {
        int d = lir_new_val_ty(b, argv_ty);
        b->fn->vals[d].non_null = 1;
        LirInst *av = lir_emit(b->fn, b->cur_bb, LIR_RT_CALL, d, id);
        av->u.rt_op = (argv_ty == TY_POLY_ARRAY) ? LIR_RT_ARGV_POLY : LIR_RT_ARGV_STR;
        return d;
      }
      int cid = 0;
      const char *cnm = NULL;
      if (cplan_const_class_val(b->c, id, b->class_body_id, &cid, &cnm)) {
        int d = lir_new_val_ty(b, TY_CLASS);
        LirInst *ci = lir_emit(b->fn, b->cur_bb, LIR_CONST_CLASS, d, id);
        ci->u.cls.id = cid;
        ci->u.cls.name = cnm ? lir_intern_owned_str(b->fn, cnm, strlen(cnm)) : NULL;
        return d;
      }
      return lower_const_slot_read(b, id, "ConstantReadNode");
    }
    case NK_ConstantPathNode: {
      double mv = 0.0;
      if (cplan_math_const(b->c, id, &mv)) {
        int d = lir_new_val_ty(b, TY_FLOAT);
        lir_emit(b->fn, b->cur_bb, LIR_CONST_FLOAT, d, id)->u.f = mv;
        return d;
      }
      int cid = 0;
      const char *cnm = NULL;
      if (cplan_const_class_val(b->c, id, b->class_body_id, &cid, &cnm)) {
        int d = lir_new_val_ty(b, TY_CLASS);
        LirInst *ci = lir_emit(b->fn, b->cur_bb, LIR_CONST_CLASS, d, id);
        ci->u.cls.id = cid;
        ci->u.cls.name = cnm ? lir_intern_owned_str(b->fn, cnm, strlen(cnm)) : NULL;
        return d;
      }
      if (cplan_const_path_plain_slot(b->c, id))
        return lower_const_slot_read(b, id, "ConstantPathNode");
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
      if (k == NK_LocalVariableWriteNode && b->fn->is_toplevel && elab_builder_class(b->c, id) >= 0)
        return lir_fail(b, "builder-write");
      if (k == NK_GlobalVariableWriteNode) {
        if (nt_int(b->nt, id, "body_extend_const_check", 0) > 0 ||
            nt_int(b->nt, id, "ver_cell_cls", 0) > 0)
          return lir_fail(b, "ver-cell-check");
        if (cplan_cell_write_dropped(b->c, id))
          return want_val ? lir_fail(b, "dropped-cell") : -1;
      }
      int vn = nt_ref(b->nt, id, "value");
      HolderRef hh;
      int v = holder_of_node(b->c, id, &hh) ? lower_val_hint(b, vn, lir_val_repr(hh.r)) : lower_val(b, vn);
      if (b->failed || lir_terminated(b)) return -1;
      return lower_slot_write(b, id, v, vn);
    }
    case NK_ConstantWriteNode: {
      if (!b->fn->is_toplevel) return lir_fail_d(b, "syntax", "ConstantWriteNode");
      if (cg_const_node_pruned(id))
        return want_val ? lower_const_nil_as(b, repr_storage(b->c, TY_POLY), id) : -1;
      Repr sr;
      int sid = lir_snapshot_const_write(b, id, &sr);
      if (sid < 0) return lir_fail(b, "const-write");
      int vn = nt_ref(b->nt, id, "value");
      if (vn < 0) return lir_fail(b, "const-write");
      int v = lower_val_hint(b, vn, sr);
      if (b->failed || lir_terminated(b)) return -1;
      if (oint_kind(sr.as_ty) && sr.kind == RK_SCALAR &&
          (b->fn->vals[v].repr.kind == RK_OPT || b->fn->vals[v].repr.as_ty == TY_NIL ||
           b->fn->vals[v].repr.kind == RK_BOXED))
        return lir_fail(b, "const-write-nil");
      int sv = lower_coerce(b, v, sr, vn);
      if (b->failed) return -1;
      LirInst *st = lir_emit(b->fn, b->cur_bb, LIR_STORE_SLOT, -1, id);
      st->u.slot_id = sid;
      st->a = sv;
      if (want_val && lir_is_array_widened(b->fn, v, sv))
        return sv;
      return want_val ? v : -1;
    }
    case NK_DefNode:
    case NK_AliasMethodNode:
    case NK_LoadNode: {
      if (!want_val && b->fn->is_toplevel &&
          cplan_toplevel_decl_noop(b->c, id, b->class_body_id))
        return -1;
      return lir_fail_d(b, "toplevel-decl", nt_type(b->nt, id));
    }
    case NK_ClassNode:
    case NK_ModuleNode: {
      if (want_val || !b->fn->is_toplevel)
        return lir_fail_d(b, "toplevel-decl", nt_type(b->nt, id));
      int ci = -1;
      if (!cplan_toplevel_class_header_noop(b->c, id, &ci))
        return lir_fail_d(b, "toplevel-decl", nt_type(b->nt, id));
      int cbody = nt_ref(b->nt, id, "body");
      if (cbody < 0) return -1;
      if (nt_kind(b->nt, cbody) != NK_StatementsNode)
        return lir_fail(b, "class-body-stmt");
      int cn = 0;
      const int *cstmts = nt_arr(b->nt, cbody, "body", &cn);
      int sv_cbi = b->class_body_id;
      b->class_body_id = ci;
      for (int i = 0; i < cn; i++) {
        int st = cstmts[i];
        NodeKind sk = nt_kind(b->nt, st);
        if (sk == NK_NONE || cplan_toplevel_decl_noop(b->c, st, ci)) continue;
        if (sk == NK_ClassNode || sk == NK_ModuleNode || sk == NK_ConstantWriteNode) {
          lower_expr(b, st, 0);
          if (b->failed || lir_terminated(b)) break;
          continue;
        }
        lir_fail_d(b, "class-body-stmt", nt_type(b->nt, st));
        break;
      }
      b->class_body_id = sv_cbi;
      return -1;
    }
    case NK_MultiWriteNode:
      return lower_multi_write_expr(b, id, want_val);
    case NK_LocalVariableOperatorWriteNode:
    case NK_InstanceVariableOperatorWriteNode:
    case NK_GlobalVariableOperatorWriteNode: {
      const char *op = nt_str(b->nt, id, "binary_operator");
      int cur = lower_slot_read(b, id);
      if (b->failed) return -1;
      int rhs = lower_val(b, nt_ref(b->nt, id, "value"));
      if (b->failed || lir_terminated(b)) return -1;
      int res = lower_opw_binop(b, id, cur, rhs, op, "opw-binop", "opw-override", "opw-nil");
      if (b->failed) return -1;
      return lower_slot_write(b, id, res, -1);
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
      int rhs_n = nt_ref(b->nt, id, "value");
      int rhs = lower_val_hint(b, rhs_n, sr);
      if (b->failed) return -1;
      if (!lir_terminated(b)) {
        int wr = lower_slot_write(b, id, rhs, rhs_n);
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

    case NK_RangeNode: {
      Repr rr = repr_of(b->c, id);
      if (rr.as_ty != TY_RANGE || rr.kind != RK_STRUCT) return lir_fail_d(b, "syntax", "RangeNode");
      int bn = nt_ref(b->nt, id, "left"), en = nt_ref(b->nt, id, "right");
      if (bn < 0 || en < 0) return lir_fail_d(b, "syntax", "RangeNode");
      int bv = lower_val(b, bn);
      if (b->failed || lir_terminated(b)) return -1;
      int ev = lower_val(b, en);
      if (b->failed || lir_terminated(b)) return -1;
      Repr br = b->fn->vals[bv].repr, er = b->fn->vals[ev].repr;
      if (br.kind != RK_SCALAR || br.as_ty != TY_INT || er.kind != RK_SCALAR || er.as_ty != TY_INT)
        return lir_fail_d(b, "syntax", "RangeNode");
      int d = lir_new_val(b->fn, lir_val_repr(repr_storage(b->c, TY_RANGE)));
      LirInst *rn = lir_emit(b->fn, b->cur_bb, LIR_RANGE_NEW, d, id);
      rn->a = bv;
      rn->b = ev;
      rn->u.i = nt_range_excl(b->nt, id) ? 1 : 0;
      return d;
    }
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

      int then_bb = lir_add_block(b);
      int else_bb = lir_add_block(b);
      int merge_bb = lir_add_block(b);
      Repr res_r;
      int merge_v = lir_merge_param(b, id, want_val, merge_bb, &res_r);
      if (b->failed) return -1;

      if (k == NK_UnlessNode) lower_cond_branch(b, pred_n, else_bb, then_bb);
      else lower_cond_branch(b, pred_n, then_bb, else_bb);
      if (b->failed) return -1;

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
    case NK_UntilNode:
      return lower_while_until_expr(b, id, k == NK_UntilNode, want_val);
    case NK_BreakNode: {
      if (b->in_default_expr) return lir_fail(b, "opt-default-cf");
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
      if (b->in_default_expr) return lir_fail(b, "opt-default-cf");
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
        if (lp->next_strict_int) {
          if (nv < 0) return lir_fail(b, "sum-elem-type");
          Repr nr = b->fn->vals[nv].repr;
          if (nr.as_ty != TY_INT || (nr.kind != RK_SCALAR && nr.kind != RK_OPT))
            return lir_fail(b, "sum-elem-type");
        }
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
      if (b->in_default_expr) return lir_fail(b, "opt-default-cf");
      if (b->loop_depth <= 0) return lir_fail(b, "redo-outer");
      const LirLoop *lp = &b->loops[b->loop_depth - 1];
      if (b->ensure_active != lp->ensure_active || b->exc_depth != lp->exc_depth ||
          b->rescue_depth != lp->rescue_depth)
        return lir_fail(b, "jump-across-exc");
      lir_set_jmp(b, lp->redo_bb, NULL, 0, id);
      return -1;
    }
    case NK_ReturnNode:
      return lower_return_expr(b, id);
    case NK_SuperNode:
    case NK_ForwardingSuperNode:
      return lower_super(b, id, want_val);
    case NK_YieldNode:
      return lower_yield_expr(b, id, want_val);
    case NK_CallNode:
      return lower_call_expr(b, id, want_val);
    default:
      return lir_fail_d(b, "syntax", nt_type(b->nt, id));
  }
}

LirFunc *lir_lower_method(Compiler *c, Scope *s, const char **reason_out) {
  if (reason_out) *reason_out = NULL;
  if (!c || !s || !s->name || s->def_node < 0 ||
      (s->body < 0 && (nt_kind(c->nt, s->def_node) != NK_DefNode ||
                       nt_ref(c->nt, s->def_node, "body") >= 0))) {
    if (reason_out) *reason_out = "no-body";
    return NULL;
  }

  ScopeAbi abi = repr_scope_abi(c, s->idx);
  const char *abi_refusal = NULL;
  if (s->yields) abi_refusal = "entry-yield";
  else if ((s->is_proc_form || s->is_lowered_yield) && !abi.has_blk_param) abi_refusal = "entry-yield";
  else if (s->env_host || s->has_env_child) abi_refusal = "entry-env";
  else if (s->fwd_target1 > 0) abi_refusal = "entry-fwd";
  else if (s->cs_synth || s->is_ext_entry || s->entry != ENTRY_NONE) abi_refusal = "entry-synth";
  else if (s->ret_rbs_cont || s->ret_rbs_seeded) abi_refusal = "entry-rbs";
  else if (scope_reads_callee(c, s->idx) || scope_creates_returning_proc(c, s->idx)) abi_refusal = "entry-callee";
  int blk_local_idx = -1;
  if (!abi_refusal && abi.has_blk_param) {
    LocalVar *blv = s->blk_param ? scope_local(s, s->blk_param) : NULL;
    if (!blv || blv->type != TY_PROC || blv->cell_shadow || !blv->is_param)
      abi_refusal = "entry-blk";
    else {
      blk_local_idx = (int)(blv - s->locals);
      if (blk_local_idx < 0 || blk_local_idx >= s->nlocals)
        abi_refusal = "entry-blk";
    }
  }
  if (abi_refusal) {
    if (reason_out) *reason_out = abi_refusal;
    return NULL;
  }
  for (int i = 0; i < s->nlocals; i++) {
    LocalVar *lv = &s->locals[i];
    if (!lir_cell_local_supported(c, s, lv) || lv->type == TY_BIGINT || repr_of_slot(c, lv).big ||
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
  fn->promote_mode = (unsigned char)(g_promote_mode ? 1 : 0);
  fn->has_prologue_roots = (abi.takes_self &&
                            abi.self_kind != SA_SELF_INT && abi.self_kind != SA_SELF_FLOAT &&
                            abi.self_kind != SA_SELF_SYM && abi.self_kind != SA_SELF_BOOL &&
                            abi.self_kind != SA_SELF_NIL && abi.self_kind != SA_SELF_VOBJ) ? 1 : 0;
  for (int i = 0; i < s->nlocals; i++) {
    char lbuf[256];
    if (s->locals[i].is_cell && i != blk_local_idx)
      snprintf(lbuf, sizeof lbuf, "(*_cell_%s)", rename_local(s->locals[i].name));
    else
      snprintf(lbuf, sizeof lbuf, "lv_%s", rename_local(s->locals[i].name));
    lir_set_local_cname(fn, i, lbuf);
    Repr slr = repr_of_slot(c, &s->locals[i]);
    if (!fn->has_prologue_roots &&
        (s->locals[i].is_cell || lir_gc_kind_for(slr) != LIR_GC_NONE || (needs_root(slr.as_ty) && !comp_ty_value_obj(c, slr.as_ty))))
      fn->has_prologue_roots = 1;
  }
  LirBuild b;
  memset(&b, 0, sizeof b);
  b.c = c;
  b.nt = c->nt;
  b.scope = s;
  b.fn = fn;
  b.override_self_val = -1;
  b.class_body_id = -1;
  b.cond_node_id = -1;
  b.blk_slot_id = -1;
  b.cur_unwind_bb = -1;
  b.cur_bb = lir_new_block(fn);
  if (blk_local_idx >= 0) {
    LirSlotDesc bdesc;
    memset(&bdesc, 0, sizeof bdesc);
    bdesc.kind = HK_LOCAL;
    bdesc.cid = -1;
    bdesc.idx = blk_local_idx;
    bdesc.ivar_nilbit_idx = -1;
    bdesc.ty = TY_PROC;
    bdesc.repr = lir_val_repr(repr_of_slot(c, &s->locals[blk_local_idx]));
    bdesc.c_name = fn->local_c_names[blk_local_idx];
    bdesc.debug_name = s->locals[blk_local_idx].name;
    b.blk_slot_id = lir_add_slot(fn, &bdesc);
  }

  int res = -1;
  if (s->body < 0) {
    if (!abi.ret_void)
      res = lower_const_nil_as(&b, abi.ret, s->def_node);
  }
  else {
    res = abi.ret_void ? lower_stmts(&b, s->body, 0) : lower_stmts_hint(&b, s->body, 1, abi.ret);
  }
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
      res = lower_coerce(&b, res, abi.ret, s->body >= 0 ? s->body : s->def_node);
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
        in->u.str.fzl_name = fzl_reference(fid);
      }
    }
  }
  return fn;
}

LirFunc *lir_lower_toplevel(Compiler *c, Scope *s, int body_id, const char **reason_out) {
  if (reason_out) *reason_out = NULL;
  if (!c || !s || body_id < 0) {
    if (reason_out) *reason_out = "no-body";
    return NULL;
  }
  if (s->env_host || s->has_env_child) {
    if (reason_out) *reason_out = "toplevel-env";
    return NULL;
  }
  if (nt_kind(c->nt, body_id) == NK_StatementsNode) {
    int tn = 0;
    const int *tbody = nt_arr(c->nt, body_id, "body", &tn);
    if (tn > 500) {
      if (reason_out) *reason_out = "toplevel-large";
      return NULL;
    }
    for (int k = 0; k < tn; k++) {
      NodeKind sk = nt_kind(c->nt, tbody[k]);
      if (sk == NK_PreExecutionNode || sk == NK_PostExecutionNode) {
        if (reason_out) *reason_out = "toplevel-begin-end";
        return NULL;
      }
    }
  }
  for (int i = 0; i < s->nlocals; i++) {
    LocalVar *lv = &s->locals[i];
    if (!lir_cell_local_supported(c, s, lv) || lv->rbs_box || lv->type == TY_BIGINT || repr_of_slot(c, lv).big ||
        !lv->name || strlen(lv->name) >= LIR_MAX_C_NAME_LEN) {
      if (reason_out) *reason_out = "local-slot";
      return NULL;
    }
  }

  ScopeAbi abi;
  memset(&abi, 0, sizeof abi);
  abi.ret_void = 1;
  abi.self_kind = SA_SELF_NONE;

  LirFunc *fn = lir_func_new(s, abi, s->nlocals);
  fn->is_toplevel = 1;
  fn->promote_mode = (unsigned char)(g_promote_mode ? 1 : 0);
  fn->has_prologue_roots = 1;
  for (int i = 0; i < s->nlocals; i++) {
    char lbuf[256];
    if (s->locals[i].is_cell)
      snprintf(lbuf, sizeof lbuf, "(*_cell_%s)", rename_local(s->locals[i].name));
    else
      snprintf(lbuf, sizeof lbuf, "lv_%s", rename_local(s->locals[i].name));
    lir_set_local_cname(fn, i, lbuf);
  }

  LirBuild b;
  memset(&b, 0, sizeof b);
  b.c = c;
  b.nt = c->nt;
  b.scope = s;
  b.fn = fn;
  b.override_self_val = -1;
  b.class_body_id = -1;
  b.cond_node_id = -1;
  b.blk_slot_id = -1;
  b.cur_unwind_bb = -1;
  b.cur_bb = lir_new_block(fn);

  lower_stmts(&b, body_id, 0);
  if (b.failed) {
    if (reason_out) *reason_out = b.reason ? b.reason : "unsupported";
    if (g_lir_trace && b.detail[0] && getenv("LIR_DETAIL"))
      fprintf(stderr, "lir-detail reason=%s detail=%s\n", b.reason ? b.reason : "?", b.detail);
    lir_func_free(fn);
    return NULL;
  }
  if (!lir_terminated(&b)) {
    lir_set_ret(&b, -1, -1);
  }

  const char *verr = lir_verify_structure(fn);
  if (!verr) {
    lir_simplify_cfg(fn);
    verr = lir_verify(fn);
  }
  if (verr) {
    fprintf(stderr, "spinel: LIR verification failed in _sp_main_body: %s\n", verr);
    Buf dmp; memset(&dmp, 0, sizeof dmp);
    lir_dump_func(c, fn, &dmp);
    if (dmp.p) { fputs(dmp.p, stderr); free(dmp.p); }
    lir_func_free(fn);
    exit(1);
  }

  for (int bi = 0; bi < fn->nblocks; bi++) {
    LirBlock *bb = &fn->blocks[bi];
    for (int ii = 0; ii < bb->ninsts; ii++) {
      LirInst *in = &bb->insts[ii];
      if (in->op == LIR_CONST_STR && in->u.str.frozen) {
        int fid = fzl_intern_raw(in->u.str.bytes ? in->u.str.bytes : "",
                                 in->u.str.bytes ? (size_t)in->u.str.len : 0);
        in->u.str.fzl_name = fzl_reference(fid);
      }
    }
  }
  return fn;
}
