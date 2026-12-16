/* lir.c -- Strict-SSA typed CFG LIR construction, Cooper-Harvey-Kennedy
   dominators, strict role/Repr/slot/signature verifier, managed-only
   backward-liveness GC rooting, and textual dumper.
   See docs/internals/lir-design.md. */
#include "codegen_internal.h"
#include "lir.h"
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int g_opt_lir = 0;
int g_dump_lir = 0;
int g_lir_trace = 0;
int g_check_lir_verify = 0;

LirFunc *lir_func_new(Scope *s, ScopeAbi abi) {
  LirFunc *fn = sp_xcalloc(1, sizeof *fn);
  fn->scope = s;
  fn->abi = abi;
  return fn;
}

static void lir_edge_free(LirEdge *e) {
  free(e->args);
  e->args = NULL;
  e->nargs = 0;
  e->target = -1;
}

void lir_func_free(LirFunc *fn) {
  if (!fn) return;
  for (int i = 0; i < fn->nblocks; i++) {
    LirBlock *bb = &fn->blocks[i];
    free(bb->params);
    for (int j = 0; j < bb->ninsts; j++) free(bb->insts[j].args);
    free(bb->insts);
    lir_edge_free(&bb->term.edge);
    lir_edge_free(&bb->term.else_edge);
    for (int k = 0; k < bb->term.ncases; k++) lir_edge_free(&bb->term.cases[k].edge);
    free(bb->term.cases);
  }
  free(fn->blocks);
  free(fn->vals);
  free(fn);
}

int lir_new_block(LirFunc *fn) {
  SP_VEC_ENSURE(fn->blocks, fn->cap_blocks, fn->nblocks + 1, 8);
  int id = fn->nblocks++;
  LirBlock *bb = &fn->blocks[id];
  memset(bb, 0, sizeof *bb);
  bb->id = id;
  bb->unwind_bb = -1;
  bb->term.kind = LIR_TERM_NONE;
  bb->term.cond = -1;
  bb->term.edge.target = -1;
  bb->term.else_edge.target = -1;
  bb->term.ret_val = -1;
  bb->term.node = -1;
  return id;
}

static LirGcKind lir_gc_kind_for(Compiler *c, Repr r) {
  if (r.kind == RK_BOXED || r.as_ty == TY_POLY) return LIR_GC_RBVAL;
  if (r.kind == RK_OPT || r.kind == RK_SCALAR || r.kind == RK_NONE) return LIR_GC_NONE;
  if (r.as_ty == TY_STRING) return LIR_GC_PTR;
  if (r.as_ty == TY_STR_RANGE) return LIR_GC_SRANGE;
  if (c && comp_ty_value_obj(c, r.as_ty)) return ty_gc_holds_refs(c, r.as_ty) ? LIR_GC_VOBJ : LIR_GC_NONE;
  if (needs_root(r.as_ty)) return LIR_GC_PTR;
  return LIR_GC_NONE;
}

int lir_new_val(Compiler *c, LirFunc *fn, Repr repr) {
  SP_VEC_ENSURE(fn->vals, fn->cap_vals, fn->nvals + 1, 16);
  int id = fn->nvals++;
  LirVal *v = &fn->vals[id];
  memset(v, 0, sizeof *v);
  v->id = id;
  v->repr = repr;
  v->gc_kind = (unsigned char)lir_gc_kind_for(c, repr);
  v->alias_slot = -1;
  return id;
}

int lir_block_add_param(Compiler *c, LirFunc *fn, int bb_id, Repr repr) {
  int vid = lir_new_val(c, fn, repr);
  LirBlock *bb = &fn->blocks[bb_id];
  SP_VEC_ENSURE(bb->params, bb->cap_params, bb->nparams + 1, 4);
  bb->params[bb->nparams++] = vid;
  return vid;
}

LirInst *lir_emit(LirFunc *fn, int bb_id, LirOp op, int dst, int node) {
  LirBlock *bb = &fn->blocks[bb_id];
  SP_VEC_ENSURE(bb->insts, bb->cap_insts, bb->ninsts + 1, 16);
  LirInst *in = &bb->insts[bb->ninsts++];
  memset(in, 0, sizeof *in);
  in->op = op;
  in->dst = dst;
  in->a = -1;
  in->b = -1;
  in->c_op = -1;
  in->node = node;
  if (op == LIR_LOAD_SLOT || op == LIR_STORE_SLOT) {
    in->u.slot.cid = -1;
    in->u.slot.idx = -1;
  }
  return in;
}

void lir_inst_set_args(LirInst *in, const int *args, int nargs) {
  free(in->args);
  in->args = NULL;
  in->nargs = 0;
  if (nargs <= 0) return;
  in->args = sp_xmalloc(sizeof *in->args * (size_t)nargs);
  memcpy(in->args, args, sizeof *in->args * (size_t)nargs);
  in->nargs = nargs;
}

void lir_edge_set(LirEdge *e, int target, const int *args, int nargs) {
  lir_edge_free(e);
  e->target = target;
  if (nargs <= 0) return;
  e->args = sp_xmalloc(sizeof *e->args * (size_t)nargs);
  memcpy(e->args, args, sizeof *e->args * (size_t)nargs);
  e->nargs = nargs;
}

void lir_term_add_case(LirTerm *t, long long key, int target, const int *args, int nargs) {
  t->cases = sp_xrealloc(t->cases, sizeof *t->cases * (size_t)(t->ncases + 1));
  LirSwitchCase *sc = &t->cases[t->ncases++];
  memset(sc, 0, sizeof *sc);
  sc->key = key;
  lir_edge_set(&sc->edge, target, args, nargs);
}

/* Structural safepoint predicate: can executing `in` allocate or invoke code
   that may trigger GC? Builtin ops read their Layer 1 BuiltinOp.eff_flags
   directly instead of guessing from templates or duplicating a table. */
int lir_inst_may_gc(const LirFunc *fn, const LirInst *in) {
  switch (in->op) {
    case LIR_CONST_INT:
    case LIR_CONST_FLOAT:
    case LIR_CONST_BOOL:
    case LIR_CONST_NIL:
    case LIR_CONST_SYM:
    case LIR_LOAD_SELF:
    case LIR_LOAD_SLOT:
    case LIR_INT_TO_FLOAT:
    case LIR_OPT_WRAP:
    case LIR_IS_NIL:
    case LIR_TRUTHY:
    case LIR_BINOP:
    case LIR_UNOP:
      return 0;
    case LIR_STORE_SLOT:
      return in->u.slot.kind == HK_IVAR ? 1 : 0;
    case LIR_OPT_UNWRAP:
    case LIR_ARRAY_GET:
      return 0;
    case LIR_BOX: {
      if (in->a < 0 || in->a >= fn->nvals) return 1;
      const Repr sr = fn->vals[in->a].repr;
      if (sr.kind == RK_SCALAR || sr.kind == RK_OPT || sr.kind == RK_BOXED || sr.kind == RK_PTR)
        return 0;
      return 1;
    }
    case LIR_CALL_OP:
      return (in->u.bop.row && (in->u.bop.row->eff_flags & BOP_EFF_NO_GC)) ? 0 : 1;
    case LIR_CONST_STR:
      return in->u.str.frozen ? 0 : 1;
    case LIR_UNBOX:
    case LIR_ARRAY_ALLOC:
    case LIR_ARRAY_SET:
    case LIR_ARRAY_PUSH:
    case LIR_HASH_ALLOC:
    case LIR_HASH_GET:
    case LIR_HASH_SET:
    case LIR_CALL_DIRECT:
    case LIR_OBJ_NEW:
    case LIR_LOOP_POLL:
      return 1;
  }
  return 1;
}

/* ---- CFG Simplification (Jump Threading & Dead Block Compaction) ---- */

static void lir_free_block_contents(LirBlock *bb) {
  free(bb->params);
  for (int j = 0; j < bb->ninsts; j++) free(bb->insts[j].args);
  free(bb->insts);
  lir_edge_free(&bb->term.edge);
  lir_edge_free(&bb->term.else_edge);
  for (int k = 0; k < bb->term.ncases; k++) lir_edge_free(&bb->term.cases[k].edge);
  free(bb->term.cases);
}

static inline int lir_remap_bb(const int *remap, int nb, int id) {
  return (id >= 0 && id < nb) ? remap[id] : id;
}

static void lir_thread_edge(const LirFunc *fn, int src_unwind, LirEdge *e) {
  if (e->nargs != 0) return;
  int cur = e->target;
  int steps = 0;
  while (cur > 0 && cur < fn->nblocks && steps < fn->nblocks) {
    const LirBlock *tb = &fn->blocks[cur];
    if (tb->ninsts != 0 || tb->nparams != 0 || tb->term.kind != LIR_TERM_JMP ||
        tb->unwind_bb != src_unwind || tb->term.edge.target == cur)
      break;
    const LirEdge *next = &tb->term.edge;
    if (next->target <= 0 || next->target >= fn->nblocks) break;
    if (next->nargs > 0) {
      lir_edge_set(e, next->target, next->args, next->nargs);
      return;
    }
    cur = next->target;
    steps++;
  }
  e->target = cur;
}

void lir_simplify_cfg(LirFunc *fn) {
  if (!fn || fn->nblocks <= 1) return;
  int nb = fn->nblocks;

  for (int bi = 0; bi < nb; bi++) {
    LirBlock *bb = &fn->blocks[bi];
    LirTerm *t = &bb->term;
    if (t->kind == LIR_TERM_JMP) {
      lir_thread_edge(fn, bb->unwind_bb, &t->edge);
    }
    else if (t->kind == LIR_TERM_BRANCH) {
      lir_thread_edge(fn, bb->unwind_bb, &t->edge);
      lir_thread_edge(fn, bb->unwind_bb, &t->else_edge);
    }
    else if (t->kind == LIR_TERM_SWITCH) {
      lir_thread_edge(fn, bb->unwind_bb, &t->edge);
      for (int k = 0; k < t->ncases; k++)
        lir_thread_edge(fn, bb->unwind_bb, &t->cases[k].edge);
    }
  }

  /* Fold return-only join blocks: `jmp bb_ret(v)` where `bb_ret(p): ret p`
     becomes `ret v` directly, avoiding pointless phi temps and extra CFG hops. */
  for (int bi = 0; bi < nb; bi++) {
    LirBlock *bb = &fn->blocks[bi];
    LirTerm *t = &bb->term;
    if (t->kind != LIR_TERM_JMP) continue;
    int d = t->edge.target;
    if (d <= 0 || d >= nb) continue;
    const LirBlock *tb = &fn->blocks[d];
    if (tb->ninsts != 0 || tb->unwind_bb != bb->unwind_bb) continue;
    if (tb->term.kind == LIR_TERM_RET && tb->nparams == 1 && t->edge.nargs == 1 &&
        tb->term.ret_val == tb->params[0]) {
      int rv = t->edge.args[0];
      lir_edge_free(&t->edge);
      t->kind = LIR_TERM_RET;
      t->ret_val = rv;
    }
    else if (tb->term.kind == LIR_TERM_RET_VOID && tb->nparams == 0 && t->edge.nargs == 0) {
      lir_edge_free(&t->edge);
      t->kind = LIR_TERM_RET_VOID;
      t->ret_val = -1;
    }
  }

  unsigned char *reach = sp_xcalloc((size_t)nb, 1);
  int *work = sp_xmalloc(sizeof(int) * (size_t)nb);
  int wh = 0, wt = 0;
  reach[0] = 1;
  work[wt++] = 0;
  while (wh < wt) {
    int bi = work[wh++];
    const LirBlock *bb = &fn->blocks[bi];
    const LirTerm *t = &bb->term;
    if (bb->unwind_bb >= 0 && bb->unwind_bb < nb && !reach[bb->unwind_bb]) {
      reach[bb->unwind_bb] = 1;
      work[wt++] = bb->unwind_bb;
    }
    if (t->kind == LIR_TERM_JMP) {
      int d = t->edge.target;
      if (d >= 0 && d < nb && !reach[d]) { reach[d] = 1; work[wt++] = d; }
    }
    else if (t->kind == LIR_TERM_BRANCH) {
      int d1 = t->edge.target, d2 = t->else_edge.target;
      if (d1 >= 0 && d1 < nb && !reach[d1]) { reach[d1] = 1; work[wt++] = d1; }
      if (d2 >= 0 && d2 < nb && !reach[d2]) { reach[d2] = 1; work[wt++] = d2; }
    }
    else if (t->kind == LIR_TERM_SWITCH) {
      int dd = t->edge.target;
      if (dd >= 0 && dd < nb && !reach[dd]) { reach[dd] = 1; work[wt++] = dd; }
      for (int k = 0; k < t->ncases; k++) {
        int dc = t->cases[k].edge.target;
        if (dc >= 0 && dc < nb && !reach[dc]) { reach[dc] = 1; work[wt++] = dc; }
      }
    }
  }

  int *remap = sp_xmalloc(sizeof(int) * (size_t)nb);
  int new_nb = 0;
  for (int bi = 0; bi < nb; bi++) remap[bi] = reach[bi] ? new_nb++ : -1;

  if (new_nb < nb) {
    for (int bi = 0; bi < nb; bi++) {
      if (!reach[bi]) {
        lir_free_block_contents(&fn->blocks[bi]);
        continue;
      }
      int ni = remap[bi];
      if (ni != bi) fn->blocks[ni] = fn->blocks[bi];
      LirBlock *bb = &fn->blocks[ni];
      bb->id = ni;
      if (bb->unwind_bb >= 0) bb->unwind_bb = lir_remap_bb(remap, nb, bb->unwind_bb);
      LirTerm *t = &bb->term;
      if (t->kind == LIR_TERM_JMP) t->edge.target = lir_remap_bb(remap, nb, t->edge.target);
      else if (t->kind == LIR_TERM_BRANCH) {
        t->edge.target = lir_remap_bb(remap, nb, t->edge.target);
        t->else_edge.target = lir_remap_bb(remap, nb, t->else_edge.target);
      }
      else if (t->kind == LIR_TERM_SWITCH) {
        t->edge.target = lir_remap_bb(remap, nb, t->edge.target);
        for (int k = 0; k < t->ncases; k++)
          t->cases[k].edge.target = lir_remap_bb(remap, nb, t->cases[k].edge.target);
      }
    }
    fn->nblocks = new_nb;
  }

  free(remap);
  free(work);
  free(reach);
}

/* ---- Cooper-Harvey-Kennedy Dominators + Strict Role/Repr/Slot Verifier ---- */

static int lir_repr_compat(Repr a, Repr b) {
  if (a.kind != b.kind) return 0;
  if (a.kind == RK_BOXED) return 1;
  return a.as_ty == b.as_ty;
}

static int lir_chk_intersect(int b1, int b2, const int *idom, const int *rpo_num) {
  while (b1 != b2) {
    while (rpo_num[b1] > rpo_num[b2]) b1 = idom[b1];
    while (rpo_num[b2] > rpo_num[b1]) b2 = idom[b2];
  }
  return b1;
}

static int lir_dominates(int dom_bb, int use_bb, const int *idom) {
  if (dom_bb == use_bb) return 1;
  int cur = use_bb;
  while (cur != 0 && cur >= 0) {
    cur = idom[cur];
    if (cur == dom_bb) return 1;
  }
  return dom_bb == 0;
}

static int lir_use_dominates(const LirFunc *fn, int vid, int use_bb, int use_pos,
                             const int *def_bb, const int *def_pos, const int *idom) {
  if (vid < 0 || vid >= fn->nvals) return 0;
  int dbb = def_bb[vid];
  if (dbb < 0) return 0;
  if (dbb == use_bb) return def_pos[vid] < use_pos;
  return lir_dominates(dbb, use_bb, idom);
}

static const char *lir_verify_edge(const LirFunc *fn, int src_bb, const LirEdge *e,
                                   const int *def_bb, const int *def_pos, const int *idom) {
  if (e->target <= 0 || e->target >= fn->nblocks) return "edge target out of range";
  const LirBlock *tb = &fn->blocks[e->target];
  if (e->nargs != tb->nparams) return "edge argument count mismatch";
  for (int i = 0; i < e->nargs; i++) {
    int av = e->args[i], pv = tb->params[i];
    if (!lir_use_dominates(fn, av, src_bb, INT_MAX, def_bb, def_pos, idom))
      return "edge argument does not dominate edge";
    if (!lir_repr_compat(fn->vals[av].repr, fn->vals[pv].repr))
      return "edge argument Repr mismatch";
  }
  return NULL;
}

static int lir_is_supported_array_ty(TyKind t) {
  return t == TY_INT_ARRAY || t == TY_FLOAT_ARRAY || t == TY_STR_ARRAY || t == TY_POLY_ARRAY;
}

static int lir_is_supported_hash_ty(TyKind t) {
  return t == TY_STR_INT_HASH || t == TY_STR_STR_HASH || t == TY_INT_INT_HASH ||
         t == TY_INT_STR_HASH || t == TY_STR_POLY_HASH || t == TY_POLY_POLY_HASH;
}

static TyKind lir_array_elem_ty(TyKind at) {
  if (at == TY_INT_ARRAY) return TY_INT;
  if (at == TY_FLOAT_ARRAY) return TY_FLOAT;
  if (at == TY_STR_ARRAY) return TY_STRING;
  return TY_POLY;
}

static int lir_elem_repr_ok(Repr r, TyKind et, int allow_opt) {
  if (et == TY_POLY) return r.kind == RK_BOXED;
  if (et == TY_INT || et == TY_FLOAT) {
    if (allow_opt && r.kind == RK_OPT && r.as_ty == et) return 1;
    return r.kind == RK_SCALAR && r.as_ty == et;
  }
  if (et == TY_STRING) return r.kind == RK_PTR && r.as_ty == TY_STRING && r.handle;
  return r.as_ty == et;
}

static int lir_hash_key_repr_ok(Repr r, TyKind kt) {
  if (kt == TY_INT) return r.as_ty == TY_INT && r.kind == RK_SCALAR;
  if (kt == TY_STRING) return r.as_ty == TY_STRING && r.kind == RK_PTR;
  if (kt == TY_POLY) return r.kind == RK_BOXED;
  return 0;
}

static const char *lir_verify_slot(const Compiler *c, const LirFunc *fn, const LirSlot *sl, Repr val_r) {
  if (sl->idx < 0) return "negative slot index";
  Repr actual_r = {0};
  int have_actual = 0;
  switch ((HolderKind)sl->kind) {
    case HK_LOCAL:
      if (!fn->scope || sl->idx >= fn->scope->nlocals) return "local slot index out of range";
      if (c) { actual_r = repr_of_slot(c, &fn->scope->locals[sl->idx]); have_actual = 1; }
      break;
    case HK_IVAR: {
      if (!c || sl->cid < 0 || sl->cid >= c->nclasses || sl->idx >= c->classes[sl->cid].nivars)
        return "ivar slot out of range";
      HolderRef h;
      if (holder_ivar_named(c, sl->cid, c->classes[sl->cid].ivars[sl->idx], IVS_INST, &h)) {
        actual_r = h.r;
        have_actual = 1;
      }
      break;
    }
    case HK_GVAR: {
      if (!c || sl->idx >= c->ngvars) return "gvar slot index out of range";
      HolderRef h;
      if (holder_gvar(c, c->gvars[sl->idx].name, &h)) {
        actual_r = h.r;
        have_actual = 1;
      }
      break;
    }
    default:
      return "unsupported slot kind";
  }
  if (have_actual) {
    if (actual_r.as_ty == TY_NIL) actual_r.kind = RK_BOXED;
    if (!lir_repr_compat(val_r, actual_r)) return "slot Repr disagrees with Layer 1 holder";
    if ((actual_r.kind == RK_OPT) != (sl->is_opt != 0)) return "slot is_opt disagrees with Layer 1 holder";
  }
  if (sl->is_opt) {
    if (val_r.kind != RK_OPT || val_r.as_ty != sl->ty) return "opt slot Repr mismatch";
  }
  else {
    if (val_r.kind == RK_OPT) return "non-opt slot given RK_OPT value";
    if (sl->ty == TY_POLY) {
      if (val_r.kind != RK_BOXED) return "poly slot requires RK_BOXED value";
    }
    else if (val_r.as_ty != sl->ty) {
      return "slot type mismatch";
    }
  }
  return NULL;
}

static const char *lir_verify_inst(const Compiler *c, const LirFunc *fn, const LirInst *in) {
  const LirVal *dv = (in->dst >= 0 && in->dst < fn->nvals) ? &fn->vals[in->dst] : NULL;
  const LirVal *av = (in->a >= 0 && in->a < fn->nvals) ? &fn->vals[in->a] : NULL;
  const LirVal *bv = (in->b >= 0 && in->b < fn->nvals) ? &fn->vals[in->b] : NULL;
  const LirVal *cv = (in->c_op >= 0 && in->c_op < fn->nvals) ? &fn->vals[in->c_op] : NULL;

  switch (in->op) {
    case LIR_CONST_INT:
      if (!dv || dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_INT) return "bad const_int dst";
      return NULL;
    case LIR_CONST_FLOAT:
      if (!dv || dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_FLOAT) return "bad const_float dst";
      return NULL;
    case LIR_CONST_BOOL:
      if (!dv || dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL) return "bad const_bool dst";
      return NULL;
    case LIR_CONST_NIL:
      if (dv && dv->non_null) return "const_nil contradicts non_null";
      if (!dv || (dv->repr.kind != RK_BOXED && dv->repr.kind != RK_OPT &&
                  dv->repr.kind != RK_PTR && dv->repr.as_ty != TY_SYMBOL))
        return "bad const_nil dst";
      return NULL;
    case LIR_CONST_STR:
      if (!dv || dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING) return "bad const_str dst";
      return NULL;
    case LIR_CONST_SYM:
      if (!dv || dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_SYMBOL) return "bad const_sym dst";
      return NULL;
    case LIR_LOAD_SELF:
      if (!dv || dv->repr.kind != RK_PTR || !ty_is_object(dv->repr.as_ty)) return "bad load_self dst";
      return NULL;
    case LIR_LOAD_SLOT:
      if (!dv) return "load_slot missing dst";
      return lir_verify_slot(c, fn, &in->u.slot, dv->repr);
    case LIR_STORE_SLOT:
      if (in->dst >= 0 || !av) return "store_slot arity error";
      return lir_verify_slot(c, fn, &in->u.slot, av->repr);
    case LIR_BINOP: {
      if (!dv || !av || !bv) return "binop arity error";
      int is_eq = (in->u.binop == LBIN_EQ || in->u.binop == LBIN_NE);
      int is_ord = (in->u.binop >= LBIN_LT && in->u.binop <= LBIN_GE);
      int is_bit = (in->u.binop >= LBIN_BAND && in->u.binop <= LBIN_SHR);
      if (av->repr.as_ty != bv->repr.as_ty) return "binop operand types disagree";
      if (!is_eq && (av->repr.kind == RK_OPT || bv->repr.kind == RK_OPT))
        return "binop requires unwrapped operands";
      if (is_eq) {
        if (dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL)
          return "comparison binop must produce bool";
        TyKind t = av->repr.as_ty;
        if (t != TY_INT && t != TY_FLOAT && t != TY_STRING && t != TY_BOOL && t != TY_SYMBOL)
          return "eq/ne unsupported operand type";
        if ((av->repr.kind == RK_OPT || bv->repr.kind == RK_OPT) && t != TY_INT && t != TY_FLOAT)
          return "opt eq/ne operands must be matching int or float";
        if (t == TY_STRING && (av->repr.kind != RK_PTR || bv->repr.kind != RK_PTR))
          return "string eq/ne requires RK_PTR operands";
      }
      else if (is_ord) {
        if (dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL)
          return "comparison binop must produce bool";
        TyKind t = av->repr.as_ty;
        if (t != TY_INT && t != TY_FLOAT)
          return "ordered comparison unsupported operand type";
        if (av->repr.kind != RK_SCALAR || bv->repr.kind != RK_SCALAR)
          return "ordered comparison operand repr mismatch";
      }
      else if (is_bit) {
        if (av->repr.as_ty != TY_INT || av->repr.kind != RK_SCALAR || bv->repr.kind != RK_SCALAR ||
            dv->repr.as_ty != TY_INT || dv->repr.kind != RK_SCALAR)
          return "bitwise binop requires scalar int operands and dst";
      }
      else {
        if ((av->repr.as_ty != TY_INT && av->repr.as_ty != TY_FLOAT) ||
            av->repr.kind != RK_SCALAR || bv->repr.kind != RK_SCALAR ||
            dv->repr.kind != RK_SCALAR || dv->repr.as_ty != av->repr.as_ty)
          return "arithmetic binop requires matching scalar int/float";
      }
      return NULL;
    }
    case LIR_UNOP:
      if (!dv || !av) return "unop arity error";
      if (in->u.unop == LUN_NOT && (av->repr.as_ty != TY_BOOL || dv->repr.as_ty != TY_BOOL))
        return "not unop requires bool";
      if (in->u.unop == LUN_BNOT && (av->repr.as_ty != TY_INT || dv->repr.as_ty != TY_INT))
        return "bnot unop requires int";
      if (in->u.unop == LUN_NEG &&
          (av->repr.kind != RK_SCALAR || dv->repr.kind != RK_SCALAR ||
           av->repr.as_ty != dv->repr.as_ty ||
           (av->repr.as_ty != TY_INT && av->repr.as_ty != TY_FLOAT)))
        return "neg unop requires matching scalar int/float";
      return NULL;
    case LIR_BOX:
      if (!dv || !av || dv->repr.kind != RK_BOXED) return "bad box";
      return NULL;
    case LIR_UNBOX:
      if (!dv || !av || av->repr.kind != RK_BOXED ||
          dv->repr.kind == RK_BOXED || dv->repr.as_ty != in->u.ty)
        return "bad unbox";
      return NULL;
    case LIR_INT_TO_FLOAT:
      if (!dv || !av || av->repr.as_ty != TY_INT || av->repr.kind != RK_SCALAR ||
          dv->repr.as_ty != TY_FLOAT || dv->repr.kind != RK_SCALAR)
        return "bad int_to_float";
      return NULL;
    case LIR_OPT_WRAP:
      if (!dv || !av || av->repr.kind != RK_SCALAR || dv->repr.kind != RK_OPT ||
          av->repr.as_ty != dv->repr.as_ty ||
          (av->repr.as_ty != TY_INT && av->repr.as_ty != TY_FLOAT))
        return "bad opt_wrap";
      return NULL;
    case LIR_OPT_UNWRAP:
      if (!dv || !av || av->repr.kind != RK_OPT || dv->repr.kind != RK_SCALAR ||
          av->repr.as_ty != dv->repr.as_ty ||
          (av->repr.as_ty != TY_INT && av->repr.as_ty != TY_FLOAT))
        return "bad opt_unwrap";
      return NULL;
    case LIR_IS_NIL:
    case LIR_TRUTHY:
      if (!dv || !av || dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL)
        return "predicate must produce bool";
      return NULL;
    case LIR_ARRAY_ALLOC:
      if (!dv || dv->repr.kind != RK_PTR || !lir_is_supported_array_ty(in->u.alloc.ty) ||
          dv->repr.as_ty != in->u.alloc.ty || in->u.alloc.cap < 0)
        return "bad array_alloc";
      return NULL;
    case LIR_ARRAY_GET: {
      if (!dv || !av || !bv) return "array_get arity error";
      if (av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty))
        return "array_get receiver is not an array";
      if (bv->repr.kind != RK_SCALAR || bv->repr.as_ty != TY_INT)
        return "array_get index is not int";
      TyKind et = lir_array_elem_ty(av->repr.as_ty);
      if (in->u.get.opt ? (dv->repr.kind != RK_OPT || dv->repr.as_ty != et || (et != TY_INT && et != TY_FLOAT))
                        : !lir_elem_repr_ok(dv->repr, et, 0))
        return "array_get dst Repr mismatch";
      return NULL;
    }
    case LIR_ARRAY_SET: {
      if (in->dst >= 0 || !av || !bv || !cv) return "array_set arity error";
      if (av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty))
        return "array_set receiver is not an array";
      if (bv->repr.kind != RK_SCALAR || bv->repr.as_ty != TY_INT)
        return "array_set index is not int";
      TyKind et = lir_array_elem_ty(av->repr.as_ty);
      if (!lir_elem_repr_ok(cv->repr, et, 1))
        return "array_set value Repr mismatch";
      return NULL;
    }
    case LIR_ARRAY_PUSH: {
      if (in->dst >= 0 || !av || !bv || in->c_op != -1 || in->nargs != 0)
        return "array_push arity error";
      if (av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty))
        return "array_push receiver is not an array";
      if (!av->non_null && (!in->u.nil_msg || !in->u.nil_msg[0]))
        return "array_push nullable receiver missing selector";
      ArrayPushPlan p = repr_array_push(av->repr.as_ty, bv->repr);
      switch (p.input) {
        case AP_BOX:
        case AP_CHECK:
          if (bv->repr.kind != RK_BOXED) return "array_push checked/boxed value requires RK_BOXED";
          return NULL;
        case AP_OPTIONAL:
          if (bv->repr.kind != RK_OPT || bv->repr.as_ty != p.element)
            return "array_push optional value Repr mismatch";
          return NULL;
        case AP_HOLD:
          if (!lir_elem_repr_ok(bv->repr, p.element, 1))
            return "array_push value Repr mismatch";
          return NULL;
        case AP_UNRESOLVED:
          return "array_push unresolved value unsupported in LIR";
      }
      return "array_push bad plan";
    }
    case LIR_HASH_ALLOC:
      if (!dv || dv->repr.kind != RK_PTR || !lir_is_supported_hash_ty(in->u.ty) ||
          dv->repr.as_ty != in->u.ty)
        return "bad hash_alloc";
      return NULL;
    case LIR_HASH_GET: {
      if (!dv || !av || !bv) return "hash_get arity error";
      if (av->repr.kind != RK_PTR || !lir_is_supported_hash_ty(av->repr.as_ty))
        return "hash_get receiver is not a hash";
      if (!lir_hash_key_repr_ok(bv->repr, ty_hash_key(av->repr.as_ty)))
        return "hash_get key Repr mismatch";
      TyKind vt = ty_hash_val(av->repr.as_ty);
      if (in->u.get.opt ? (dv->repr.kind != RK_OPT || dv->repr.as_ty != vt || (vt != TY_INT && vt != TY_FLOAT))
                        : !lir_elem_repr_ok(dv->repr, vt, 0))
        return "hash_get dst Repr mismatch";
      return NULL;
    }
    case LIR_HASH_SET: {
      if (in->dst >= 0 || !av || !bv || !cv) return "hash_set arity error";
      if (av->repr.kind != RK_PTR || !lir_is_supported_hash_ty(av->repr.as_ty))
        return "hash_set receiver is not a hash";
      if (!lir_hash_key_repr_ok(bv->repr, ty_hash_key(av->repr.as_ty)))
        return "hash_set key Repr mismatch";
      if (!lir_elem_repr_ok(cv->repr, ty_hash_val(av->repr.as_ty), 1))
        return "hash_set value Repr mismatch";
      return NULL;
    }
    case LIR_CALL_DIRECT: {
      if (!c || in->u.call.mi < 0 || in->u.call.mi >= c->nscopes) return "bad call_direct scope";
      Scope *cal = &c->scopes[in->u.call.mi];
      ScopeAbi cabi = repr_scope_abi((Compiler *)c, in->u.call.mi);
      if (cabi.takes_self && cabi.self_kind == SA_SELF_PTR) {
        if (!av || av->repr.kind != RK_PTR || av->repr.as_ty != ty_object(cal->class_id))
          return "call_direct self Repr mismatch";
      }
      else if (cabi.takes_self && cabi.self_kind == SA_SELF_NIL) {
        if (in->a >= 0) return "call_direct nil-self should not pass pointer receiver";
      }
      else if (cabi.takes_self) {
        return "call_direct unsupported self kind";
      }
      else if (in->a >= 0) {
        return "call_direct unexpected self operand";
      }
      if (in->nargs != cal->nparams) return "call_direct arg count mismatch";
      for (int k = 0; k < in->nargs; k++) {
        int arg_v = in->args[k];
        if (arg_v < 0 || arg_v >= fn->nvals) return "call_direct arg out of range";
        const LocalVar *plv = cal->pnames[k] ? scope_local(cal, cal->pnames[k]) : NULL;
        if (plv) {
          Repr pr = repr_of_slot(c, plv);
          if (!lir_repr_compat(fn->vals[arg_v].repr, pr)) return "call_direct arg Repr mismatch";
        }
      }
      if (dv && !cabi.ret_void && !lir_repr_compat(dv->repr, cabi.ret))
        return "call_direct return Repr mismatch";
      return NULL;
    }
    case LIR_CALL_OP: {
      const BuiltinOp *row = in->u.bop.row;
      if (!row || row->prim == BP_NONE || !av) return "bad call_op row or receiver";
      int takes_arg = (row->prim == BP_STR_PLUS);
      if (in->nargs != 0 || in->c_op != -1 || (takes_arg ? !bv : in->b != -1))
        return "unexpected call_op operands";
      switch (row->prim) {
        case BP_ARR_LEN:
          if (!dv || dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_INT || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty))
            return "bad arr.len call_op";
          return NULL;
        case BP_ARR_EMPTY:
          if (!dv || dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty))
            return "bad arr.empty? call_op";
          return NULL;
        case BP_ARR_FIRST:
        case BP_ARR_LAST: {
          if (!dv || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty))
            return "bad arr.first/last call_op";
          TyKind et = lir_array_elem_ty(av->repr.as_ty);
          if (in->u.bop.opt ? (dv->repr.kind != RK_OPT || dv->repr.as_ty != et || (et != TY_INT && et != TY_FLOAT))
                            : !lir_elem_repr_ok(dv->repr, et, 0))
            return "bad arr.first/last dst Repr";
          return NULL;
        }
        case BP_HASH_LEN:
          if (!dv || dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_INT || av->repr.kind != RK_PTR || !lir_is_supported_hash_ty(av->repr.as_ty))
            return "bad hash.len call_op";
          return NULL;
        case BP_HASH_EMPTY:
          if (!dv || dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL || av->repr.kind != RK_PTR || !lir_is_supported_hash_ty(av->repr.as_ty))
            return "bad hash.empty? call_op";
          return NULL;
        case BP_STR_PLUS:
          if (!dv || !bv || dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING ||
              av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING ||
              bv->repr.kind != RK_PTR || bv->repr.as_ty != TY_STRING)
            return "bad str.plus call_op";
          return NULL;
        case BP_STR_LEN:
          if (!dv || dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_INT || av->repr.as_ty != TY_STRING || av->repr.kind != RK_PTR)
            return "bad str.len call_op";
          return NULL;
        case BP_ZERO_TEMPLATE:
          if (!dv || !row->arg || av->repr.as_ty != row->recv)
            return "bad zero_template call_op";
          if (av->repr.kind == RK_OPT) return "zero_template requires unwrapped receiver";
          if (row->result != TY_UNKNOWN && (int)row->result > 0 &&
              !lir_repr_compat(dv->repr, repr_storage(c, row->result)))
            return "zero_template dst Repr mismatch";
          return NULL;
        default:
          return "unsupported call_op primitive";
      }
    }
    case LIR_OBJ_NEW: {
      if (!c || !dv || in->u.obj_new.cid < 0 || in->u.obj_new.cid >= c->nclasses ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != ty_object(in->u.obj_new.cid))
        return "bad obj_new";
      int imi = in->u.obj_new.initm;
      if (imi >= 0) {
        if (imi >= c->nscopes) return "obj_new initm out of range";
        Scope *isc = &c->scopes[imi];
        if (in->nargs != isc->nparams) return "obj_new arg count mismatch";
        for (int k = 0; k < in->nargs; k++) {
          int arg_v = in->args[k];
          if (arg_v < 0 || arg_v >= fn->nvals) return "obj_new arg out of range";
          const LocalVar *plv = isc->pnames[k] ? scope_local(isc, isc->pnames[k]) : NULL;
          if (plv && !lir_repr_compat(fn->vals[arg_v].repr, repr_of_slot(c, plv)))
            return "obj_new arg Repr mismatch";
        }
      }
      else if (in->nargs != 0) {
        return "obj_new unexpected args without initialize";
      }
      return NULL;
    }
    case LIR_LOOP_POLL:
      if (in->dst >= 0) return "loop_poll cannot have dst";
      return NULL;
  }
  return "unknown instruction op";
}

/* Cooper-Harvey-Kennedy immediate dominators over RPO (O(V+E)).
   Returns NULL on valid graph, or a static error string on the first violation. */
const char *lir_verify(const Compiler *c, const LirFunc *fn) {
  if (!fn || fn->nblocks <= 0) return "empty function";
  if (fn->blocks[0].nparams != 0) return "entry block has parameters";
  int nb = fn->nblocks;
  int *def_bb  = fn->nvals > 0 ? sp_xmalloc(sizeof(int) * (size_t)fn->nvals) : NULL;
  int *def_pos = fn->nvals > 0 ? sp_xmalloc(sizeof(int) * (size_t)fn->nvals) : NULL;
  for (int i = 0; i < fn->nvals; i++) { def_bb[i] = -1; def_pos[i] = -1; }

  const char *err = NULL;
  for (int i = 0; i < fn->nvals && !err; i++) {
    const Repr vr = fn->vals[i].repr;
    if (vr.as_ty == TY_STRING && vr.kind == RK_PTR && !vr.handle)
      err = "string value missing handle=1";
  }
  for (int bi = 0; bi < nb && !err; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    for (int pi = 0; pi < bb->nparams; pi++) {
      int pv = bb->params[pi];
      if (pv < 0 || pv >= fn->nvals) { err = "block param out of range"; break; }
      if (def_bb[pv] >= 0) { err = "duplicate SSA definition (param)"; break; }
      def_bb[pv] = bi;
      def_pos[pv] = -1;
    }
    for (int ii = 0; ii < bb->ninsts && !err; ii++) {
      int dv = bb->insts[ii].dst;
      if (dv >= 0) {
        if (dv >= fn->nvals) { err = "instruction dst out of range"; break; }
        if (def_bb[dv] >= 0) { err = "duplicate SSA definition (inst)"; break; }
        def_bb[dv] = bi;
        def_pos[dv] = ii;
      }
      err = lir_verify_inst(c, fn, &bb->insts[ii]);
    }
  }

  /* Iterative DFS to compute RPO order + compact predecessor CSR lists. */
  unsigned char *seen = sp_xcalloc((size_t)nb, 1);
  int *post = sp_xmalloc(sizeof(int) * (size_t)nb);
  int *rpo = sp_xmalloc(sizeof(int) * (size_t)nb);
  int *rpo_num = sp_xmalloc(sizeof(int) * (size_t)nb);
  int *pred_cnt = sp_xcalloc((size_t)nb, sizeof(int));
  for (int i = 0; i < nb; i++) rpo_num[i] = -1;

  int npost = 0;
  if (!err) {
    int *stk_b = sp_xmalloc(sizeof(int) * (size_t)nb);
    int *stk_i = sp_xmalloc(sizeof(int) * (size_t)nb);
    int sp = 0;
    seen[0] = 1;
    stk_b[0] = 0;
    stk_i[0] = 0;
    sp = 1;
    while (sp > 0 && !err) {
      int bi = stk_b[sp - 1];
      int idx = stk_i[sp - 1]++;
      const LirTerm *t = &fn->blocks[bi].term;
      int dst = -1;
      int has_next = 0;
      if (t->kind == LIR_TERM_JMP) {
        if (idx == 0) { dst = t->edge.target; has_next = 1; }
      }
      else if (t->kind == LIR_TERM_BRANCH) {
        if (idx == 0) { dst = t->edge.target; has_next = 1; }
        else if (idx == 1) { dst = t->else_edge.target; has_next = 1; }
      }
      else if (t->kind == LIR_TERM_SWITCH) {
        if (idx == 0) { dst = t->edge.target; has_next = 1; }
        else if (idx - 1 < t->ncases) { dst = t->cases[idx - 1].edge.target; has_next = 1; }
      }
      if (!has_next) {
        post[npost++] = bi;
        sp--;
        continue;
      }
      if (dst <= 0 || dst >= nb) { err = "terminator target out of range"; break; }
      pred_cnt[dst]++;
      if (!seen[dst]) {
        seen[dst] = 1;
        stk_b[sp] = dst;
        stk_i[sp] = 0;
        sp++;
      }
    }
    free(stk_b);
    free(stk_i);
  }

  int nrpo = npost;
  for (int i = 0; i < nrpo; i++) {
    int bi = post[nrpo - 1 - i];
    rpo[i] = bi;
    rpo_num[bi] = i;
  }

  /* Build compact CSR predecessor table over reachable blocks. */
  int *pred_off = sp_xmalloc(sizeof(int) * (size_t)(nb + 1));
  pred_off[0] = 0;
  for (int i = 0; i < nb; i++) pred_off[i + 1] = pred_off[i] + pred_cnt[i];
  int total_edges = pred_off[nb];
  int *pred_data = total_edges > 0 ? sp_xmalloc(sizeof(int) * (size_t)total_edges) : NULL;
  int *pred_cur = sp_xmalloc(sizeof(int) * (size_t)nb);
  memcpy(pred_cur, pred_off, sizeof(int) * (size_t)nb);

  if (!err) {
    for (int i = 0; i < nrpo; i++) {
      int bi = rpo[i];
      const LirTerm *t = &fn->blocks[bi].term;
      if (t->kind == LIR_TERM_JMP) {
        pred_data[pred_cur[t->edge.target]++] = bi;
      }
      else if (t->kind == LIR_TERM_BRANCH) {
        pred_data[pred_cur[t->edge.target]++] = bi;
        pred_data[pred_cur[t->else_edge.target]++] = bi;
      }
      else if (t->kind == LIR_TERM_SWITCH) {
        pred_data[pred_cur[t->edge.target]++] = bi;
        for (int k = 0; k < t->ncases; k++)
          pred_data[pred_cur[t->cases[k].edge.target]++] = bi;
      }
    }
  }

  /* Cooper-Harvey-Kennedy iterative immediate dominator algorithm. */
  int *idom = sp_xmalloc(sizeof(int) * (size_t)nb);
  for (int i = 0; i < nb; i++) idom[i] = -1;
  if (!err) {
    idom[0] = 0;
    int changed = 1;
    while (changed) {
      changed = 0;
      for (int i = 1; i < nrpo; i++) {
        int b = rpo[i];
        int new_idom = -1;
        for (int e = pred_off[b]; e < pred_off[b + 1]; e++) {
          int p = pred_data[e];
          if (idom[p] < 0) continue;
          if (new_idom < 0) new_idom = p;
          else new_idom = lir_chk_intersect(p, new_idom, idom, rpo_num);
        }
        if (idom[b] != new_idom) {
          idom[b] = new_idom;
          changed = 1;
        }
      }
    }
  }

  for (int bi = 0; bi < nb && !err; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    const LirTerm *t = &bb->term;
    if (!seen[bi]) {
      if (t->kind == LIR_TERM_NONE) err = "unterminated unreachable block";
      continue;
    }
    for (int ii = 0; ii < bb->ninsts && !err; ii++) {
      const LirInst *in = &bb->insts[ii];
      if (in->a >= 0 && !lir_use_dominates(fn, in->a, bi, ii, def_bb, def_pos, idom))
        err = "operand a does not dominate use";
      else if (in->b >= 0 && !lir_use_dominates(fn, in->b, bi, ii, def_bb, def_pos, idom))
        err = "operand b does not dominate use";
      else if (in->c_op >= 0 && !lir_use_dominates(fn, in->c_op, bi, ii, def_bb, def_pos, idom))
        err = "operand c does not dominate use";
      for (int k = 0; k < in->nargs && !err; k++)
        if (!lir_use_dominates(fn, in->args[k], bi, ii, def_bb, def_pos, idom))
          err = "call argument does not dominate use";
    }
    if (err) break;
    switch (t->kind) {
      case LIR_TERM_NONE:
        err = "missing block terminator";
        break;
      case LIR_TERM_UNREACHABLE:
        err = "unreachable terminator on reachable block";
        break;
      case LIR_TERM_JMP:
        err = lir_verify_edge(fn, bi, &t->edge, def_bb, def_pos, idom);
        break;
      case LIR_TERM_BRANCH:
        if (!lir_use_dominates(fn, t->cond, bi, INT_MAX, def_bb, def_pos, idom))
          err = "branch cond does not dominate use";
        else if (fn->vals[t->cond].repr.as_ty != TY_BOOL || fn->vals[t->cond].repr.kind != RK_SCALAR)
          err = "branch cond must be scalar bool";
        else if ((err = lir_verify_edge(fn, bi, &t->edge, def_bb, def_pos, idom)) == NULL)
          err = lir_verify_edge(fn, bi, &t->else_edge, def_bb, def_pos, idom);
        break;
      case LIR_TERM_SWITCH:
        if (!lir_use_dominates(fn, t->cond, bi, INT_MAX, def_bb, def_pos, idom))
          err = "switch cond does not dominate use";
        else if (fn->vals[t->cond].repr.kind != RK_SCALAR ||
                 (fn->vals[t->cond].repr.as_ty != TY_INT && fn->vals[t->cond].repr.as_ty != TY_SYMBOL))
          err = "switch cond must be scalar int or symbol";
        else if ((err = lir_verify_edge(fn, bi, &t->edge, def_bb, def_pos, idom)) == NULL) {
          for (int k = 0; k < t->ncases && !err; k++) {
            err = lir_verify_edge(fn, bi, &t->cases[k].edge, def_bb, def_pos, idom);
            for (int j = 0; j < k && !err; j++)
              if (t->cases[j].key == t->cases[k].key) err = "duplicate switch case key";
          }
        }
        break;
      case LIR_TERM_RET:
        if (fn->abi.ret_void) err = "ret with value in void method";
        else if (!lir_use_dominates(fn, t->ret_val, bi, INT_MAX, def_bb, def_pos, idom))
          err = "ret value does not dominate use";
        else if (!lir_repr_compat(fn->vals[t->ret_val].repr, fn->abi.ret))
          err = "ret value Repr mismatch";
        break;
      case LIR_TERM_RET_VOID:
        if (!fn->abi.ret_void) err = "ret_void in non-void method";
        break;
    }
  }

  free(idom);
  free(pred_cur);
  free(pred_data);
  free(pred_off);
  free(pred_cnt);
  free(rpo_num);
  free(rpo);
  free(post);
  free(seen);
  free(def_bb);
  free(def_pos);
  return err;
}

/* Negative counterexample self-tests proving lir_verify() rejects malformed
   graphs (including the exact Review 2 counterexamples: Integer as array
   receiver, load from slot -1, non-dominating use, edge arity mismatch). */
int lir_verify_self_test(Compiler *c) {
  int fails = 0;
  Scope dummy_s = {0};
  ScopeAbi int_abi = {0};
  int_abi.ret = repr_storage(c, TY_INT);

  /* 1. Integer passed as LIR_ARRAY_GET receiver must be rejected. */
  {
    LirFunc *fn = lir_func_new(&dummy_s, int_abi);
    int bb0 = lir_new_block(fn);
    int vi = lir_new_val(c, fn, repr_storage(c, TY_INT));
    int vd = lir_new_val(c, fn, repr_storage(c, TY_INT));
    LirInst *c0 = lir_emit(fn, bb0, LIR_CONST_INT, vi, -1);
    c0->u.i = 7;
    LirInst *ag = lir_emit(fn, bb0, LIR_ARRAY_GET, vd, -1);
    ag->a = vi;
    ag->b = vi;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vd;
    if (lir_verify(c, fn) == NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (accepted int as array_get receiver)\n");
      fails++;
    }
    lir_func_free(fn);
  }

  /* 2. Load from slot -1 must be rejected. */
  {
    LirFunc *fn = lir_func_new(&dummy_s, int_abi);
    int bb0 = lir_new_block(fn);
    int vd = lir_new_val(c, fn, repr_storage(c, TY_INT));
    LirInst *ld = lir_emit(fn, bb0, LIR_LOAD_SLOT, vd, -1);
    ld->u.slot.kind = HK_LOCAL;
    ld->u.slot.idx = -1;
    ld->u.slot.ty = TY_INT;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vd;
    if (lir_verify(c, fn) == NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (accepted load_slot idx=-1)\n");
      fails++;
    }
    lir_func_free(fn);
  }

  /* 3. Self-use (non-dominating intra-block use) must be rejected. */
  {
    LirFunc *fn = lir_func_new(&dummy_s, int_abi);
    int bb0 = lir_new_block(fn);
    int vd = lir_new_val(c, fn, repr_storage(c, TY_INT));
    LirInst *op = lir_emit(fn, bb0, LIR_BINOP, vd, -1);
    op->u.binop = LBIN_ADD;
    op->a = vd;
    op->b = vd;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vd;
    if (lir_verify(c, fn) == NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (accepted self-use binop)\n");
      fails++;
    }
    lir_func_free(fn);
  }

  /* 4. Edge arity mismatch must be rejected. */
  {
    LirFunc *fn = lir_func_new(&dummy_s, int_abi);
    int bb0 = lir_new_block(fn);
    int bb1 = lir_new_block(fn);
    int pv = lir_block_add_param(c, fn, bb1, repr_storage(c, TY_INT));
    fn->blocks[bb0].term.kind = LIR_TERM_JMP;
    lir_edge_set(&fn->blocks[bb0].term.edge, bb1, NULL, 0);
    fn->blocks[bb1].term.kind = LIR_TERM_RET;
    fn->blocks[bb1].term.ret_val = pv;
    if (lir_verify(c, fn) == NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (accepted edge arity mismatch)\n");
      fails++;
    }
    lir_func_free(fn);
  }

  /* 5. Valid minimal graph must pass. */
  {
    LirFunc *fn = lir_func_new(&dummy_s, int_abi);
    int bb0 = lir_new_block(fn);
    int vi = lir_new_val(c, fn, repr_storage(c, TY_INT));
    LirInst *c0 = lir_emit(fn, bb0, LIR_CONST_INT, vi, -1);
    c0->u.i = 42;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vi;
    const char *e = lir_verify(c, fn);
    if (e != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (rejected valid graph: %s)\n", e);
      fails++;
    }
    lir_func_free(fn);
  }

  /* 6. TY_STRING value with handle == 0 must be rejected (B1). */
  {
    LirFunc *fn = lir_func_new(&dummy_s, int_abi);
    int bb0 = lir_new_block(fn);
    Repr bad_str = repr_storage(c, TY_STRING);
    bad_str.handle = 0;
    int vs = lir_new_val(c, fn, bad_str);
    LirInst *cs = lir_emit(fn, bb0, LIR_CONST_STR, vs, -1);
    cs->u.str.bytes = "hi"; cs->u.str.len = 2;
    int vi = lir_new_val(c, fn, repr_storage(c, TY_INT));
    LirInst *ci = lir_emit(fn, bb0, LIR_CONST_INT, vi, -1);
    ci->u.i = 0;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vi;
    if (!lir_verify(c, fn)) { fprintf(stderr, "lir_verify_self_test: failed to reject handle=0 TY_STRING\n"); fails++; }
    lir_func_free(fn);
  }

  /* 7. Ordered String comparison (`<`) has no emitter and must be rejected. */
  {
    ScopeAbi bool_abi = {0};
    bool_abi.ret = repr_storage(c, TY_BOOL);
    LirFunc *fn = lir_func_new(&dummy_s, bool_abi);
    int bb0 = lir_new_block(fn);
    Repr sr = repr_storage(c, TY_STRING); sr.handle = 1;
    int vx = lir_new_val(c, fn, sr);
    int vy = lir_new_val(c, fn, repr_storage(c, TY_BOOL));
    LirInst *cs = lir_emit(fn, bb0, LIR_CONST_STR, vx, -1);
    cs->u.str.bytes = "a"; cs->u.str.len = 1;
    LirInst *op = lir_emit(fn, bb0, LIR_BINOP, vy, -1);
    op->u.binop = LBIN_LT; op->a = vx; op->b = vx;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vy;
    if (!lir_verify(c, fn)) { fprintf(stderr, "lir_verify_self_test: failed to reject string < string\n"); fails++; }
    lir_func_free(fn);
  }

  /* 8. String#length with extra operand or RK_OPT dst must be rejected. */
  {
    const BuiltinOp *len_row = bop_find(TY_STRING, "length", 0, 0);
    Repr sr = repr_storage(c, TY_STRING); sr.handle = 1;
    LirFunc *fn = lir_func_new(&dummy_s, int_abi);
    int bb0 = lir_new_block(fn);
    int vx = lir_new_val(c, fn, sr);
    int vy = lir_new_val(c, fn, repr_storage(c, TY_INT));
    LirInst *cs = lir_emit(fn, bb0, LIR_CONST_STR, vx, -1);
    cs->u.str.bytes = "a"; cs->u.str.len = 1;
    LirInst *op = lir_emit(fn, bb0, LIR_CALL_OP, vy, -1);
    op->u.bop.row = len_row; op->a = vx; op->b = vx;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vy;
    if (!lir_verify(c, fn)) { fprintf(stderr, "lir_verify_self_test: failed to reject str.len extra operand\n"); fails++; }
    op->b = -1;
    Repr oi = repr_storage(c, TY_INT); oi.kind = RK_OPT; oi.may_nil = 1;
    fn->abi.ret = oi; fn->vals[vy].repr = oi;
    if (!lir_verify(c, fn)) { fprintf(stderr, "lir_verify_self_test: failed to reject str.len opt dst\n"); fails++; }
    /* 9. LIR_CONST_NIL marked non_null=1 must be rejected. */
    fn->abi.ret = repr_storage(c, TY_INT); fn->vals[vy].repr = repr_storage(c, TY_INT);
    fn->blocks[bb0].insts[0].op = LIR_CONST_NIL;
    fn->vals[vx].non_null = 1;
    if (!lir_verify(c, fn)) { fprintf(stderr, "lir_verify_self_test: failed to reject non_null const_nil\n"); fails++; }
    lir_func_free(fn);
  }

  /* 10. Jump to entry block bb0 must be rejected. */
  {
    ScopeAbi void_abi = {0}; void_abi.ret_void = 1;
    LirFunc *fn = lir_func_new(&dummy_s, void_abi);
    int bb0 = lir_new_block(fn);
    fn->blocks[bb0].term.kind = LIR_TERM_JMP;
    lir_edge_set(&fn->blocks[bb0].term.edge, bb0, NULL, 0);
    if (!lir_verify(c, fn)) { fprintf(stderr, "lir_verify_self_test: failed to reject jmp bb0\n"); fails++; }
    lir_func_free(fn);
  }

  /* 11. Verify BuiltinOp BP_ZERO_TEMPLATE hygiene and BOP_EFF_NO_GC helper allowlist. */
  fails += bop_check_contracts();

  return fails;
}

/* ---- O(1) Read-only Local & Self Alias Identification ---- */

static void lir_mark_readonly_aliases(LirFunc *fn) {
  int nlocals = fn->scope ? fn->scope->nlocals : 0;
  unsigned char *written = nlocals > 0 ? sp_xcalloc((size_t)nlocals, 1) : NULL;
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      if (in->op == LIR_STORE_SLOT && in->u.slot.kind == HK_LOCAL &&
          in->u.slot.idx >= 0 && in->u.slot.idx < nlocals)
        written[in->u.slot.idx] = 1;
    }
  }
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      if (in->dst < 0) continue;
      LirVal *dv = &fn->vals[in->dst];
      if (in->op == LIR_LOAD_SELF) {
        dv->alias_kind = LIR_ALIAS_SELF;
      }
      else if (in->op == LIR_LOAD_SLOT && in->u.slot.kind == HK_LOCAL &&
               in->u.slot.idx >= 0 && in->u.slot.idx < nlocals && !written[in->u.slot.idx]) {
        dv->alias_kind = LIR_ALIAS_LOCAL;
        dv->alias_slot = in->u.slot.idx;
      }
    }
  }
  free(written);
}

/* ---- Managed-Only Backward CFG Dataflow Liveness for GC Rooting ---- */

static inline void mbs_set(uint64_t *bs, const int *val_to_m, int vid) {
  if (vid >= 0) {
    int m = val_to_m[vid];
    if (m >= 0) bs[m >> 6] |= (1ULL << (m & 63));
  }
}

static inline void mbs_clr(uint64_t *bs, const int *val_to_m, int vid) {
  if (vid >= 0) {
    int m = val_to_m[vid];
    if (m >= 0) bs[m >> 6] &= ~(1ULL << (m & 63));
  }
}

static void lir_mark_inst_uses_m(uint64_t *bs, const int *val_to_m, const LirInst *in) {
  mbs_set(bs, val_to_m, in->a);
  mbs_set(bs, val_to_m, in->b);
  mbs_set(bs, val_to_m, in->c_op);
  for (int i = 0; i < in->nargs; i++) mbs_set(bs, val_to_m, in->args[i]);
}

/* Only live-through values flow across an edge. Parameters are killed
   at block entry, so the predecessor adds the edge's arguments directly. */
static void lir_add_edge_live_m(const LirFunc *fn, const LirEdge *e, const int *val_to_m,
                                uint64_t *const *live_in, int mwords, uint64_t *out) {
  if (e->target < 0 || e->target >= fn->nblocks) return;
  const uint64_t *in = live_in[e->target];
  if (in) for (int w = 0; w < mwords; w++) out[w] |= in[w];
  for (int i = 0; i < e->nargs; i++) mbs_set(out, val_to_m, e->args[i]);
}

static void lir_live_at_end(const LirFunc *fn, const LirBlock *bb, const int *val_to_m,
                            uint64_t *const *live_in, int mwords, uint64_t *cur) {
  memset(cur, 0, sizeof(uint64_t) * (size_t)mwords);
  switch (bb->term.kind) {
    case LIR_TERM_JMP:
      lir_add_edge_live_m(fn, &bb->term.edge, val_to_m, live_in, mwords, cur);
      break;
    case LIR_TERM_BRANCH:
      lir_add_edge_live_m(fn, &bb->term.edge, val_to_m, live_in, mwords, cur);
      lir_add_edge_live_m(fn, &bb->term.else_edge, val_to_m, live_in, mwords, cur);
      mbs_set(cur, val_to_m, bb->term.cond);
      break;
    case LIR_TERM_SWITCH:
      lir_add_edge_live_m(fn, &bb->term.edge, val_to_m, live_in, mwords, cur);
      for (int k = 0; k < bb->term.ncases; k++)
        lir_add_edge_live_m(fn, &bb->term.cases[k].edge, val_to_m, live_in, mwords, cur);
      mbs_set(cur, val_to_m, bb->term.cond);
      break;
    case LIR_TERM_RET:
      mbs_set(cur, val_to_m, bb->term.ret_val);
      break;
    case LIR_TERM_RET_VOID:
    case LIR_TERM_UNREACHABLE:
    case LIR_TERM_NONE:
      break;
  }
}

static void lir_root_if_managed(LirFunc *fn, const unsigned char *is_nil_const, int vid) {
  if (vid >= 0 && vid < fn->nvals &&
      !is_nil_const[vid] &&
      fn->vals[vid].gc_kind != LIR_GC_NONE &&
      fn->vals[vid].alias_kind == LIR_ALIAS_NONE)
    fn->vals[vid].needs_root = 1;
}

/* Protect caller-owned operands at collecting ops using Layer 1 contract
   metadata (BuiltinOp.eff_flags, OBJ_NEW, verified CALL_DIRECT receiver). */
static void lir_root_protected_operands(LirFunc *fn, const unsigned char *is_nil_const, const LirInst *in) {
  if (in->op == LIR_CALL_OP && in->u.bop.row) {
    unsigned ef = in->u.bop.row->eff_flags;
    if (ef & BOP_EFF_PROTECT_RECV) lir_root_if_managed(fn, is_nil_const, in->a);
    if (ef & BOP_EFF_PROTECT_ARG0) lir_root_if_managed(fn, is_nil_const, in->b);
    return;
  }
  if (in->op == LIR_CALL_DIRECT) {
    /* Verification established that in->a is present iff callee takes pointer self. */
    lir_root_if_managed(fn, is_nil_const, in->a);
    for (int k = 0; k < in->nargs; k++) lir_root_if_managed(fn, is_nil_const, in->args[k]);
    return;
  }
  if (in->op == LIR_OBJ_NEW) {
    for (int k = 0; k < in->nargs; k++) lir_root_if_managed(fn, is_nil_const, in->args[k]);
    return;
  }
  if (in->op == LIR_HASH_GET || in->op == LIR_ARRAY_PUSH) {
    lir_root_if_managed(fn, is_nil_const, in->a);
    lir_root_if_managed(fn, is_nil_const, in->b);
    return;
  }
  if (in->op == LIR_ARRAY_SET || in->op == LIR_HASH_SET) {
    lir_root_if_managed(fn, is_nil_const, in->a);
    lir_root_if_managed(fn, is_nil_const, in->b);
    lir_root_if_managed(fn, is_nil_const, in->c_op);
  }
}

/* Compute entry-scoped GC roots across all basic blocks using managed-only
   dense indices, lazy nonempty live-in allocation (0 allocations when a
   method has zero managed candidates), and set-bit iteration at safepoints. */
void lir_compute_gc_roots(LirFunc *fn) {
  if (!fn || fn->nvals == 0 || fn->nblocks == 0) return;
  lir_mark_readonly_aliases(fn);
  for (int i = 0; i < fn->nvals; i++) fn->vals[i].needs_root = 0;

  /* Static values (LIR_CONST_NIL and frozen LIR_CONST_STR) live in static
     storage and never need GC roots. */
  unsigned char *is_static_const = sp_xcalloc((size_t)fn->nvals, 1);
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      if ((in->op == LIR_CONST_NIL || (in->op == LIR_CONST_STR && in->u.str.frozen)) &&
          in->dst >= 0 && in->dst < fn->nvals)
        is_static_const[in->dst] = 1;
    }
  }

  /* Collect only non-aliased, non-static GC-managed values. */
  int nmanaged = 0;
  for (int v = 0; v < fn->nvals; v++) {
    if (!is_static_const[v] && fn->vals[v].gc_kind != LIR_GC_NONE && fn->vals[v].alias_kind == LIR_ALIAS_NONE)
      nmanaged++;
  }
  if (nmanaged == 0) { free(is_static_const); return; }

  int *val_to_m = sp_xmalloc(sizeof(int) * (size_t)fn->nvals);
  int *m_to_val = sp_xmalloc(sizeof(int) * (size_t)nmanaged);
  int mi = 0;
  for (int v = 0; v < fn->nvals; v++) {
    if (!is_static_const[v] && fn->vals[v].gc_kind != LIR_GC_NONE && fn->vals[v].alias_kind == LIR_ALIAS_NONE) {
      val_to_m[v] = mi;
      m_to_val[mi] = v;
      mi++;
    }
    else {
      val_to_m[v] = -1;
    }
  }

  int mwords = (nmanaged + 63) / 64;
  uint64_t **live_in = sp_xcalloc((size_t)fn->nblocks, sizeof(*live_in));
  uint64_t *cur = sp_xcalloc((size_t)mwords, sizeof(*cur));

  int changed = 1;
  while (changed) {
    changed = 0;
    for (int bi = fn->nblocks - 1; bi >= 0; bi--) {
      const LirBlock *bb = &fn->blocks[bi];
      lir_live_at_end(fn, bb, val_to_m, live_in, mwords, cur);

      for (int ii = bb->ninsts - 1; ii >= 0; ii--) {
        const LirInst *in = &bb->insts[ii];
        mbs_clr(cur, val_to_m, in->dst);
        lir_mark_inst_uses_m(cur, val_to_m, in);
      }

      for (int k = 0; k < bb->nparams; k++) mbs_clr(cur, val_to_m, bb->params[k]);
      for (int w = 0; w < mwords; w++) {
        if (cur[w] == (live_in[bi] ? live_in[bi][w] : 0)) continue;
        if (!live_in[bi]) live_in[bi] = sp_xmalloc((size_t)mwords * sizeof(*cur));
        memcpy(live_in[bi], cur, (size_t)mwords * sizeof(*cur));
        changed = 1;
        break;
      }
    }
  }

  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    lir_live_at_end(fn, bb, val_to_m, live_in, mwords, cur);
    for (int ii = bb->ninsts - 1; ii >= 0; ii--) {
      const LirInst *in = &bb->insts[ii];
      if (lir_inst_may_gc(fn, in)) {
        int dst_m = (in->dst >= 0) ? val_to_m[in->dst] : -1;
        for (int w = 0; w < mwords; w++) {
          uint64_t bits = cur[w];
          while (bits) {
            int bit = __builtin_ctzll(bits);
            int idx = (w << 6) + bit;
            if (idx != dst_m && idx < nmanaged) fn->vals[m_to_val[idx]].needs_root = 1;
            bits &= bits - 1;
          }
        }
        lir_root_protected_operands(fn, is_static_const, in);
      }
      mbs_clr(cur, val_to_m, in->dst);
      lir_mark_inst_uses_m(cur, val_to_m, in);
    }
  }

  for (int bi = 0; bi < fn->nblocks; bi++) free(live_in[bi]);
  free(live_in);
  free(cur);
  free(m_to_val);
  free(val_to_m);
  free(is_static_const);
}

/* ---- Textual LIR Dumper (--dump-lir) ---- */

static const char *lir_binop_name(LirBinOp op) {
  switch (op) {
    case LBIN_ADD: return "add"; case LBIN_SUB: return "sub";
    case LBIN_MUL: return "mul"; case LBIN_DIV: return "div";
    case LBIN_MOD: return "mod"; case LBIN_EQ:  return "eq";
    case LBIN_NE:  return "ne";  case LBIN_LT:  return "lt";
    case LBIN_LE:  return "le";  case LBIN_GT:  return "gt";
    case LBIN_GE:  return "ge";  case LBIN_BAND:return "band";
    case LBIN_BOR: return "bor"; case LBIN_BXOR:return "bxor";
    case LBIN_SHL: return "shl"; case LBIN_SHR: return "shr";
  }
  return "?";
}

static const char *lir_unop_name(LirUnOp op) {
  switch (op) {
    case LUN_NEG:  return "neg";
    case LUN_NOT:  return "not";
    case LUN_BNOT: return "bnot";
  }
  return "?";
}

static void lir_dump_repr(const Compiler *c, Repr r, Buf *b) {
  if (r.kind == RK_OPT) buf_printf(b, "opt %s", ty_name(r.as_ty));
  else if (r.kind == RK_BOXED) buf_puts(b, "poly");
  else if (ty_is_object(r.as_ty)) {
    int cid = ty_object_class(r.as_ty);
    buf_puts(b, (cid >= 0 && cid < c->nclasses && c->classes[cid].name) ? c->classes[cid].name : "Object");
  }
  else buf_puts(b, ty_name(r.as_ty));
}

static void lir_dump_slot(const Compiler *c, const LirFunc *fn, const LirSlot *sl, Buf *b) {
  switch ((HolderKind)sl->kind) {
    case HK_LOCAL:
      buf_printf(b, "local#%d(%s)", sl->idx,
                 (fn->scope && sl->idx >= 0 && sl->idx < fn->scope->nlocals && fn->scope->locals[sl->idx].name)
                   ? fn->scope->locals[sl->idx].name : "?");
      break;
    case HK_IVAR:
      buf_printf(b, "ivar#%d.%d(%s)", sl->cid, sl->idx,
                 (sl->cid >= 0 && sl->idx >= 0 && sl->idx < c->classes[sl->cid].nivars)
                   ? c->classes[sl->cid].ivars[sl->idx] : "?");
      break;
    case HK_GVAR:
      buf_printf(b, "gvar#%d($%s)", sl->idx,
                 (sl->idx >= 0 && sl->idx < c->ngvars) ? c->gvars[sl->idx].name : "?");
      break;
    case HK_CVAR:
      buf_printf(b, "cvar#%d.%d(%s)", sl->cid, sl->idx,
                 (sl->cid >= 0 && sl->idx >= 0 && sl->idx < c->classes[sl->cid].ncvars)
                   ? c->classes[sl->cid].cvars[sl->idx] : "?");
      break;
    case HK_CONST:
      buf_printf(b, "const#%d(%s)", sl->idx,
                 (sl->idx >= 0 && sl->idx < c->nconsts) ? c->consts[sl->idx].name : "?");
      break;
    default:
      buf_puts(b, "slot?");
      break;
  }
}

static void lir_dump_edge(const LirEdge *e, Buf *b) {
  buf_printf(b, "bb%d", e->target);
  if (e->nargs > 0) {
    buf_puts(b, "(");
    for (int i = 0; i < e->nargs; i++) buf_printf(b, "%sv%d", i ? ", " : "", e->args[i]);
    buf_puts(b, ")");
  }
}

void lir_dump_func(const Compiler *c, const LirFunc *fn, Buf *b) {
  Scope *s = fn->scope;
  buf_printf(b, "fn %s(", mc_method((Compiler *)c, s));
  int first = 1;
  if (fn->abi.takes_self) {
    buf_printf(b, "self: %s", s->class_id >= 0 ? c->classes[s->class_id].name : "Object");
    first = 0;
  }
  for (int i = 0; i < s->nparams; i++) {
    const LocalVar *lv = s->pnames[i] ? scope_local(s, s->pnames[i]) : NULL;
    if (!first) buf_puts(b, ", ");
    first = 0;
    buf_printf(b, "%s: ", s->pnames[i] ? s->pnames[i] : "_");
    if (lv) lir_dump_repr(c, repr_of_slot(c, lv), b);
    else buf_puts(b, "poly");
  }
  buf_puts(b, ") -> ");
  if (fn->abi.ret_void) buf_puts(b, "void");
  else lir_dump_repr(c, fn->abi.ret, b);
  int nroots = 0;
  for (int i = 0; i < fn->nvals; i++) if (fn->vals[i].needs_root) nroots++;
  buf_printf(b, "  # vals=%d blocks=%d roots=%d\n", fn->nvals, fn->nblocks, nroots);

  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    buf_printf(b, "  bb%d", bb->id);
    if (bb->nparams > 0) {
      buf_puts(b, "(");
      for (int pi = 0; pi < bb->nparams; pi++) {
        const LirVal *pv = &fn->vals[bb->params[pi]];
        if (pi) buf_puts(b, ", ");
        buf_printf(b, "v%d: ", pv->id);
        lir_dump_repr(c, pv->repr, b);
        if (pv->needs_root) buf_puts(b, " [root]");
      }
      buf_puts(b, ")");
    }
    if (bb->unwind_bb >= 0) buf_printf(b, " unwind->bb%d", bb->unwind_bb);
    buf_puts(b, ":\n");
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      buf_puts(b, "    ");
      if (in->dst >= 0) {
        const LirVal *dv = &fn->vals[in->dst];
        buf_printf(b, "v%d: ", dv->id);
        lir_dump_repr(c, dv->repr, b);
        if (dv->needs_root) buf_puts(b, " [root]");
        if (dv->alias_kind == LIR_ALIAS_SELF) buf_puts(b, " [alias=self]");
        else if (dv->alias_kind == LIR_ALIAS_LOCAL && dv->alias_slot >= 0)
          buf_printf(b, " [alias=lv#%d]", dv->alias_slot);
        buf_puts(b, " = ");
      }
      switch (in->op) {
        case LIR_CONST_INT:     buf_printf(b, "const_int %lld", in->u.i); break;
        case LIR_CONST_FLOAT:   buf_printf(b, "const_float %.17g", in->u.f); break;
        case LIR_CONST_BOOL:    buf_printf(b, "const_bool %s", in->u.i ? "true" : "false"); break;
        case LIR_CONST_NIL:     buf_puts(b, "const_nil"); break;
        case LIR_CONST_STR:     buf_printf(b, "const_str%s \"%s\"", in->u.str.frozen ? "_frozen" : "", in->u.str.bytes ? in->u.str.bytes : ""); break;
        case LIR_CONST_SYM:     buf_printf(b, "const_sym :%s", in->u.sym.name ? in->u.sym.name : ""); break;
        case LIR_LOAD_SELF:     buf_puts(b, "load_self"); break;
        case LIR_LOAD_SLOT:     buf_puts(b, "load_slot "); lir_dump_slot(c, fn, &in->u.slot, b); break;
        case LIR_STORE_SLOT:    buf_puts(b, "store_slot "); lir_dump_slot(c, fn, &in->u.slot, b); buf_printf(b, ", v%d", in->a); break;
        case LIR_BINOP:         buf_printf(b, "binop %s v%d, v%d", lir_binop_name(in->u.binop), in->a, in->b); break;
        case LIR_UNOP:          buf_printf(b, "unop %s v%d", lir_unop_name(in->u.unop), in->a); break;
        case LIR_BOX:           buf_printf(b, "box v%d", in->a); break;
        case LIR_UNBOX:         buf_printf(b, "unbox(%s) v%d", ty_name(in->u.ty), in->a); break;
        case LIR_INT_TO_FLOAT:  buf_printf(b, "int_to_float v%d", in->a); break;
        case LIR_OPT_WRAP:      buf_printf(b, "opt_wrap v%d", in->a); break;
        case LIR_OPT_UNWRAP:    buf_printf(b, "opt_unwrap v%d", in->a); break;
        case LIR_IS_NIL:        buf_printf(b, "is_nil v%d", in->a); break;
        case LIR_TRUTHY:        buf_printf(b, "truthy v%d", in->a); break;
        case LIR_ARRAY_ALLOC:   buf_printf(b, "array_alloc(%s, cap=%d)", ty_name(in->u.alloc.ty), in->u.alloc.cap); break;
        case LIR_ARRAY_GET:     buf_printf(b, "array_get%s v%d, v%d", in->u.get.opt ? "_opt" : "", in->a, in->b); break;
        case LIR_ARRAY_SET:     buf_printf(b, "array_set v%d, v%d, v%d", in->a, in->b, in->c_op); break;
        case LIR_ARRAY_PUSH:    buf_printf(b, "array_push %s v%d, v%d", in->u.nil_msg ? in->u.nil_msg : "<init>", in->a, in->b); break;
        case LIR_HASH_ALLOC:    buf_printf(b, "hash_alloc(%s)", ty_name(in->u.ty)); break;
        case LIR_HASH_GET:      buf_printf(b, "hash_get%s v%d, v%d", in->u.get.opt ? "_opt" : "", in->a, in->b); break;
        case LIR_HASH_SET:      buf_printf(b, "hash_set v%d, v%d, v%d", in->a, in->b, in->c_op); break;
        case LIR_CALL_DIRECT:
          buf_printf(b, "call %s(", mc_method((Compiler *)c, &c->scopes[in->u.call.mi]));
          if (in->a >= 0) buf_printf(b, "v%d%s", in->a, in->nargs ? ", " : "");
          for (int k = 0; k < in->nargs; k++) buf_printf(b, "%sv%d", k ? ", " : "", in->args[k]);
          buf_puts(b, ")");
          break;
        case LIR_CALL_OP: {
          const BuiltinOp *row = in->u.bop.row;
          buf_printf(b, "call_op %s.%s%s(v%d",
                     ty_name(fn->vals[in->a].repr.as_ty),
                     row && row->name ? row->name : "?",
                     in->u.bop.opt ? "_opt" : "", in->a);
          if (in->b >= 0) buf_printf(b, ", v%d", in->b);
          buf_puts(b, ")");
          break;
        }
        case LIR_OBJ_NEW:
          buf_printf(b, "obj_new %s(", c->classes[in->u.obj_new.cid].c_name);
          for (int k = 0; k < in->nargs; k++) buf_printf(b, "%sv%d", k ? ", " : "", in->args[k]);
          buf_puts(b, ")");
          break;
        case LIR_LOOP_POLL:
          buf_puts(b, "loop_poll");
          break;
      }
      buf_puts(b, "\n");
    }
    buf_puts(b, "    ");
    switch (bb->term.kind) {
      case LIR_TERM_NONE:     buf_puts(b, "<unterminated>\n"); break;
      case LIR_TERM_JMP:      buf_puts(b, "jmp "); lir_dump_edge(&bb->term.edge, b); buf_puts(b, "\n"); break;
      case LIR_TERM_BRANCH:
        buf_printf(b, "br v%d ? ", bb->term.cond);
        lir_dump_edge(&bb->term.edge, b);
        buf_puts(b, " : ");
        lir_dump_edge(&bb->term.else_edge, b);
        buf_puts(b, "\n");
        break;
      case LIR_TERM_SWITCH:
        buf_printf(b, "switch v%d [", bb->term.cond);
        for (int k = 0; k < bb->term.ncases; k++) {
          buf_printf(b, "%s%lld => ", k ? ", " : "", bb->term.cases[k].key);
          lir_dump_edge(&bb->term.cases[k].edge, b);
        }
        buf_printf(b, "%sdefault => ", bb->term.ncases ? ", " : "");
        lir_dump_edge(&bb->term.edge, b);
        buf_puts(b, "]\n");
        break;
      case LIR_TERM_RET:         buf_printf(b, "ret v%d\n", bb->term.ret_val); break;
      case LIR_TERM_RET_VOID:    buf_puts(b, "ret\n"); break;
      case LIR_TERM_UNREACHABLE: buf_puts(b, "unreachable\n"); break;
    }
  }
}
