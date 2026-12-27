/* lir.c -- Compiler-free strict-SSA typed CFG LIR core: construction,
   method-local frozen descriptors, pre-simplify structural verifier,
   Cooper-Harvey-Kennedy dominators + strict verifier, unified effect queries,
   managed-only backward-liveness GC rooting, and separated physical frame
   planning with verified intra-block home reuse.
   Links with ONLY types.o (zero compiler/AST/codegen/analyzer objects).
   See docs/internals/lir-design.md. */
#include "lir.h"
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int g_opt_lir = 0;
int g_dump_lir = 0;
int g_lir_trace = 0;
int g_check_lir_effects = 0;
int g_check_lir_verify = 0;

static char *lir_strdup_opt(const char *s) {
  if (!s) return NULL;
  size_t n = strlen(s) + 1;
  char *d = sp_xmalloc(n);
  memcpy(d, s, n);
  return d;
}

LirFunc *lir_func_new(Scope *s, ScopeAbi abi, int nlocals) {
  LirFunc *fn = sp_xcalloc(1, sizeof *fn);
  fn->scope = s;
  fn->abi = abi;
  fn->nlocals = nlocals > 0 ? nlocals : 0;
  if (fn->nlocals > 0) fn->local_c_names = sp_xcalloc((size_t)fn->nlocals, sizeof(char *));
  return fn;
}

void lir_set_local_cname(LirFunc *fn, int idx, const char *c_name) {
  if (!fn || idx < 0 || idx >= fn->nlocals) return;
  free(fn->local_c_names[idx]);
  fn->local_c_names[idx] = lir_strdup_opt(c_name);
}

int lir_add_slot(LirFunc *fn, const LirSlotDesc *desc) {
  for (int i = 0; i < fn->nslots; i++) {
    const LirSlotDesc *s = &fn->slots[i];
    if (s->kind != desc->kind) continue;
    if (s->kind == HK_CONST) {
      if (s->c_name && desc->c_name && strcmp(s->c_name, desc->c_name) == 0 &&
          ((!s->debug_name && !desc->debug_name) ||
           (s->debug_name && desc->debug_name && strcmp(s->debug_name, desc->debug_name) == 0)) &&
          ((!s->const_init_guard && !desc->const_init_guard) ||
           (s->const_init_guard && desc->const_init_guard && strcmp(s->const_init_guard, desc->const_init_guard) == 0)) &&
          ((!s->const_set_flag && !desc->const_set_flag) ||
           (s->const_set_flag && desc->const_set_flag && strcmp(s->const_set_flag, desc->const_set_flag) == 0)))
        return i;
      continue;
    }
    if (s->cid == desc->cid && s->idx == desc->idx && s->is_cell == desc->is_cell)
      return i;
  }
  SP_VEC_ENSURE(fn->slots, fn->cap_slots, fn->nslots + 1, 8);
  int id = fn->nslots++;
  LirSlotDesc *d = &fn->slots[id];
  *d = *desc;
  d->c_name = lir_strdup_opt(desc->c_name);
  d->frozen_guard = lir_strdup_opt(desc->frozen_guard);
  d->ivar_mark = lir_strdup_opt(desc->ivar_mark);
  d->gvar_def_flag = lir_strdup_opt(desc->gvar_def_flag);
  d->const_init_guard = lir_strdup_opt(desc->const_init_guard);
  d->const_set_flag = lir_strdup_opt(desc->const_set_flag);
  return id;
}

int lir_add_callee(LirFunc *fn, const LirCalleeDesc *desc) {
  for (int i = 0; i < fn->ncallees; i++) {
    if (fn->callees[i].mi == desc->mi && fn->callees[i].self_cls_id == desc->self_cls_id) return i;
  }
  SP_VEC_ENSURE(fn->callees, fn->cap_callees, fn->ncallees + 1, 4);
  int id = fn->ncallees++;
  LirCalleeDesc *d = &fn->callees[id];
  *d = *desc;
  d->c_name = lir_strdup_opt(desc->c_name);
  if (desc->nparams > 0 && desc->param_reprs) {
    d->param_reprs = sp_xmalloc(sizeof(Repr) * (size_t)desc->nparams);
    memcpy(d->param_reprs, desc->param_reprs, sizeof(Repr) * (size_t)desc->nparams);
  }
  else {
    d->param_reprs = NULL;
  }
  return id;
}

int lir_add_ctor(LirFunc *fn, const LirCtorDesc *desc) {
  for (int i = 0; i < fn->nctors; i++) {
    if (fn->ctors[i].cid == desc->cid && fn->ctors[i].initm == desc->initm) return i;
  }
  SP_VEC_ENSURE(fn->ctors, fn->cap_ctors, fn->nctors + 1, 4);
  int id = fn->nctors++;
  LirCtorDesc *d = &fn->ctors[id];
  *d = *desc;
  d->c_name = lir_strdup_opt(desc->c_name);
  if (desc->nparams > 0 && desc->param_reprs) {
    d->param_reprs = sp_xmalloc(sizeof(Repr) * (size_t)desc->nparams);
    memcpy(d->param_reprs, desc->param_reprs, sizeof(Repr) * (size_t)desc->nparams);
  }
  else {
    d->param_reprs = NULL;
  }
  return id;
}

int lir_add_field(LirFunc *fn, const LirFieldDesc *desc) {
  for (int i = 0; i < fn->nfields; i++) {
    const LirFieldDesc *f = &fn->fields[i];
    if (f->recv_cid == desc->recv_cid &&
        f->ivar_idx == desc->ivar_idx &&
        f->check_frozen == desc->check_frozen &&
        f->has_dyn_cls == desc->has_dyn_cls &&
        f->is_opt == desc->is_opt &&
        f->ivar_nilbit_idx == desc->ivar_nilbit_idx &&
        ((!f->c_field && !desc->c_field) ||
         (f->c_field && desc->c_field && strcmp(f->c_field, desc->c_field) == 0)) &&
        ((!f->c_mark_field && !desc->c_mark_field) ||
         (f->c_mark_field && desc->c_mark_field && strcmp(f->c_mark_field, desc->c_mark_field) == 0)))
      return i;
  }
  SP_VEC_ENSURE(fn->fields, fn->cap_fields, fn->nfields + 1, 4);
  int id = fn->nfields++;
  LirFieldDesc *d = &fn->fields[id];
  *d = *desc;
  d->c_field = lir_strdup_opt(desc->c_field);
  d->c_mark_field = lir_strdup_opt(desc->c_mark_field);
  return id;
}

const char *lir_intern_owned_str(LirFunc *fn, const char *s, size_t len) {
  SP_VEC_ENSURE(fn->owned_strs, fn->cap_owned_strs, fn->nowned_strs + 1, 4);
  char *cp = sp_xmalloc(len + 1);
  if (len > 0 && s) memcpy(cp, s, len);
  cp[len] = '\0';
  fn->owned_strs[fn->nowned_strs++] = cp;
  return cp;
}

static void lir_edge_free(LirEdge *e) {
  free(e->args);
  e->args = NULL;
  e->nargs = 0;
  e->target = -1;
}

static void lir_free_block_contents(LirBlock *bb) {
  free(bb->params);
  for (int j = 0; j < bb->ninsts; j++) {
    free(bb->insts[j].args);
    if (bb->insts[j].op == LIR_POLY_CASE_INT) free(bb->insts[j].u.poly_case.keys);
  }
  free(bb->insts);
  lir_edge_free(&bb->term.edge);
  lir_edge_free(&bb->term.else_edge);
  for (int k = 0; k < bb->term.ncases; k++) lir_edge_free(&bb->term.cases[k].edge);
  free(bb->term.cases);
  free(bb->term.args);
}

void lir_func_free(LirFunc *fn) {
  if (!fn) return;
  for (int i = 0; i < fn->nlocals; i++) free(fn->local_c_names[i]);
  free(fn->local_c_names);
  free(fn->local_needs_root);
  for (int i = 0; i < fn->nslots; i++) {
    free(fn->slots[i].c_name);
    free(fn->slots[i].frozen_guard);
    free(fn->slots[i].ivar_mark);
    free(fn->slots[i].gvar_def_flag);
    free(fn->slots[i].const_init_guard);
    free(fn->slots[i].const_set_flag);
  }
  free(fn->slots);
  for (int i = 0; i < fn->ncallees; i++) {
    free(fn->callees[i].c_name);
    free(fn->callees[i].param_reprs);
  }
  free(fn->callees);
  for (int i = 0; i < fn->nctors; i++) {
    free(fn->ctors[i].c_name);
    free(fn->ctors[i].param_reprs);
  }
  free(fn->ctors);
  for (int i = 0; i < fn->nfields; i++) {
    free(fn->fields[i].c_field);
    free(fn->fields[i].c_mark_field);
  }
  free(fn->fields);
  for (int i = 0; i < fn->nblocks; i++) lir_free_block_contents(&fn->blocks[i]);
  free(fn->blocks);
  free(fn->vals);
  for (int i = 0; i < fn->nowned_strs; i++) free(fn->owned_strs[i]);
  free(fn->owned_strs);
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

LirGcKind lir_gc_kind_for(Repr r) {
  if (r.kind == RK_BOXED || r.as_ty == TY_POLY) return LIR_GC_RBVAL;
  if (r.kind == RK_OPT || r.kind == RK_SCALAR || r.kind == RK_NONE) return LIR_GC_NONE;
  if (r.kind == RK_VOBJ) return LIR_GC_VOBJ;
  if (r.as_ty == TY_STRING) return LIR_GC_PTR;
  if (r.as_ty == TY_STR_RANGE) return LIR_GC_SRANGE;
  const TyTraits *tr = ty_traits_of(r.as_ty);
  if (tr ? tr->needs_root : (ty_is_object(r.as_ty) || ty_is_obj_array(r.as_ty)))
    return LIR_GC_PTR;
  return LIR_GC_NONE;
}

int lir_new_val(LirFunc *fn, Repr repr) {
  SP_VEC_ENSURE(fn->vals, fn->cap_vals, fn->nvals + 1, 16);
  int id = fn->nvals++;
  LirVal *v = &fn->vals[id];
  memset(v, 0, sizeof *v);
  v->id = id;
  v->repr = repr;
  v->gc_kind = (unsigned char)lir_gc_kind_for(repr);
  v->alias_slot = -1;
  return id;
}

int lir_block_add_param(LirFunc *fn, int bb_id, Repr repr) {
  int vid = lir_new_val(fn, repr);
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
  if (op == LIR_LOAD_SLOT || op == LIR_STORE_SLOT) in->u.slot_id = -1;
  else if (op == LIR_CALL_DIRECT) in->u.call.callee_id = -1;
  else if (op == LIR_OBJ_NEW) in->u.ctor_id = -1;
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

void lir_term_set_args(LirTerm *t, const int *args, int nargs) {
  free(t->args);
  t->args = NULL;
  t->nargs = 0;
  if (nargs <= 0) return;
  t->args = sp_xmalloc(sizeof *t->args * (size_t)nargs);
  memcpy(t->args, args, sizeof *t->args * (size_t)nargs);
  t->nargs = nargs;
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

/* ---- Table-Driven Runtime Helper Contract (LIR_RT_CALL) ---- */

static const LirRtOpSpec lir_rt_ops[LIR_RT_COUNT] = {
  [LIR_RT_PUTCHAR] = {
    "putchar", "putchar", 1, { LIR_RT_ARG_INT }, LIR_RT_ARG_NONE, 1,
    0, 0, 0, 0, 0, 0
  },
  [LIR_RT_PUTS_POLY] = {
    "poly_puts", "sp_poly_puts", 1, { LIR_RT_ARG_BOXED }, LIR_RT_ARG_NONE, 1,
    1, 1, LIR_PROT_A, 1, 1, 1
  },
  [LIR_RT_P_POLY] = {
    "p_poly", NULL, 1, { LIR_RT_ARG_BOXED }, LIR_RT_ARG_NONE, 1,
    1, 1, LIR_PROT_A, 1, 1, 1
  },
  [LIR_RT_P_POLY_FLUSH] = {
    "p_poly_flush", NULL, 1, { LIR_RT_ARG_BOXED }, LIR_RT_ARG_NONE, 1,
    1, 1, LIR_PROT_A, 1, 1, 1
  },
  [LIR_RT_PRINT_POLY] = {
    "poly_print", "sp_poly_print", 1, { LIR_RT_ARG_BOXED }, LIR_RT_ARG_NONE, 1,
    1, 1, LIR_PROT_A, 1, 1, 1
  },
  [LIR_RT_FIBER_YIELD] = {
    "fiber_yield", "sp_Fiber_yield", 1, { LIR_RT_ARG_BOXED }, LIR_RT_ARG_BOXED, 1,
    1, 1, LIR_PROT_A, 1, 1, 1
  },
  [LIR_RT_ARGV_STR] = {
    "argv_str", "sp_get_ARGV", 0, { 0 }, LIR_RT_ARG_STR_ARRAY, 0,
    1, 0, 0, 0, 0, 1
  },
  [LIR_RT_ARGV_POLY] = {
    "argv_poly", "sp_get_ARGV_poly", 0, { 0 }, LIR_RT_ARG_POLY_ARRAY, 0,
    1, 0, 0, 0, 0, 1
  },
  [LIR_RT_MASSIGN_GET] = {
    "massign_get", "sp_poly_massign_get", 2, { LIR_RT_ARG_BOXED, LIR_RT_ARG_INT }, LIR_RT_ARG_BOXED, 0,
    1, 1, LIR_PROT_A, 1, 0, 1
  },
  [LIR_RT_INT_ARR_SPLICE] = {
    "int_arr_splice", "sp_IntArray_splice_poly", 4,
    { LIR_RT_ARG_INT_ARRAY, LIR_RT_ARG_INT, LIR_RT_ARG_INT, LIR_RT_ARG_BOXED }, LIR_RT_ARG_NONE, 1,
    1, 1, LIR_PROT_A | LIR_PROT_ARGS, 1, 1, 1
  },
  [LIR_RT_POLY_ARR_SPLICE] = {
    "poly_arr_splice", "sp_PolyArray_splice", 4,
    { LIR_RT_ARG_POLY_ARRAY, LIR_RT_ARG_INT, LIR_RT_ARG_INT, LIR_RT_ARG_BOXED }, LIR_RT_ARG_NONE, 1,
    1, 1, LIR_PROT_A | LIR_PROT_ARGS, 1, 1, 1
  },
  /* sp_poly_index_int, sp_poly_index_oint, and sp_poly_arr_get_hash root
     their receiver on their cold allocating/method-call paths internally. */
  [LIR_RT_POLY_IDX_INT] = {
    "poly_index_int", "sp_poly_index_int", 2, { LIR_RT_ARG_BOXED, LIR_RT_ARG_INT }, LIR_RT_ARG_INT, 0,
    1, 1, 0, 1, 1, 1
  },
  [LIR_RT_POLY_IDX_OINT] = {
    "poly_index_oint", "sp_poly_index_oint", 2, { LIR_RT_ARG_BOXED, LIR_RT_ARG_INT }, LIR_RT_ARG_OINT, 0,
    1, 1, 0, 1, 1, 1
  },
  [LIR_RT_POLY_ARR_GET_AON] = {
    "poly_arr_get_aon", "sp_poly_arr_get_aon", 2, { LIR_RT_ARG_BOXED, LIR_RT_ARG_INT }, LIR_RT_ARG_BOXED, 0,
    1, 1, LIR_PROT_A, 1, 1, 0
  },
  [LIR_RT_POLY_ARR_GET_HASH] = {
    "poly_arr_get_hash", "sp_poly_arr_get_hash", 2, { LIR_RT_ARG_BOXED, LIR_RT_ARG_INT }, LIR_RT_ARG_BOXED, 0,
    1, 1, 0, 1, 1, 1
  },
  [LIR_RT_POLY_GET_SYM] = {
    "poly_get_sym", "sp_poly_get_sym", 2, { LIR_RT_ARG_BOXED, LIR_RT_ARG_SYM_NN }, LIR_RT_ARG_BOXED, 0,
    1, 1, LIR_PROT_A, 1, 1, 1
  },
  [LIR_RT_POLY_IDX_POLY] = {
    "poly_index_poly", "sp_poly_index_poly", 2, { LIR_RT_ARG_BOXED, LIR_RT_ARG_BOXED }, LIR_RT_ARG_BOXED, 0,
    1, 1, LIR_PROT_A | LIR_PROT_B, 1, 1, 1
  },
  [LIR_RT_POLY_ASET_INT] = {
    "poly_aset_int", "sp_poly_arr_widen_and_set", 3,
    { LIR_RT_ARG_BOXED, LIR_RT_ARG_INT, LIR_RT_ARG_BOXED }, LIR_RT_ARG_BOXED, 0,
    1, 1, LIR_PROT_A | LIR_PROT_C, 1, 1, 1
  },
  [LIR_RT_POLY_ASET_POLY] = {
    "poly_aset_poly", "sp_poly_aset_back", 3,
    { LIR_RT_ARG_BOXED, LIR_RT_ARG_BOXED, LIR_RT_ARG_BOXED }, LIR_RT_ARG_BOXED, 0,
    1, 1, LIR_PROT_A | LIR_PROT_B | LIR_PROT_C, 1, 1, 1
  },
  [LIR_RT_POLY_SET_POLY] = {
    "poly_set_poly", "sp_poly_set_poly", 3,
    { LIR_RT_ARG_BOXED, LIR_RT_ARG_BOXED, LIR_RT_ARG_BOXED }, LIR_RT_ARG_BOXED, 1,
    1, 1, LIR_PROT_A | LIR_PROT_B | LIR_PROT_C, 1, 1, 1
  },
  [LIR_RT_POLY_INTEGER] = {
    "poly_Integer", "sp_poly_Integer", 1, { LIR_RT_ARG_BOXED }, LIR_RT_ARG_INT, 0,
    1, 1, LIR_PROT_A, 1, 1, 1
  },
  [LIR_RT_POLY_FLOAT] = {
    "poly_Float", "sp_poly_Float", 1, { LIR_RT_ARG_BOXED }, LIR_RT_ARG_FLOAT, 0,
    1, 1, LIR_PROT_A, 1, 1, 1
  },
  [LIR_RT_STR_TO_I_STRICT] = {
    "str_to_i_strict", "sp_str_to_i_strict", 1, { LIR_RT_ARG_STR_CSTR }, LIR_RT_ARG_INT, 0,
    1, 1, LIR_PROT_A, 0, 0, 1
  },
  [LIR_RT_STR_TO_F_STRICT] = {
    "str_to_f_strict", "sp_str_to_f_strict", 1, { LIR_RT_ARG_STR_CSTR }, LIR_RT_ARG_FLOAT, 0,
    1, 1, LIR_PROT_A, 0, 0, 1
  },
  [LIR_RT_FLO_DOMAIN_CK] = {
    "flo_domain_ck", "sp_poly_flo_domain_ck", 1, { LIR_RT_ARG_FLOAT }, LIR_RT_ARG_NONE, 1,
    1, 1, 0, 1, 0, 0
  },
  [LIR_RT_FLOAT_FIT_I] = {
    "float_fit_i", "sp_float_fit_i", 1, { LIR_RT_ARG_FLOAT }, LIR_RT_ARG_INT, 0,
    1, 1, 0, 1, 0, 0
  },
  [LIR_RT_EXC_RESULT] = {
    "exc_result", "sp_poly_exc_result", 1, { LIR_RT_ARG_BOXED }, LIR_RT_ARG_BOXED, 0,
    0, 0, 0, 1, 0, 0
  },
  [LIR_RT_IS_CLASS_VAL] = {
    "is_class_val", NULL, 1, { LIR_RT_ARG_BOXED }, LIR_RT_ARG_BOOL, 0,
    0, 0, 0, 1, 0, 0
  },
  [LIR_RT_CLASS_VAL_ID] = {
    "class_val_id", NULL, 1, { LIR_RT_ARG_BOXED }, LIR_RT_ARG_INT, 0,
    1, 0, LIR_PROT_A, 1, 0, 0
  },
  [LIR_RT_BUILTIN_HASH_AREF1] = {
    "builtin_hash_aref1", NULL, 1, { LIR_RT_ARG_BOXED }, LIR_RT_ARG_BOXED, 0,
    1, 1, LIR_PROT_A, 1, 1, 1
  }
};

const LirRtOpSpec *lir_rt_op_spec(LirRtOp op) {
  if (op <= LIR_RT_NONE || op >= LIR_RT_COUNT) return NULL;
  return &lir_rt_ops[op];
}

static int lir_rt_type_ok(const LirVal *v, LirRtType t) {
  if (!v) return 0;
  switch (t) {
    case LIR_RT_ARG_BOXED:      return v->repr.kind == RK_BOXED;
    case LIR_RT_ARG_INT:        return v->repr.kind == RK_SCALAR && v->repr.as_ty == TY_INT;
    case LIR_RT_ARG_FLOAT:      return v->repr.kind == RK_SCALAR && v->repr.as_ty == TY_FLOAT;
    case LIR_RT_ARG_SYM_NN:     return v->repr.kind == RK_SCALAR && v->repr.as_ty == TY_SYMBOL && v->non_null;
    case LIR_RT_ARG_STR_CSTR:   return v->repr.kind == RK_PTR && v->repr.as_ty == TY_STRING && v->repr.handle;
    case LIR_RT_ARG_INT_ARRAY:  return v->repr.kind == RK_PTR && v->repr.as_ty == TY_INT_ARRAY;
    case LIR_RT_ARG_POLY_ARRAY: return v->repr.kind == RK_PTR && v->repr.as_ty == TY_POLY_ARRAY;
    case LIR_RT_ARG_STR_ARRAY:  return v->repr.kind == RK_PTR && v->repr.as_ty == TY_STR_ARRAY;
    case LIR_RT_ARG_OINT:       return v->repr.kind == RK_OPT && v->repr.as_ty == TY_INT;
    case LIR_RT_ARG_BOOL:       return v->repr.kind == RK_SCALAR && v->repr.as_ty == TY_BOOL;
    default:                    return 0;
  }
}

/* ---- Unified Per-Instruction Effect & Protected-Operand Contract ---- */

/* Default-conservative allowlist: returns 1 ONLY for BopPrim primitives proved
   never to resize or mutate any Array. Unlisted primitives (including pop,
   shift, reverse!, clear, rotate!, fill, concat, slice!, set, push, fiber
   resume, and any future prim) return 0 => mutates_array = 1. */
static int lir_bop_prim_read_only_arrays(const BuiltinOp *row) {
  if (!row) return 0;
  switch (row->prim) {
    case BP_NEG: case BP_BNOT: case BP_NOT: case BP_NIL_Q:
    case BP_IS_A: case BP_CLASS:
    case BP_ADD: case BP_SUB: case BP_MUL: case BP_DIV: case BP_MOD:
    case BP_BAND: case BP_BOR: case BP_BXOR: case BP_SHL: case BP_SHR:
    case BP_EQ: case BP_NE: case BP_LT: case BP_LE: case BP_GT: case BP_GE:
    case BP_INT_TO_FLOAT: case BP_FLOAT_TO_INT: case BP_INT_BIT: case BP_POW:
    case BP_STR_LEN: case BP_STR_GETBYTE: case BP_STR_SUM:
    case BP_STR_INCLUDE: case BP_STR_START_WITH: case BP_STR_END_WITH:
    case BP_STR_TO_I: case BP_STR_INDEX:
    case BP_ARR_LEN: case BP_ARR_EMPTY: case BP_ARR_FIRST: case BP_ARR_LAST:
    case BP_ARR_GET: case BP_ARR_EQ: case BP_ARR_NE:
    case BP_ARR_MIN: case BP_ARR_MAX: case BP_ARR_INCLUDE:
    case BP_HASH_LEN: case BP_HASH_EMPTY: case BP_HASH_HAS_KEY:
    case BP_RANGE_COVER_POLY: case BP_RANGE_INCLUDE:
      return 1;
    case BP_ZERO_TEMPLATE:
      /* Never assume an Array-receiver template is read-only. */
      return (row->eff_flags & BOP_EFF_NO_GC) &&
             row->recv != BOP_ANY_ARRAY && !ty_is_array(row->recv);
    default:
      return 0;
  }
}

LirEffects lir_inst_effects(const LirFunc *fn, const LirInst *in) {
  /* Default mutates_array = 1 (conservative); only proven read-only ops clear it. */
  LirEffects ef = { 0, 0, 0, 1 };
  switch (in->op) {
    case LIR_CONST_INT:
    case LIR_CONST_FLOAT:
    case LIR_CONST_BOOL:
    case LIR_CONST_NIL:
    case LIR_CONST_SYM:
    case LIR_CONST_CLASS:
    case LIR_LOAD_SELF:
    case LIR_INT_TO_FLOAT:
    case LIR_OPT_WRAP:
    case LIR_IS_NIL:
    case LIR_TRUTHY:
    case LIR_IS_A_CORE:
      ef.mutates_array = 0;
      return ef;
    case LIR_CONST_STR:
      ef.may_gc = in->u.str.frozen ? 0 : 1;
      ef.mutates_array = ef.may_gc;
      return ef;
    case LIR_LOAD_SLOT:
      if (in->u.slot_id >= 0 && in->u.slot_id < fn->nslots &&
          fn->slots[in->u.slot_id].const_init_guard != NULL)
        ef.may_raise = 1;
      ef.mutates_array = 0;
      return ef;
    case LIR_STORE_SLOT: {
      if (in->u.slot_id >= 0 && in->u.slot_id < fn->nslots) {
        const LirSlotDesc *sl = &fn->slots[in->u.slot_id];
        if (sl->kind == HK_IVAR && !sl->skip_wb && sl->frozen_guard != NULL && !in->store_skip_frozen) {
          ef.may_gc = 1;
          ef.may_raise = 1;
        }
      }
      ef.mutates_array = ef.may_gc;
      return ef;
    }
    case LIR_BINOP: {
      if (in->a >= 0 && in->a < fn->nvals && fn->vals[in->a].repr.as_ty == TY_INT) {
        LirBinOp op = in->u.binop;
        if (op == LBIN_ADD || op == LBIN_SUB || op == LBIN_MUL ||
            op == LBIN_DIV || op == LBIN_MOD || op == LBIN_SHL || op == LBIN_SHR)
          ef.may_raise = 1;
      }
      else if (in->a >= 0 && in->a < fn->nvals && fn->vals[in->a].repr.as_ty == TY_FLOAT &&
               in->u.binop == LBIN_MOD) {
        ef.may_raise = 1;
      }
      else if (in->a >= 0 && in->a < fn->nvals && fn->vals[in->a].repr.as_ty == TY_STRING &&
               in->u.binop >= LBIN_LT && in->u.binop <= LBIN_GE) {
        if (!fn->vals[in->a].non_null ||
            (in->b >= 0 && in->b < fn->nvals && !fn->vals[in->b].non_null))
          ef.may_raise = 1;
      }
      ef.mutates_array = 0;
      return ef;
    }
    case LIR_UNOP:
      if (in->u.unop == LUN_NEG && in->a >= 0 && in->a < fn->nvals &&
          fn->vals[in->a].repr.as_ty == TY_INT)
        ef.may_raise = 1;
      ef.mutates_array = 0;
      return ef;
    case LIR_OPT_UNWRAP:
      ef.may_raise = 1;
      ef.mutates_array = 0;
      return ef;
    case LIR_ARRAY_GET:
      if (in->a >= 0 && in->a < fn->nvals && !fn->vals[in->a].non_null)
        ef.may_raise = 1;
      ef.mutates_array = 0;
      return ef;
    case LIR_BOX: {
      if (in->a < 0 || in->a >= fn->nvals) { ef.may_gc = 1; return ef; }
      const Repr sr = fn->vals[in->a].repr;
      if (sr.kind != RK_SCALAR && sr.kind != RK_OPT && sr.kind != RK_BOXED && sr.kind != RK_PTR &&
          !(sr.kind == RK_STRUCT && sr.as_ty == TY_CLASS))
        ef.may_gc = 1;
      ef.mutates_array = ef.may_gc;
      return ef;
    }
    case LIR_UNBOX: {
      TyKind ut = in->u.unbox.ty;
      if (in->u.unbox.arg_int_chk || in->u.unbox.slot_ck) {
        ef.may_gc = 1;
        ef.may_raise = 1;
        ef.protect_mask = LIR_PROT_A;
      }
      else if (ut == TY_BOOL) {
        ef.may_gc = 0;
        ef.may_raise = 0;
        ef.protect_mask = 0;
        ef.mutates_array = 0;
      }
      else if (ut == TY_INT) {
        /* sp_poly_arg_int_obj roots v internally before #to_int; sp_unbox_oint /
           sp_poly_to_i never reuse v after sp_brat_trunc_b. Keep may_gc=1 for
           other live values across the unbox, without forcing a dead operand root. */
        ef.may_gc = 1;
        ef.may_raise = 1;
        ef.protect_mask = 0;
      }
      else {
        ef.may_gc = 1;
        ef.may_raise = 1;
        ef.protect_mask = LIR_PROT_A;
      }
      return ef;
    }
    case LIR_TO_S:
      ef.may_gc = 1;
      ef.may_raise = 1;
      ef.protect_mask = LIR_PROT_A;
      return ef;
    case LIR_STR_APPEND:
      ef.may_gc = 1;
      ef.may_raise = 1;
      ef.protect_mask = LIR_PROT_A | LIR_PROT_B;
      return ef;
    case LIR_ARRAY_ALLOC:
    case LIR_HASH_ALLOC:
      ef.may_gc = 1;
      return ef;
    case LIR_ARRAY_FILL:
      ef.may_gc = 1;
      ef.may_raise = 1;
      ef.protect_mask = (in->b >= 0) ? LIR_PROT_B : 0;
      return ef;
    case LIR_ARRAY_PUSH:
      ef.may_gc = 1;
      ef.may_raise = 1;
      ef.protect_mask = LIR_PROT_A | LIR_PROT_B;
      return ef;
    case LIR_ARRAY_WIDEN:
      ef.may_gc = 1;
      ef.may_raise = 0;
      ef.protect_mask = LIR_PROT_A;
      return ef;
    case LIR_ARRAY_SET:
      ef.may_gc = 1;
      ef.may_raise = 1;
      ef.protect_mask = LIR_PROT_A | LIR_PROT_B | LIR_PROT_C;
      return ef;
    case LIR_HASH_GET: {
      int poly = (in->a >= 0 && in->a < fn->nvals && fn->vals[in->a].repr.as_ty == TY_POLY_POLY_HASH);
      ef.may_gc = 1;
      ef.may_raise = (poly || (in->a >= 0 && in->a < fn->nvals && !fn->vals[in->a].non_null)) ? 1 : 0;
      ef.protect_mask = LIR_PROT_A | LIR_PROT_B;
      return ef;
    }
    case LIR_HASH_SET:
      ef.may_gc = 1;
      ef.may_raise = 1;
      ef.protect_mask = LIR_PROT_A | LIR_PROT_B | LIR_PROT_C;
      return ef;
    case LIR_HASH_HAS_KEY: {
      int poly = (in->a >= 0 && in->a < fn->nvals && fn->vals[in->a].repr.as_ty == TY_POLY_POLY_HASH);
      ef.may_gc = poly ? 1 : 0;
      ef.may_raise = (poly || (in->a >= 0 && in->a < fn->nvals && !fn->vals[in->a].non_null)) ? 1 : 0;
      ef.protect_mask = poly ? (LIR_PROT_A | LIR_PROT_B) : 0;
      ef.mutates_array = ef.may_gc;
      return ef;
    }
    case LIR_CALL_OP: {
      const BuiltinOp *row = in->u.bop.row;
      if (!row) { ef.may_gc = 1; ef.may_raise = 1; return ef; }
      if (row->prim == BP_ARR_EQ || row->prim == BP_ARR_NE) {
        int poly = (in->a >= 0 && in->a < fn->nvals && fn->vals[in->a].repr.as_ty == TY_POLY_ARRAY);
        ef.may_gc = poly ? 1 : 0;
        ef.may_raise = poly ? 1 : 0;
        ef.protect_mask = poly ? (LIR_PROT_A | LIR_PROT_B) : 0;
        ef.mutates_array = ef.may_gc;
        return ef;
      }
      int wraps_fresh = (row->prim == BP_ZERO_TEMPLATE && row->result == TY_STRING &&
                         !(row->flags & BOPF_RET_HANDLE));
      ef.may_gc = ((row->eff_flags & BOP_EFF_NO_GC) && !wraps_fresh) ? 0 : 1;
      ef.may_raise = (row->prim == BP_ARR_DUP) ? 0 :
                     (!(row->flags & BOPF_NO_RAISE) ||
                      (in->a >= 0 && in->a < fn->nvals && !fn->vals[in->a].non_null) ||
                      ((row->prim == BP_STR_INCLUDE || row->prim == BP_STR_START_WITH ||
                        row->prim == BP_STR_END_WITH ||
                        row->prim == BP_STR_SPLIT || row->prim == BP_STR_INDEX ||
                        row->prim == BP_STR_GSUB2) &&
                       in->b >= 0 && in->b < fn->nvals && !fn->vals[in->b].non_null) ||
                      (row->prim == BP_STR_GSUB2 &&
                       in->c_op >= 0 && in->c_op < fn->nvals && !fn->vals[in->c_op].non_null)) ? 1 : 0;
      if (row->eff_flags & BOP_EFF_PROTECT_RECV) ef.protect_mask |= LIR_PROT_A;
      if (row->eff_flags & BOP_EFF_PROTECT_ARG0) ef.protect_mask |= LIR_PROT_B;
      if (row->prim == BP_STR_GSUB2 && in->c_op >= 0) ef.protect_mask |= LIR_PROT_C;
      ef.mutates_array = (!ef.may_gc && lir_bop_prim_read_only_arrays(row)) ? 0 : 1;
      return ef;
    }
    case LIR_CALL_MATH:
      ef.may_gc = 0;
      ef.may_raise = in->u.math.may_raise ? 1 : 0;
      ef.mutates_array = 0;
      return ef;
    case LIR_RT_CALL: {
      const LirRtOpSpec *sp = lir_rt_op_spec(in->u.rt_op);
      if (!sp) { ef.may_gc = 1; ef.may_raise = 1; return ef; }
      ef.may_gc = sp->may_gc;
      ef.may_raise = sp->may_raise;
      ef.protect_mask = sp->protect_mask;
      ef.mutates_array = (sp->mutates_arr || sp->may_gc) ? 1 : 0;
      return ef;
    }
    case LIR_CLASS_OF:
      ef.mutates_array = 0;
      return ef;
    case LIR_POLY_SLICE2:
      ef.may_gc = 1;
      ef.may_raise = 1;
      ef.protect_mask = in->u.i ? (LIR_PROT_A | LIR_PROT_B | LIR_PROT_C) : LIR_PROT_A;
      return ef;
    case LIR_POLY_CASE_INT:
      ef.may_gc = 1;
      ef.may_raise = 1;
      ef.protect_mask = LIR_PROT_A;
      return ef;
    case LIR_RANGE_NEW:
      ef.mutates_array = 0;
      return ef;
    case LIR_CALL_DIRECT: {
      const LirCalleeDesc *cd = (in->u.call.callee_id >= 0 && in->u.call.callee_id < fn->ncallees)
                                  ? &fn->callees[in->u.call.callee_id] : NULL;
      int mgc = (cd && cd->no_gc) ? 0 : 1;
      ef.may_gc = (unsigned char)mgc;
      ef.may_raise = 1;
      ef.protect_mask = mgc ? (LIR_PROT_A | LIR_PROT_ARGS) : 0;
      return ef;
    }
    case LIR_PROC_CALL:
      ef.may_gc = 1;
      ef.may_raise = 1;
      ef.protect_mask = LIR_PROT_A | LIR_PROT_ARGS;
      return ef;
    case LIR_OBJ_NEW:
      ef.may_gc = 1;
      ef.may_raise = 1;
      ef.protect_mask = LIR_PROT_ARGS;
      return ef;
    case LIR_CLASS_PRESENT_CHK:
      ef.may_raise = 1;
      ef.mutates_array = 0;
      return ef;
    case LIR_OBJ_CLS_ID:
      if (in->a >= 0 && in->a < fn->nvals && fn->vals[in->a].repr.kind == RK_PTR &&
          !fn->vals[in->a].non_null && in->u.nil_msg != NULL)
        ef.may_raise = 1;
      ef.mutates_array = 0;
      return ef;
    case LIR_OBJ_CAST:
      ef.mutates_array = 0;
      return ef;
    case LIR_PTR_EQ:
      if (in->a >= 0 && in->a < fn->nvals && fn->vals[in->a].repr.kind == RK_BOXED) {
        ef.may_gc = 1;
        ef.protect_mask = LIR_PROT_A | LIR_PROT_B;
      }
      ef.mutates_array = ef.may_gc;
      return ef;
    case LIR_OBJ_FIELD_GET:
      if (in->a >= 0 && in->a < fn->nvals && !fn->vals[in->a].non_null)
        ef.may_raise = 1;
      ef.mutates_array = 0;
      return ef;
    case LIR_OBJ_FIELD_SET: {
      int fz = (in->u.field.field_id >= 0 && in->u.field.field_id < fn->nfields &&
                fn->fields[in->u.field.field_id].check_frozen);
      ef.may_gc = fz ? 1 : 0;
      ef.may_raise = (fz || (in->a >= 0 && in->a < fn->nvals && !fn->vals[in->a].non_null)) ? 1 : 0;
      ef.protect_mask = fz ? (LIR_PROT_A | LIR_PROT_B) : 0;
      return ef;
    }
    case LIR_LOOP_POLL:
      ef.may_gc = in->u.poll_flags != 0;
      ef.may_raise = in->u.poll_flags != 0;
      ef.mutates_array = ef.may_gc;
      return ef;
    case LIR_EXC_POP:
    case LIR_EXC_LAND:
    case LIR_EXC_MATCH_STD:
    case LIR_EXC_RESCUE_EXIT:
    case LIR_ENSURE_ENTER:
    case LIR_ENSURE_EXIT:
      ef.mutates_array = 0;
      return ef;
    case LIR_EXC_RESCUE_ENTER:
    case LIR_EXC_SAVE:
      ef.may_gc = 1;
      return ef;
  }
  ef.may_gc = 1;
  ef.may_raise = 1;
  return ef;
}

int lir_inst_may_gc(const LirFunc *fn, const LirInst *in) {
  return lir_inst_effects(fn, in).may_gc;
}

/* ---- CFG Simplification (Jump Threading & Dead Block Compaction) ---- */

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
  /* Compute RPO (Reverse Post-Order) over reachable blocks from bb0 so
     dead blocks are compacted AND branches precede merge/exit blocks (better
     fall-throughs and tighter local-root liveness). */
  int *dfs_b = sp_xmalloc(sizeof(int) * (size_t)nb * 2);
  unsigned char *dfs_st = sp_xmalloc((size_t)nb * 2);
  int *post = sp_xmalloc(sizeof(int) * (size_t)nb);
  int sp = 0, npost = 0;
  reach[0] = 1;
  dfs_b[sp] = 0; dfs_st[sp] = 0; sp++;
  while (sp > 0) {
    int bi = dfs_b[--sp];
    unsigned char st = dfs_st[sp];
    if (st) {
      post[npost++] = bi;
      continue;
    }
    dfs_b[sp] = bi; dfs_st[sp] = 1; sp++;
    const LirBlock *bb = &fn->blocks[bi];
    const LirTerm *t = &bb->term;
    /* Push preferred-first successors earlier so they pop later and end up
       earlier in RPO (reverse of post-order). */
    if (t->kind == LIR_TERM_JMP) {
      int d = t->edge.target;
      if (d >= 0 && d < nb && !reach[d]) { reach[d] = 1; dfs_b[sp] = d; dfs_st[sp] = 0; sp++; }
    }
    else if (t->kind == LIR_TERM_BRANCH || t->kind == LIR_TERM_TRY) {
      int d1 = t->edge.target, d2 = t->else_edge.target;
      if (d1 >= 0 && d1 < nb && !reach[d1]) { reach[d1] = 1; dfs_b[sp] = d1; dfs_st[sp] = 0; sp++; }
      if (d2 >= 0 && d2 < nb && !reach[d2]) { reach[d2] = 1; dfs_b[sp] = d2; dfs_st[sp] = 0; sp++; }
    }
    else if (t->kind == LIR_TERM_SWITCH) {
      for (int k = 0; k < t->ncases; k++) {
        int dc = t->cases[k].edge.target;
        if (dc >= 0 && dc < nb && !reach[dc]) { reach[dc] = 1; dfs_b[sp] = dc; dfs_st[sp] = 0; sp++; }
      }
      int dd = t->edge.target;
      if (dd >= 0 && dd < nb && !reach[dd]) { reach[dd] = 1; dfs_b[sp] = dd; dfs_st[sp] = 0; sp++; }
    }
    if (bb->unwind_bb >= 0 && bb->unwind_bb < nb && !reach[bb->unwind_bb]) {
      reach[bb->unwind_bb] = 1;
      dfs_b[sp] = bb->unwind_bb; dfs_st[sp] = 0; sp++;
    }
  }

  int *remap = sp_xmalloc(sizeof(int) * (size_t)nb);
  for (int bi = 0; bi < nb; bi++) remap[bi] = -1;
  int new_nb = npost;
  for (int k = 0; k < npost; k++) remap[post[npost - 1 - k]] = k;

  int order_changed = (new_nb != nb);
  for (int bi = 0; bi < nb && !order_changed; bi++)
    if (remap[bi] != bi) order_changed = 1;

  if (order_changed) {
    LirBlock *nb_arr = sp_xmalloc(sizeof(LirBlock) * (size_t)(new_nb > 0 ? new_nb : 1));
    for (int bi = 0; bi < nb; bi++) {
      if (!reach[bi]) {
        lir_free_block_contents(&fn->blocks[bi]);
        continue;
      }
      nb_arr[remap[bi]] = fn->blocks[bi];
    }
    memcpy(fn->blocks, nb_arr, sizeof(LirBlock) * (size_t)new_nb);
    free(nb_arr);
    for (int ni = 0; ni < new_nb; ni++) {
      LirBlock *bb = &fn->blocks[ni];
      bb->id = ni;
      if (bb->unwind_bb >= 0) bb->unwind_bb = lir_remap_bb(remap, nb, bb->unwind_bb);
      LirTerm *t = &bb->term;
      if (t->kind == LIR_TERM_JMP) t->edge.target = lir_remap_bb(remap, nb, t->edge.target);
      else if (t->kind == LIR_TERM_BRANCH || t->kind == LIR_TERM_TRY) {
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

  free(post);
  free(dfs_st);
  free(dfs_b);
  free(remap);
  free(work);
  free(reach);
}

/* ---- Pre-Simplify Structural Verifier & Full SSA/Type/Proof Verifier ---- */

static int lir_repr_compat(Repr a, Repr b) {
  if (a.kind != b.kind) return 0;
  if (a.kind == RK_BOXED) return 1;
  return a.as_ty == b.as_ty;
}

static const char *lir_verify_edge_structure(const LirFunc *fn, const LirEdge *e) {
  if (e->target <= 0 || e->target >= fn->nblocks) return "edge target out of range";
  if (e->nargs < 0 || e->nargs != fn->blocks[e->target].nparams) return "edge argument count mismatch";
  for (int i = 0; i < e->nargs; i++) {
    int av = e->args[i];
    if (av < 0 || av >= fn->nvals) return "edge argument out of range";
  }
  return NULL;
}

/* Lightweight structural check safe before CFG simplification (permits dead
   blocks, checks block/value/edge/operand indices and unique SSA definitions). */
const char *lir_verify_structure(const LirFunc *fn) {
  if (!fn || fn->nblocks <= 0) return "empty function";
  if (fn->blocks[0].nparams != 0) return "entry block has parameters";
  unsigned char *def_seen = fn->nvals > 0 ? sp_xcalloc((size_t)fn->nvals, 1) : NULL;
  const char *err = NULL;

  for (int bi = 0; bi < fn->nblocks && !err; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    if (bb->id != bi) { err = "block id mismatch"; break; }
    if (bb->nparams < 0 || bb->ninsts < 0) { err = "negative block counts"; break; }
    if (bb->unwind_bb != -1 && (bb->unwind_bb <= 0 || bb->unwind_bb >= fn->nblocks || fn->blocks[bb->unwind_bb].nparams != 0)) {
      err = "invalid unwind_bb";
      break;
    }
    for (int pi = 0; pi < bb->nparams; pi++) {
      int pv = bb->params[pi];
      if (pv < 0 || pv >= fn->nvals) { err = "block param out of range"; break; }
      if (def_seen[pv]) { err = "duplicate SSA definition (param)"; break; }
      def_seen[pv] = 1;
    }
    for (int ii = 0; ii < bb->ninsts && !err; ii++) {
      const LirInst *in = &bb->insts[ii];
      if (in->dst >= 0) {
        if (in->dst >= fn->nvals) { err = "instruction dst out of range"; break; }
        if (def_seen[in->dst]) { err = "duplicate SSA definition (inst)"; break; }
        def_seen[in->dst] = 1;
      }
      if (in->a >= fn->nvals || in->a < -1 || in->b >= fn->nvals || in->b < -1 ||
          in->c_op >= fn->nvals || in->c_op < -1 || in->nargs < 0) {
        err = "instruction operand out of range";
        break;
      }
      for (int k = 0; k < in->nargs; k++) {
        if (in->args[k] < 0 || in->args[k] >= fn->nvals) {
          err = "instruction arg out of range";
          break;
        }
      }
    }
    if (err) break;
    const LirTerm *t = &bb->term;
    if (t->kind != LIR_TERM_RAISE_NOMETHOD && t->nargs != 0) {
      err = "unexpected terminator args";
      break;
    }
    switch (t->kind) {
      case LIR_TERM_NONE:
        /* Dead blocks before CFG simplification may be untargeted empty shells;
           entry block must always terminate. */
        if (bi == 0) err = "entry block missing terminator";
        break;
      case LIR_TERM_UNREACHABLE:
      case LIR_TERM_RET_VOID:
        break;
      case LIR_TERM_RET:
        if (t->ret_val < 0 || t->ret_val >= fn->nvals) err = "ret value out of range";
        break;
      case LIR_TERM_RAISE:
      case LIR_TERM_RERAISE:
      case LIR_TERM_ABORT:
        if (t->ret_val < -1 || t->ret_val >= fn->nvals) err = "raise/reraise/abort value out of range";
        break;
      case LIR_TERM_RAISE_NOMETHOD:
        if (t->ret_val < 0 || t->ret_val >= fn->nvals) err = "raise_nomethod value out of range";
        else if (t->nargs < 0 || (t->nargs > 0 && !t->args)) err = "raise_nomethod bad args";
        else {
          for (int k = 0; k < t->nargs && !err; k++)
            if (t->args[k] < 0 || t->args[k] >= fn->nvals) err = "raise_nomethod arg out of range";
        }
        break;
      case LIR_TERM_JMP:
        err = lir_verify_edge_structure(fn, &t->edge);
        break;
      case LIR_TERM_BRANCH:
        if (t->cond < 0 || t->cond >= fn->nvals) err = "branch cond out of range";
        else if ((err = lir_verify_edge_structure(fn, &t->edge)) == NULL)
          err = lir_verify_edge_structure(fn, &t->else_edge);
        break;
      case LIR_TERM_TRY:
        if (t->edge.nargs != 0 || t->else_edge.nargs != 0) err = "try edge must take 0 args";
        else if ((err = lir_verify_edge_structure(fn, &t->edge)) == NULL)
          err = lir_verify_edge_structure(fn, &t->else_edge);
        break;
      case LIR_TERM_SWITCH:
        if (t->cond < 0 || t->cond >= fn->nvals || t->ncases < 0) err = "switch cond out of range";
        else if ((err = lir_verify_edge_structure(fn, &t->edge)) == NULL) {
          for (int k = 0; k < t->ncases && !err; k++)
            err = lir_verify_edge_structure(fn, &t->cases[k].edge);
        }
        break;
      default:
        err = "unknown terminator kind";
        break;
    }
  }
  free(def_seen);
  return err;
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
    if (fn->vals[pv].non_null && !fn->vals[av].non_null)
      return "edge cannot establish non-null parameter";
  }
  return NULL;
}

static int lir_is_supported_array_ty(TyKind t) {
  return t == TY_INT_ARRAY || t == TY_FLOAT_ARRAY || t == TY_STR_ARRAY || t == TY_POLY_ARRAY ||
         ty_is_ptr_array(t);
}

static int lir_is_supported_hash_ty(TyKind t) {
  return t == TY_STR_INT_HASH || t == TY_STR_STR_HASH || t == TY_INT_INT_HASH ||
         t == TY_INT_STR_HASH || t == TY_STR_POLY_HASH || t == TY_POLY_POLY_HASH ||
         t == TY_SYM_POLY_HASH;
}

static TyKind lir_array_elem_ty(TyKind at) {
  if (at == TY_INT_ARRAY) return TY_INT;
  if (at == TY_FLOAT_ARRAY) return TY_FLOAT;
  if (at == TY_STR_ARRAY) return TY_STRING;
  if (at == TY_INT_ARRAY_ARRAY) return TY_INT_ARRAY;
  if (at == TY_FLOAT_ARRAY_ARRAY) return TY_FLOAT_ARRAY;
  if (ty_is_obj_array(at)) return ty_object(ty_obj_array_class(at));
  return TY_POLY;
}

static int lir_elem_repr_ok(Repr r, TyKind et, int allow_opt) {
  if (et == TY_POLY) return r.kind == RK_BOXED;
  if (et == TY_INT || et == TY_FLOAT) {
    if (allow_opt && r.kind == RK_OPT && r.as_ty == et) return 1;
    return r.kind == RK_SCALAR && r.as_ty == et;
  }
  if (et == TY_STRING) return r.kind == RK_PTR && r.as_ty == TY_STRING && r.handle;
  if (et == TY_INT_ARRAY || et == TY_FLOAT_ARRAY || ty_is_object(et))
    return r.kind == RK_PTR && r.as_ty == et;
  return r.as_ty == et;
}

static int lir_hash_key_repr_ok(Repr r, TyKind kt) {
  if (kt == TY_INT) return r.as_ty == TY_INT && r.kind == RK_SCALAR;
  if (kt == TY_SYMBOL) return r.as_ty == TY_SYMBOL && r.kind == RK_SCALAR;
  if (kt == TY_STRING) return r.as_ty == TY_STRING && r.kind == RK_PTR;
  if (kt == TY_POLY) return r.kind == RK_BOXED;
  return 0;
}

static int lir_zero_template_dst_ok(Repr dv_r, TyKind res_ty) {
  if (res_ty == TY_UNKNOWN || (int)res_ty <= 0) return 1;
  if (res_ty == TY_POLY) return dv_r.kind == RK_BOXED;
  if (res_ty == TY_STRING) return dv_r.kind == RK_PTR && dv_r.as_ty == TY_STRING && dv_r.handle;
  if (res_ty == TY_INT || res_ty == TY_FLOAT || res_ty == TY_BOOL || res_ty == TY_SYMBOL)
    return dv_r.kind == RK_SCALAR && dv_r.as_ty == res_ty;
  return dv_r.as_ty == res_ty && dv_r.kind != RK_OPT;
}

static const char *lir_verify_slot(const LirFunc *fn, int slot_id, Repr val_r, int is_write) {
  if (slot_id < 0 || slot_id >= fn->nslots) return "slot descriptor out of range";
  const LirSlotDesc *sl = &fn->slots[slot_id];
  if (sl->idx < 0) return "negative slot index";
  if (sl->const_set_flag && sl->kind != HK_CONST)
    return "const_set_flag invalid for slot";
  if (sl->is_cell && sl->kind != HK_LOCAL)
    return "is_cell invalid on non-local slot";
  switch ((HolderKind)sl->kind) {
    case HK_LOCAL:
      if (sl->idx >= fn->nlocals) return "local slot index out of range";
      break;
    case HK_IVAR:
      if (sl->cid < 0) return "ivar slot missing class id";
      if (!fn->abi.takes_self) return "ivar slot requires takes_self";
      if (is_write) {
        if (fn->abi.self_kind != SA_SELF_PTR) return "ivar store requires SA_SELF_PTR";
      }
      else if (fn->abi.self_kind != SA_SELF_PTR && fn->abi.self_kind != SA_SELF_VOBJ) {
        return "ivar load requires SA_SELF_PTR or SA_SELF_VOBJ";
      }
      break;
    case HK_GVAR:
      break;
    case HK_CONST:
      if (is_write && (!fn->is_toplevel || !sl->c_name))
        return "cannot store to const slot";
      break;
    default:
      return "unsupported slot kind";
  }
  Repr actual_r = sl->repr;
  if (actual_r.as_ty == TY_NIL) actual_r.kind = RK_BOXED;
  if (!lir_repr_compat(val_r, actual_r)) return "slot Repr disagrees with Layer 1 holder";
  if ((actual_r.kind == RK_OPT) != (sl->is_opt != 0)) return "slot is_opt disagrees with Layer 1 holder";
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

static int lir_str_is_c_lit_safe(const char *s) {
  if (!s || !s[0]) return 0;
  for (const char *p = s; *p; p++) {
    unsigned char ch = (unsigned char)*p;
    if (ch < 0x20 || ch >= 0x7f || ch == '"' || ch == '\\') return 0;
  }
  return 1;
}

static const char *lir_verify_call_op(const LirInst *in, const LirVal *dv,
                                      const LirVal *av, const LirVal *bv,
                                      const LirVal *cv) {
  const BuiltinOp *row = in->u.bop.row;
  if (!row || row->prim == BP_NONE || !av) return "bad call_op row or receiver";
  int is_poly_arith = (row->prim == BP_ADD || row->prim == BP_SUB || row->prim == BP_MUL ||
                       row->prim == BP_DIV || row->prim == BP_MOD ||
                       row->prim == BP_BAND || row->prim == BP_BOR || row->prim == BP_BXOR ||
                       row->prim == BP_SHL || row->prim == BP_SHR);
  int is_poly_ord = (row->prim == BP_LT || row->prim == BP_LE ||
                     row->prim == BP_GT || row->prim == BP_GE);
  int takes_b = (row->prim == BP_STR_PLUS || row->prim == BP_STR_GETBYTE ||
                 row->prim == BP_STR_SETBYTE || row->prim == BP_INT_BIT ||
                 row->prim == BP_STR_SLICE || row->prim == BP_STR_INCLUDE ||
                 row->prim == BP_STR_START_WITH || row->prim == BP_STR_END_WITH ||
                 row->prim == BP_STR_MUL ||
                 row->prim == BP_STR_SPLIT || row->prim == BP_STR_BYTESLICE2 ||
                 row->prim == BP_STR_INDEX || row->prim == BP_STR_GSUB2 ||
                 row->prim == BP_STR_FMT ||
                 row->prim == BP_ARR_ROTATE_BANG || row->prim == BP_ARR_FILL ||
                 row->prim == BP_ARR_MUL || row->prim == BP_ARR_CONCAT ||
                 row->prim == BP_ARR_SLICE_BANG2 ||
                 row->prim == BP_ARR_EQ || row->prim == BP_ARR_NE ||
                 row->prim == BP_ARR_INCLUDE ||
                 row->prim == BP_HASH_DELETE || row->prim == BP_POW ||
                 row->prim == BP_RANGE_COVER_POLY || row->prim == BP_RANGE_INCLUDE ||
                 row->prim == BP_EQ || row->prim == BP_NE ||
                 is_poly_arith || is_poly_ord);
  int opt_b = (row->prim == BP_ARR_JOIN);
  int allow_c = (row->prim == BP_STR_SETBYTE ||
                 row->prim == BP_STR_SLICE || row->prim == BP_STR_BYTESLICE2 ||
                 row->prim == BP_STR_INDEX || row->prim == BP_STR_GSUB2 ||
                 row->prim == BP_ARR_SLICE_BANG2);
  if (in->nargs != 0 || (!allow_c && in->c_op != -1) ||
      (takes_b ? !bv : (!opt_b && in->b != -1)))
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
    case BP_ARR_CLEAR:
      if (!dv || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty) ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != av->repr.as_ty)
        return "bad arr.clear call_op";
      return NULL;
    case BP_ARR_ROTATE_BANG:
      if (!dv || !bv || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty) ||
          bv->repr.kind != RK_SCALAR || bv->repr.as_ty != TY_INT ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != av->repr.as_ty)
        return "bad arr.rotate! call_op";
      return NULL;
    case BP_ARR_FILL: {
      if (!dv || !bv || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty) ||
          ty_is_ptr_array(av->repr.as_ty) ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != av->repr.as_ty)
        return "bad arr.fill call_op";
      TyKind et = lir_array_elem_ty(av->repr.as_ty);
      if (!lir_elem_repr_ok(bv->repr, et, 0))
        return "bad arr.fill value Repr";
      return NULL;
    }
    case BP_ARR_MUL:
      if (!dv || !bv || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty) ||
          ty_is_ptr_array(av->repr.as_ty) ||
          bv->repr.kind != RK_SCALAR || bv->repr.as_ty != TY_INT ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != av->repr.as_ty)
        return "bad arr.* call_op";
      return NULL;
    case BP_ARR_JOIN:
      if (!dv || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty) ||
          ty_is_ptr_array(av->repr.as_ty) ||
          (bv && (bv->repr.kind != RK_PTR || bv->repr.as_ty != TY_STRING || !bv->repr.handle)) ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING || !dv->repr.handle)
        return "bad arr.join call_op";
      return NULL;
    case BP_ARR_CONCAT:
      if (!dv || !bv || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty) ||
          ty_is_ptr_array(av->repr.as_ty) ||
          bv->repr.kind != RK_PTR || bv->repr.as_ty != av->repr.as_ty ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != av->repr.as_ty)
        return "bad arr.concat call_op";
      return NULL;
    case BP_ARR_SLICE_BANG2:
      if (!dv || !bv || !cv || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty) ||
          ty_is_ptr_array(av->repr.as_ty) || av->repr.as_ty == TY_POLY_ARRAY ||
          bv->repr.kind != RK_SCALAR || bv->repr.as_ty != TY_INT ||
          cv->repr.kind != RK_SCALAR || cv->repr.as_ty != TY_INT ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != av->repr.as_ty || dv->non_null || !dv->repr.may_nil)
        return "bad arr.slice!2 call_op";
      return NULL;
    case BP_ARR_DUP:
      if (!dv || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty) ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != av->repr.as_ty)
        return "bad arr.dup call_op";
      if ((row->eff_flags & BOP_EFF_NO_GC) || !(row->eff_flags & BOP_EFF_PROTECT_RECV))
        return "arr.dup call_op requires gc+protect_recv effects";
      if (!av->non_null && av->repr.may_nil && (dv->non_null || !dv->repr.may_nil))
        return "arr.dup nullable recv requires nullable dst";
      return NULL;
    case BP_ARR_REVERSE_BANG:
      if (!dv || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty) ||
          ty_is_ptr_array(av->repr.as_ty) ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != av->repr.as_ty)
        return "bad arr.reverse! call_op";
      if ((row->eff_flags & BOP_EFF_NO_GC) || !(row->eff_flags & BOP_EFF_PROTECT_RECV))
        return "arr.reverse! call_op requires gc+protect_recv effects";
      if (!av->non_null && (!in->u.bop.nil_msg || !in->u.bop.nil_msg[0] ||
                            !lir_str_is_c_lit_safe(in->u.bop.nil_msg)))
        return "arr.reverse! nullable receiver missing selector";
      return NULL;
    case BP_ARR_POP:
    case BP_ARR_SHIFT: {
      if (!dv || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty) ||
          ty_is_ptr_array(av->repr.as_ty))
        return "bad arr.pop/shift call_op";
      if ((row->eff_flags & BOP_EFF_NO_GC) || !(row->eff_flags & BOP_EFF_PROTECT_RECV))
        return "arr.pop/shift call_op requires gc+protect_recv effects";
      TyKind et = lir_array_elem_ty(av->repr.as_ty);
      if (et == TY_INT || et == TY_FLOAT) {
        if (dv->repr.kind != RK_OPT || dv->repr.as_ty != et)
          return "bad arr.pop/shift scalar dst";
      }
      else if (et == TY_STRING) {
        if (dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING || !dv->repr.handle ||
            dv->non_null || !dv->repr.may_nil)
          return "bad arr.pop/shift str dst";
      }
      else if (et == TY_POLY) {
        if (dv->repr.kind != RK_BOXED)
          return "bad arr.pop/shift poly dst";
      }
      else {
        return "bad arr.pop/shift elem type";
      }
      if (!av->non_null && (!in->u.bop.nil_msg || !in->u.bop.nil_msg[0] ||
                            !lir_str_is_c_lit_safe(in->u.bop.nil_msg)))
        return "arr.pop/shift nullable receiver missing selector";
      return NULL;
    }
    case BP_ARR_EQ:
    case BP_ARR_NE:
      if (!dv || !bv || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty) ||
          ty_is_ptr_array(av->repr.as_ty) ||
          bv->repr.kind != RK_PTR || bv->repr.as_ty != av->repr.as_ty ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL)
        return "bad arr.eq/ne call_op";
      if ((row->eff_flags & BOP_EFF_NO_GC) ||
          (row->eff_flags & (BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0)) !=
          (BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0))
        return "arr.eq/ne call_op requires gc+protect effects";
      return NULL;
    case BP_ARR_MIN:
    case BP_ARR_MAX: {
      if (!dv || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty) ||
          ty_is_ptr_array(av->repr.as_ty))
        return "bad arr.min/max call_op";
      if (in->u.bop.lit > 1) return "bad arr.min/max lit flag";
      if ((row->eff_flags & BOP_EFF_NO_GC) || !(row->eff_flags & BOP_EFF_PROTECT_RECV))
        return "arr.min/max call_op requires gc+protect_recv effects";
      TyKind et = ty_array_elem(av->repr.as_ty);
      if (et == TY_INT || et == TY_FLOAT) {
        if (dv->repr.kind != RK_OPT || dv->repr.as_ty != et)
          return "bad arr.min/max scalar dst";
      }
      else if (et == TY_STRING) {
        if (dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING || !dv->repr.handle ||
            dv->non_null || !dv->repr.may_nil)
          return "bad arr.min/max str dst";
      }
      else if (et == TY_POLY) {
        if (dv->repr.kind != RK_BOXED)
          return "bad arr.min/max poly dst";
      }
      else {
        return "bad arr.min/max elem type";
      }
      if (!av->non_null && (!in->u.bop.nil_msg || !in->u.bop.nil_msg[0] ||
                            !lir_str_is_c_lit_safe(in->u.bop.nil_msg)))
        return "arr.min/max nullable receiver missing selector";
      return NULL;
    }
    case BP_ARR_INCLUDE: {
      if (!dv || !bv || av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty) ||
          ty_is_ptr_array(av->repr.as_ty) ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL)
        return "bad arr.include? call_op";
      if ((row->eff_flags & BOP_EFF_NO_GC) ||
          (row->eff_flags & (BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0)) !=
          (BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0))
        return "arr.include? call_op requires gc+protect effects";
      TyKind at = av->repr.as_ty;
      int b_ok = 0;
      if (bv->repr.kind == RK_BOXED) b_ok = 1;
      else if (at == TY_INT_ARRAY && bv->repr.as_ty == TY_INT &&
               (bv->repr.kind == RK_SCALAR || bv->repr.kind == RK_OPT) && !bv->repr.big) b_ok = 1;
      else if (at == TY_FLOAT_ARRAY && bv->repr.as_ty == TY_FLOAT &&
               (bv->repr.kind == RK_SCALAR || bv->repr.kind == RK_OPT)) b_ok = 1;
      else if (at == TY_STR_ARRAY && bv->repr.kind == RK_PTR && bv->repr.as_ty == TY_STRING) b_ok = 1;
      if (!b_ok) return "bad arr.include? arg repr";
      if (!av->non_null && (!in->u.bop.nil_msg || !in->u.bop.nil_msg[0] ||
                            !lir_str_is_c_lit_safe(in->u.bop.nil_msg)))
        return "arr.include? nullable receiver missing selector";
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
    case BP_FLOAT_TO_INT:
      if (!dv || av->repr.kind != RK_SCALAR || av->repr.as_ty != TY_FLOAT)
        return "bad float.to_i call_op";
      if (!((dv->repr.kind == RK_SCALAR && dv->repr.as_ty == TY_INT) || dv->repr.kind == RK_BOXED))
        return "bad float.to_i dst Repr";
      return NULL;
    case BP_STR_GETBYTE:
      if (!dv || !bv || av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING ||
          bv->repr.kind != RK_SCALAR || bv->repr.as_ty != TY_INT ||
          dv->repr.kind != RK_OPT || dv->repr.as_ty != TY_INT)
        return "bad str.getbyte call_op";
      if (!av->non_null && (!in->u.bop.nil_msg || !in->u.bop.nil_msg[0]))
        return "str.getbyte nullable receiver missing selector";
      return NULL;
    case BP_STR_SLICE:
      if (!dv || !bv || av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING ||
          bv->repr.kind != RK_SCALAR || bv->repr.as_ty != TY_INT ||
          (cv && (cv->repr.kind != RK_SCALAR || cv->repr.as_ty != TY_INT)) ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING || dv->non_null || !dv->repr.may_nil)
        return "bad str.slice call_op";
      if (!av->non_null && (!in->u.bop.nil_msg || !in->u.bop.nil_msg[0]))
        return "str.slice nullable receiver missing selector";
      return NULL;
    case BP_STR_INCLUDE:
    case BP_STR_START_WITH:
    case BP_STR_END_WITH:
      if (!dv || !bv || av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING ||
          bv->repr.kind != RK_PTR || bv->repr.as_ty != TY_STRING ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL)
        return "bad str.include/end_with call_op";
      if (!av->non_null && (!in->u.bop.nil_msg || !in->u.bop.nil_msg[0]))
        return "str.include/end_with nullable receiver missing selector";
      return NULL;
    case BP_STR_DUP:
      if (!dv || av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING || !av->repr.handle ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING || !dv->repr.handle)
        return "bad str.dup call_op";
      return NULL;
    case BP_STR_TO_I:
      if (!dv || av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING || !av->repr.handle ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_INT)
        return "bad str.to_i call_op";
      return NULL;
    case BP_STR_MUL:
      if (!dv || !bv || av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING || !av->repr.handle ||
          bv->repr.kind != RK_SCALAR || bv->repr.as_ty != TY_INT ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING || !dv->repr.handle)
        return "bad str.* call_op";
      return NULL;
    case BP_STR_SPLIT:
      if (!dv || !bv || av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING || !av->repr.handle ||
          bv->repr.kind != RK_PTR || bv->repr.as_ty != TY_STRING || !bv->repr.handle ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STR_ARRAY)
        return "bad str.split call_op";
      return NULL;
    case BP_STR_BYTESLICE2:
      if (!dv || !bv || !cv || av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING || !av->repr.handle ||
          bv->repr.kind != RK_SCALAR || bv->repr.as_ty != TY_INT ||
          cv->repr.kind != RK_SCALAR || cv->repr.as_ty != TY_INT ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING || !dv->repr.handle || dv->non_null || !dv->repr.may_nil)
        return "bad str.byteslice2 call_op";
      return NULL;
    case BP_STR_INDEX:
      if (!dv || !bv || av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING || !av->repr.handle ||
          bv->repr.kind != RK_PTR || bv->repr.as_ty != TY_STRING || !bv->repr.handle ||
          (cv && (cv->repr.kind != RK_SCALAR || cv->repr.as_ty != TY_INT)) ||
          dv->repr.kind != RK_OPT || dv->repr.as_ty != TY_INT)
        return "bad str.index call_op";
      return NULL;
    case BP_STR_GSUB2:
      if (!dv || !bv || !cv || av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING || !av->repr.handle ||
          bv->repr.kind != RK_PTR || bv->repr.as_ty != TY_STRING || !bv->repr.handle ||
          cv->repr.kind != RK_PTR || cv->repr.as_ty != TY_STRING || !cv->repr.handle ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING || !dv->repr.handle)
        return "bad str.gsub2 call_op";
      return NULL;
    case BP_STR_FMT:
      if (!dv || !bv || av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING || !av->repr.handle ||
          bv->repr.kind != RK_BOXED ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING || !dv->repr.handle)
        return "bad str.% call_op";
      return NULL;
    case BP_FIBER_RESUME:
      if (!dv || av->repr.kind != RK_PTR || av->repr.as_ty != TY_FIBER ||
          dv->repr.kind != RK_BOXED)
        return "bad fiber.resume call_op";
      return NULL;
    case BP_STR_SETBYTE:
      if (!dv || !bv || !cv || av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING || !av->repr.handle ||
          bv->repr.kind != RK_SCALAR || bv->repr.as_ty != TY_INT ||
          cv->repr.kind != RK_SCALAR || cv->repr.as_ty != TY_INT ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_INT)
        return "bad str.setbyte call_op";
      return NULL;
    case BP_STR_SUM:
      if (!dv || bv || cv || av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING || !av->repr.handle ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_INT)
        return "bad str.sum call_op";
      return NULL;
    case BP_INT_BIT:
      if (!dv || !bv || av->repr.kind != RK_SCALAR || av->repr.as_ty != TY_INT ||
          bv->repr.kind != RK_SCALAR || bv->repr.as_ty != TY_INT ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_INT)
        return "bad int.bit call_op";
      return NULL;
    case BP_EQ:
    case BP_NE:
    case BP_LT:
    case BP_LE:
    case BP_GT:
    case BP_GE:
      if (!dv || !bv || av->repr.kind != RK_BOXED || bv->repr.kind != RK_BOXED ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL)
        return "bad poly cmp call_op";
      if ((row->eff_flags & BOP_EFF_NO_GC) ||
          (row->eff_flags & (BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0)) !=
          (BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0))
        return "poly cmp call_op requires gc+protect effects";
      return NULL;
    case BP_ADD:
    case BP_SUB:
    case BP_MUL:
    case BP_DIV:
    case BP_MOD:
    case BP_BAND:
    case BP_BOR:
    case BP_BXOR:
    case BP_SHL:
    case BP_SHR:
      if (!dv || !bv || av->repr.kind != RK_BOXED || bv->repr.kind != RK_BOXED ||
          dv->repr.kind != RK_BOXED)
        return "bad poly binop call_op";
      if ((row->eff_flags & BOP_EFF_NO_GC) ||
          (row->eff_flags & (BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0)) !=
          (BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0))
        return "poly binop call_op requires gc+protect effects";
      return NULL;
    case BP_POLY_TO_I:
    case BP_POLY_TO_F: {
      TyKind want = (row->prim == BP_POLY_TO_F) ? TY_FLOAT : TY_INT;
      if (!dv || in->b != -1 || av->repr.kind != RK_BOXED ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != want)
        return "bad poly to_i/to_f call_op";
      if ((row->eff_flags & BOP_EFF_NO_GC) || !(row->eff_flags & BOP_EFF_PROTECT_RECV))
        return "poly to_i/to_f call_op requires gc+protect_recv effects";
      return NULL;
    }
    case BP_POLY_TILDE:
    case BP_POLY_ABS:
      if (!dv || in->b != -1 || av->repr.kind != RK_BOXED || dv->repr.kind != RK_BOXED)
        return "bad poly tilde/abs call_op";
      if ((row->eff_flags & BOP_EFF_NO_GC) || !(row->eff_flags & BOP_EFF_PROTECT_RECV))
        return "poly tilde/abs call_op requires gc+protect_recv effects";
      return NULL;
    case BP_HASH_KEYS: {
      if (!dv || in->b != -1 || av->repr.kind != RK_PTR || !lir_is_supported_hash_ty(av->repr.as_ty) ||
          av->repr.as_ty == TY_SYM_POLY_HASH || dv->repr.kind != RK_PTR)
        return "bad hash.keys call_op";
      if ((row->eff_flags & BOP_EFF_NO_GC) || !(row->eff_flags & BOP_EFF_PROTECT_RECV))
        return "hash.keys call_op requires gc+protect_recv effects";
      TyKind kt = ty_hash_key(av->repr.as_ty);
      TyKind want = kt == TY_STRING ? TY_STR_ARRAY : kt == TY_INT ? TY_INT_ARRAY : TY_POLY_ARRAY;
      if (dv->repr.as_ty != want) return "bad hash.keys dst repr";
      if (!av->non_null && (!in->u.bop.nil_msg || !in->u.bop.nil_msg[0]))
        return "hash.keys nullable receiver missing selector";
      return NULL;
    }
    case BP_HASH_DELETE: {
      if (!dv || !bv || av->repr.kind != RK_PTR || !lir_is_supported_hash_ty(av->repr.as_ty))
        return "bad hash.delete call_op";
      if ((row->eff_flags & BOP_EFF_NO_GC) ||
          (row->eff_flags & (BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0)) !=
          (BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0))
        return "hash.delete call_op requires gc+protect effects";
      TyKind kt = ty_hash_key(av->repr.as_ty);
      TyKind vt = ty_hash_val(av->repr.as_ty);
      if (!lir_hash_key_repr_ok(bv->repr, kt))
        return "bad hash.delete key repr";
      if (vt == TY_INT) {
        if (dv->repr.kind != RK_OPT || dv->repr.as_ty != TY_INT)
          return "bad hash.delete int val dst";
      }
      else if (vt == TY_STRING) {
        if (dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING || dv->non_null || !dv->repr.may_nil)
          return "bad hash.delete str val dst";
      }
      else if (vt == TY_POLY) {
        if (dv->repr.kind != RK_BOXED)
          return "bad hash.delete poly val dst";
      }
      else {
        return "bad hash.delete val type";
      }
      if (!av->non_null && (!in->u.bop.nil_msg || !in->u.bop.nil_msg[0]))
        return "hash.delete nullable receiver missing selector";
      return NULL;
    }
    case BP_RANGE_TO_A:
      if (!dv || in->b != -1 || av->repr.kind != RK_STRUCT || av->repr.as_ty != TY_RANGE ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_INT_ARRAY)
        return "bad range.to_a call_op";
      return NULL;
    case BP_RANGE_COVER_POLY:
      if (!dv || !bv || in->c_op != -1 || in->nargs != 0 ||
          av->repr.kind != RK_STRUCT || av->repr.as_ty != TY_RANGE ||
          bv->repr.kind != RK_BOXED ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL)
        return "bad range.cover_poly call_op";
      return NULL;
    case BP_RANGE_INCLUDE:
      if (!dv || !bv || in->c_op != -1 || in->nargs != 0 ||
          av->repr.kind != RK_STRUCT || av->repr.as_ty != TY_RANGE ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL)
        return "bad range.include? call_op";
      if (row->eff_flags & BOP_EFF_NO_GC)
        return "range.include? call_op cannot be NO_GC";
      if (bv->repr.kind == RK_BOXED) {
        if (!(row->eff_flags & BOP_EFF_PROTECT_ARG0))
          return "range.include? boxed arg requires protect_arg0";
        return NULL;
      }
      if (bv->repr.kind == RK_SCALAR && bv->repr.as_ty == TY_INT && !bv->repr.big)
        return NULL;
      return "bad range.include? arg repr";
    case BP_POW:
      if (!dv || !bv || av->repr.kind != RK_SCALAR || bv->repr.kind != RK_SCALAR ||
          dv->repr.kind != RK_SCALAR || av->repr.big || bv->repr.big || dv->repr.big)
        return "bad pow call_op";
      if (av->repr.as_ty == TY_INT && bv->repr.as_ty == TY_INT && dv->repr.as_ty == TY_INT)
        return NULL;
      if ((av->repr.as_ty == TY_INT || av->repr.as_ty == TY_FLOAT) &&
          bv->repr.as_ty == TY_FLOAT && dv->repr.as_ty == TY_FLOAT)
        return NULL;
      return "bad pow call_op types";
    case BP_ZERO_TEMPLATE:
      if (!dv || !row->arg || av->repr.as_ty != row->recv)
        return "bad zero_template call_op";
      if (av->repr.kind == RK_OPT || av->repr.kind == RK_BOXED)
        return "zero_template requires unboxed unwrapped receiver";
      if (!lir_zero_template_dst_ok(dv->repr, row->result))
        return "zero_template dst Repr mismatch";
      return NULL;
    default:
      return "unsupported call_op primitive";
  }
}

static const char *lir_verify_inst(const LirFunc *fn, const LirInst *in,
                                   const LirInst *const *def_inst) {
  const LirVal *dv = (in->dst >= 0 && in->dst < fn->nvals) ? &fn->vals[in->dst] : NULL;
  const LirVal *av = (in->a >= 0 && in->a < fn->nvals) ? &fn->vals[in->a] : NULL;
  const LirVal *bv = (in->b >= 0 && in->b < fn->nvals) ? &fn->vals[in->b] : NULL;
  const LirVal *cv = (in->c_op >= 0 && in->c_op < fn->nvals) ? &fn->vals[in->c_op] : NULL;

  if (in->store_skip_frozen && in->op != LIR_STORE_SLOT)
    return "store_skip_frozen only valid on store_slot";

  switch (in->op) {
    case LIR_CONST_INT:
      if (!dv || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0 ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_INT)
        return "bad const_int";
      return NULL;
    case LIR_CONST_FLOAT:
      if (!dv || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0 ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_FLOAT)
        return "bad const_float";
      return NULL;
    case LIR_CONST_BOOL:
      if (!dv || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0 ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL)
        return "bad const_bool";
      return NULL;
    case LIR_CONST_NIL:
      if (in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "const_nil arity error";
      if (dv && dv->non_null) return "const_nil contradicts non_null";
      if (!dv || (dv->repr.kind != RK_BOXED && dv->repr.kind != RK_OPT &&
                  dv->repr.kind != RK_PTR && dv->repr.as_ty != TY_SYMBOL))
        return "bad const_nil dst";
      return NULL;
    case LIR_CONST_STR:
      if (!dv || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0 ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING)
        return "bad const_str";
      return NULL;
    case LIR_CONST_SYM:
      if (!dv || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0 ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_SYMBOL)
        return "bad const_sym";
      return NULL;
    case LIR_CONST_CLASS:
      if (!dv || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0 ||
          dv->repr.kind != RK_STRUCT || dv->repr.as_ty != TY_CLASS)
        return "bad const_class";
      if (in->u.cls.name) {
        if (!in->u.cls.name[0]) return "const_class empty name";
        for (const char *p = in->u.cls.name; *p; p++) {
          unsigned char ch = (unsigned char)*p;
          if (ch < 0x20 || ch == '"' || ch == '\\')
            return "const_class unsafe name";
        }
      }
      return NULL;
    case LIR_LOAD_SELF: {
      if (!dv || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0 || !fn->abi.takes_self)
        return "bad load_self";
      switch (fn->abi.self_kind) {
        case SA_SELF_PTR:
          if (dv->repr.kind != RK_PTR || !ty_is_object(dv->repr.as_ty)) return "bad load_self";
          break;
        case SA_SELF_STRBUF:
          if (dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING || !dv->repr.handle) return "bad load_self";
          break;
        case SA_SELF_INT:
          if (dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_INT) return "bad load_self";
          break;
        case SA_SELF_FLOAT:
          if (dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_FLOAT) return "bad load_self";
          break;
        case SA_SELF_SYM:
          if (dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_SYMBOL) return "bad load_self";
          break;
        case SA_SELF_BOOL:
          if (dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL) return "bad load_self";
          break;
        case SA_SELF_BOXED:
          if (dv->repr.kind != RK_BOXED || dv->repr.as_ty != TY_POLY) return "bad load_self";
          break;
        default:
          return "bad load_self";
      }
      return NULL;
    }
    case LIR_LOAD_SLOT:
      if (!dv || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "load_slot arity error";
      return lir_verify_slot(fn, in->u.slot_id, dv->repr, 0);
    case LIR_STORE_SLOT:
      if (in->dst >= 0 || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "store_slot arity error";
      if (in->store_skip_frozen > 1) return "store_slot invalid store_skip_frozen";
      if (in->store_skip_frozen && (in->u.slot_id < 0 || in->u.slot_id >= fn->nslots ||
                                    fn->slots[in->u.slot_id].repr.kind != RK_BOXED))
        return "store_skip_frozen requires boxed slot";
      return lir_verify_slot(fn, in->u.slot_id, av->repr, 1);
    case LIR_BINOP: {
      if (!dv || !av || !bv || in->c_op != -1 || in->nargs != 0) return "binop arity error";
      int is_eq = (in->u.binop == LBIN_EQ || in->u.binop == LBIN_NE);
      int is_ord = (in->u.binop >= LBIN_LT && in->u.binop <= LBIN_GE);
      int is_bit = (in->u.binop >= LBIN_BAND && in->u.binop <= LBIN_SHR);
      if (av->repr.as_ty != bv->repr.as_ty) return "binop operand types disagree";
      if (!is_eq && (av->repr.kind == RK_OPT || bv->repr.kind == RK_OPT))
        return "binop requires unwrapped operands";
      if (is_eq) {
        if (dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL)
          return "comparison binop must produce bool";
        if (av->repr.kind == RK_BOXED || bv->repr.kind == RK_BOXED)
          return "eq/ne does not accept boxed operands";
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
        if (t == TY_STRING) {
          if (av->repr.kind != RK_PTR || bv->repr.kind != RK_PTR || !av->repr.handle || !bv->repr.handle)
            return "string ordered comparison requires String handle operands";
        }
        else if (t != TY_INT && t != TY_FLOAT) {
          return "ordered comparison unsupported operand type";
        }
        else if (av->repr.kind != RK_SCALAR || bv->repr.kind != RK_SCALAR) {
          return "ordered comparison operand repr mismatch";
        }
      }
      else if (is_bit) {
        int is_bool_bit = (in->u.binop == LBIN_BAND || in->u.binop == LBIN_BOR || in->u.binop == LBIN_BXOR) &&
                          av->repr.as_ty == TY_BOOL && av->repr.kind == RK_SCALAR &&
                          bv->repr.kind == RK_SCALAR &&
                          dv->repr.as_ty == TY_BOOL && dv->repr.kind == RK_SCALAR;
        if (!is_bool_bit &&
            (av->repr.as_ty != TY_INT || av->repr.kind != RK_SCALAR || bv->repr.kind != RK_SCALAR ||
             dv->repr.as_ty != TY_INT || dv->repr.kind != RK_SCALAR))
          return "bitwise binop requires scalar int (or bool &/|/^) operands and dst";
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
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "unop arity error";
      if (in->u.unop != LUN_NOT && in->u.unop != LUN_BNOT && in->u.unop != LUN_NEG)
        return "unknown unop";
      if (av->repr.kind != RK_SCALAR || dv->repr.kind != RK_SCALAR)
        return "unop requires scalar operands";
      if (in->u.unop == LUN_NOT && (av->repr.as_ty != TY_BOOL || dv->repr.as_ty != TY_BOOL))
        return "not unop requires bool";
      if (in->u.unop == LUN_BNOT && (av->repr.as_ty != TY_INT || dv->repr.as_ty != TY_INT))
        return "bnot unop requires int";
      if (in->u.unop == LUN_NEG &&
          (av->repr.as_ty != dv->repr.as_ty ||
           (av->repr.as_ty != TY_INT && av->repr.as_ty != TY_FLOAT)))
        return "neg unop requires matching scalar int/float";
      return NULL;
    case LIR_BOX:
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0 || dv->repr.kind != RK_BOXED)
        return "bad box";
      return NULL;
    case LIR_UNBOX:
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0 ||
          av->repr.kind != RK_BOXED || dv->repr.kind == RK_BOXED ||
          dv->repr.as_ty != in->u.unbox.ty ||
          in->u.unbox.arg_int_chk > 1 || in->u.unbox.slot_ck > 1 ||
          (in->u.unbox.arg_int_chk && in->u.unbox.slot_ck))
        return "bad unbox";
      if (in->u.unbox.arg_int_chk &&
          (dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_INT))
        return "arg_int_chk unbox requires scalar int dst";
      if (in->u.unbox.slot_ck &&
          (!in->u.unbox.slot_name || dv->repr.kind != RK_OPT ||
           (dv->repr.as_ty != TY_INT && dv->repr.as_ty != TY_FLOAT)))
        return "slot_ck unbox requires RK_OPT int/float dst and slot name";
      return NULL;
    case LIR_INT_TO_FLOAT:
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0 ||
          av->repr.as_ty != TY_INT || av->repr.kind != RK_SCALAR ||
          dv->repr.as_ty != TY_FLOAT || dv->repr.kind != RK_SCALAR)
        return "bad int_to_float";
      return NULL;
    case LIR_OPT_WRAP:
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0 ||
          av->repr.kind != RK_SCALAR || dv->repr.kind != RK_OPT ||
          av->repr.as_ty != dv->repr.as_ty ||
          (av->repr.as_ty != TY_INT && av->repr.as_ty != TY_FLOAT))
        return "bad opt_wrap";
      return NULL;
    case LIR_OPT_UNWRAP:
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0 ||
          av->repr.kind != RK_OPT || dv->repr.kind != RK_SCALAR ||
          av->repr.as_ty != dv->repr.as_ty ||
          (av->repr.as_ty != TY_INT && av->repr.as_ty != TY_FLOAT) ||
          in->u.unwrap.kind > 6)
        return "bad opt_unwrap";
      if (in->u.unwrap.kind == 4 &&
          (av->repr.as_ty != TY_INT || !in->u.unwrap.nil_msg))
        return "opt_unwrap bitrecv requires int + op name";
      if (in->u.unwrap.kind == 5 && av->repr.as_ty != TY_INT)
        return "opt_unwrap arg_of requires int";
      if (in->u.unwrap.kind == 6 && !in->u.unwrap.nil_msg)
        return "opt_unwrap opnd_in requires target class name";
      return NULL;
    case LIR_IS_NIL:
    case LIR_TRUTHY:
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0 ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL)
        return "predicate must produce bool";
      return NULL;
    case LIR_IS_A_CORE:
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0 ||
          av->repr.kind != RK_BOXED ||
          dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL ||
          in->u.core_cls < LIR_CORE_INT || in->u.core_cls > LIR_CORE_OBJECT)
        return "bad is_a_core";
      return NULL;
    case LIR_TO_S:
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "to_s arity error";
      if (dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_STRING || !dv->repr.handle)
        return "to_s dst must be String handle";
      if (in->u.i != 0 && in->u.i != 1)
        return "bad to_s mode";
      if (in->u.i == 1 && av->repr.kind != RK_BOXED)
        return "to_s mode 1 requires boxed operand";
      if (av->repr.kind == RK_SCALAR) {
        TyKind at = av->repr.as_ty;
        if (at != TY_INT && at != TY_FLOAT && at != TY_BOOL && at != TY_SYMBOL)
          return "to_s unsupported scalar type";
      }
      else if (av->repr.kind == RK_STRUCT) {
        if (av->repr.as_ty != TY_CLASS) return "to_s unsupported struct type";
      }
      else if (av->repr.kind == RK_OPT) {
        TyKind at = av->repr.as_ty;
        if (at != TY_INT && at != TY_FLOAT)
          return "to_s unsupported opt type";
      }
      else if (av->repr.kind != RK_BOXED) {
        return "to_s unsupported operand Repr";
      }
      return NULL;
    case LIR_STR_APPEND:
      if (in->dst >= 0 || !av || !bv || in->c_op != -1 || in->nargs != 0)
        return "str_append arity error";
      if (in->u.str_append_allow_nil > 3)
        return "str_append invalid mode";
      if (in->u.str_append_allow_nil == 1 || in->u.str_append_allow_nil == 2) {
        const LirInst *init = def_inst ? def_inst[in->a] : NULL;
        if (!init || init->op != LIR_CONST_STR || init->u.str.frozen ||
            init->u.str.len != 0 || !av->non_null)
          return "interpolation requires mutable empty buffer";
      }
      if (av->repr.kind != RK_PTR || av->repr.as_ty != TY_STRING || !av->repr.handle)
        return "str_append requires String handle receiver";
      if (in->u.str_append_allow_nil == 3) {
        if (bv->repr.kind != RK_BOXED) return "str_append mode 3 requires boxed operand";
      }
      else if (bv->repr.kind != RK_PTR || bv->repr.as_ty != TY_STRING || !bv->repr.handle) {
        return "str_append requires String handle operands";
      }
      return NULL;
    case LIR_ARRAY_FILL: {
      if (!dv || !av || in->c_op != -1 || in->nargs != 0) return "array_fill arity error";
      if (av->repr.kind != RK_SCALAR || av->repr.as_ty != TY_INT)
        return "array_fill length must be scalar int";
      TyKind at = in->u.ty;
      if (at != TY_INT_ARRAY && at != TY_FLOAT_ARRAY && at != TY_STR_ARRAY && at != TY_POLY_ARRAY)
        return "unsupported array_fill type";
      if (dv->repr.kind != RK_PTR || dv->repr.as_ty != at)
        return "array_fill dst Repr mismatch";
      if (bv) {
        TyKind et = lir_array_elem_ty(at);
        if (!lir_elem_repr_ok(bv->repr, et, et == TY_INT || et == TY_FLOAT))
          return "array_fill element Repr mismatch";
      }
      return NULL;
    }
    case LIR_ARRAY_ALLOC:
      if (!dv || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0 ||
          dv->repr.kind != RK_PTR || !lir_is_supported_array_ty(in->u.alloc.ty) ||
          dv->repr.as_ty != in->u.alloc.ty || in->u.alloc.cap < 0)
        return "bad array_alloc";
      return NULL;
    case LIR_ARRAY_GET: {
      if (!dv || !av || !bv || in->c_op != -1 || in->nargs != 0) return "array_get arity error";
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
      if (in->dst >= 0 || !av || !bv || !cv || in->nargs != 0) return "array_set arity error";
      if (av->repr.kind != RK_PTR || !lir_is_supported_array_ty(av->repr.as_ty))
        return "array_set receiver is not an array";
      int opt_idx_ok = ((bv->repr.kind == RK_OPT && bv->repr.as_ty == TY_INT) ||
                        bv->repr.kind == RK_BOXED) && !ty_is_ptr_array(av->repr.as_ty);
      if (!((bv->repr.kind == RK_SCALAR && bv->repr.as_ty == TY_INT) || opt_idx_ok))
        return "array_set index is not int";
      TyKind et = lir_array_elem_ty(av->repr.as_ty);
      int boxed_elem_ok = (av->repr.as_ty == TY_INT_ARRAY && cv->repr.kind == RK_BOXED);
      if (!boxed_elem_ok && !lir_elem_repr_ok(cv->repr, et, 1))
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
      if (ty_is_ptr_array(av->repr.as_ty) && p.input != AP_HOLD)
        return "array_push ptr_array requires AP_HOLD";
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
      if (!dv || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0 ||
          dv->repr.kind != RK_PTR || !lir_is_supported_hash_ty(in->u.ty) ||
          dv->repr.as_ty != in->u.ty)
        return "bad hash_alloc";
      return NULL;
    case LIR_HASH_GET: {
      if (!dv || !av || !bv || in->c_op != -1 || in->nargs != 0) return "hash_get arity error";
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
      if (in->dst >= 0 || !av || !bv || !cv || in->nargs != 0) return "hash_set arity error";
      if (av->repr.kind != RK_PTR || !lir_is_supported_hash_ty(av->repr.as_ty))
        return "hash_set receiver is not a hash";
      if (!lir_hash_key_repr_ok(bv->repr, ty_hash_key(av->repr.as_ty)))
        return "hash_set key Repr mismatch";
      if (!lir_elem_repr_ok(cv->repr, ty_hash_val(av->repr.as_ty), 1))
        return "hash_set value Repr mismatch";
      if (in->u.skip_frozen) {
        const LirInst *da = def_inst ? def_inst[in->a] : NULL;
        if (!da || da->op != LIR_HASH_ALLOC)
          return "hash_set skip_frozen requires fresh hash_alloc receiver";
      }
      return NULL;
    }
    case LIR_HASH_HAS_KEY: {
      if (!dv || !av || !bv || in->c_op != -1 || in->nargs != 0) return "hash_has_key arity error";
      if (dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL)
        return "hash_has_key dst must be bool";
      if (av->repr.kind != RK_PTR || !lir_is_supported_hash_ty(av->repr.as_ty))
        return "hash_has_key receiver is not a hash";
      if (!lir_hash_key_repr_ok(bv->repr, ty_hash_key(av->repr.as_ty)))
        return "hash_has_key key Repr mismatch";
      if (!av->non_null && (!in->u.nil_msg || !in->u.nil_msg[0]))
        return "hash_has_key nullable receiver missing selector";
      return NULL;
    }
    case LIR_CALL_DIRECT: {
      if (in->b != -1 || in->c_op != -1) return "call_direct unexpected operand";
      if (in->u.call.callee_id < 0 || in->u.call.callee_id >= fn->ncallees)
        return "bad call_direct callee descriptor";
      const LirCalleeDesc *cd = &fn->callees[in->u.call.callee_id];
      if (cd->abi.takes_self_cls && cd->self_cls_id < 0)
        return "call_direct takes_self_cls requires self_cls_id >= 0";
      if (!cd->abi.takes_self_cls && cd->self_cls_id >= 0)
        return "call_direct unexpected self_cls_id";
      if (cd->abi.takes_self && cd->abi.self_kind == SA_SELF_PTR) {
        if (!av || av->repr.kind != RK_PTR || av->repr.as_ty != cd->self_ty)
          return "call_direct self Repr mismatch";
      }
      else if (cd->abi.takes_self && cd->abi.self_kind == SA_SELF_NIL) {
        if (in->a >= 0) return "call_direct nil-self should not pass pointer receiver";
      }
      else if (cd->abi.takes_self && cd->abi.self_kind == SA_SELF_BOXED) {
        if (!av || av->repr.kind != RK_BOXED)
          return "call_direct boxed-self Repr mismatch";
      }
      else if (cd->abi.takes_self) {
        return "call_direct unsupported self kind";
      }
      else if (in->a >= 0) {
        return "call_direct unexpected self operand";
      }
      if (in->nargs != cd->nparams) return "call_direct arg count mismatch";
      if (cd->abi.has_blk_param) {
        if (cd->nparams < 1 || !cd->param_reprs ||
            cd->param_reprs[cd->nparams - 1].kind != RK_PTR ||
            cd->param_reprs[cd->nparams - 1].as_ty != TY_PROC)
          return "call_direct has_blk_param requires trailing TY_PROC param";
      }
      for (int k = 0; k < in->nargs; k++) {
        int arg_v = in->args[k];
        if (arg_v < 0 || arg_v >= fn->nvals) return "call_direct arg out of range";
        if (cd->param_reprs && !lir_repr_compat(fn->vals[arg_v].repr, cd->param_reprs[k]))
          return "call_direct arg Repr mismatch";
      }
      if (dv && !cd->abi.ret_void && !lir_repr_compat(dv->repr, cd->abi.ret))
        return "call_direct return Repr mismatch";
      return NULL;
    }
    case LIR_PROC_CALL: {
      if (in->b != -1 || in->c_op != -1) return "proc_call unexpected operand";
      if (!av || av->repr.kind != RK_PTR || av->repr.as_ty != TY_PROC)
        return "proc_call requires TY_PROC receiver";
      if (in->u.proc_call.is_yield > 1) return "proc_call invalid is_yield";
      if (in->u.proc_call.is_yield && in->u.proc_call.nil_msg != NULL)
        return "proc_call yield must not carry nil_msg";
      if (!in->u.proc_call.is_yield && !in->u.proc_call.nil_msg)
        return "proc_call non-yield requires nil_msg";
      if (in->nargs < 0 || in->nargs > LIR_MAX_PROC_ARGS)
        return "proc_call arg count out of range";
      if (in->nargs > 0 && !in->args) return "proc_call missing args";
      for (int k = 0; k < in->nargs; k++) {
        int arg_v = in->args[k];
        if (arg_v < 0 || arg_v >= fn->nvals) return "proc_call arg out of range";
        if (fn->vals[arg_v].repr.kind == RK_STRUCT || fn->vals[arg_v].repr.kind == RK_VOBJ)
          return "proc_call struct arg must be pre-boxed";
      }
      if (dv && dv->repr.kind != RK_BOXED)
        return "proc_call dst must be RK_BOXED";
      return NULL;
    }
    case LIR_CALL_OP:
      return lir_verify_call_op(in, dv, av, bv, cv);
    case LIR_CALL_MATH: {
      if (!dv || !av || in->c_op != -1 || in->nargs != 0)
        return "call_math arity error";
      if (dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_FLOAT ||
          av->repr.kind != RK_SCALAR || av->repr.as_ty != TY_FLOAT)
        return "call_math requires float operands and dst";
      int arity = 0;
      if (in->u.math.op >= BMATH_SQRT && in->u.math.op <= BMATH_LOG10) arity = 1;
      else if (in->u.math.op >= BMATH_ATAN2 && in->u.math.op <= BMATH_LOG_BASE) arity = 2;
      if (arity == 0) return "unknown call_math op";
      if (arity == 1 && in->b != -1) return "call_math unexpected second operand";
      if (arity == 2 && (!bv || bv->repr.kind != RK_SCALAR || bv->repr.as_ty != TY_FLOAT))
        return "call_math missing/non-float second operand";
      return NULL;
    }
    case LIR_RT_CALL: {
      const LirRtOpSpec *sp = lir_rt_op_spec(in->u.rt_op);
      if (!sp) return "rt_call unknown op";
      if (sp->ret == LIR_RT_ARG_NONE) {
        if (in->dst >= 0) return "rt_call void op cannot have dst";
      }
      else {
        if (!sp->allow_void && !dv) return "rt_call missing dst";
        if (dv && !lir_rt_type_ok(dv, (LirRtType)sp->ret))
          return "rt_call dst Repr mismatch";
      }
      if ((sp->nargs < 1 && in->a != -1) || (sp->nargs >= 1 && !av) ||
          (sp->nargs < 2 && in->b != -1) || (sp->nargs >= 2 && !bv) ||
          (sp->nargs < 3 && in->c_op != -1) || (sp->nargs >= 3 && !cv) ||
          (sp->nargs < 4 && in->nargs != 0) || (sp->nargs == 4 && in->nargs != 1))
        return "rt_call arity error";
      for (int k = 0; k < sp->nargs; k++) {
        int vid = (k == 0) ? in->a : (k == 1) ? in->b : (k == 2) ? in->c_op : in->args[0];
        if (vid < 0 || vid >= fn->nvals) return "rt_call arg out of range";
        if (!lir_rt_type_ok(&fn->vals[vid], (LirRtType)sp->args[k]))
          return "rt_call arg Repr mismatch";
      }
      return NULL;
    }
    case LIR_CLASS_OF:
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "class_of arity error";
      if (dv->repr.kind != RK_STRUCT || dv->repr.as_ty != TY_CLASS)
        return "class_of dst must be class";
      if (av->repr.kind != RK_BOXED &&
          !(av->repr.kind == RK_PTR && ty_is_object(av->repr.as_ty)))
        return "class_of operand must be object pointer or boxed";
      return NULL;
    case LIR_POLY_SLICE2:
      if (!dv || !av || !bv || !cv || in->nargs != 0)
        return "poly_slice2 arity error";
      if (av->repr.kind != RK_BOXED || dv->repr.kind != RK_BOXED)
        return "poly_slice2 recv/dst must be boxed";
      if (in->u.i == 0) {
        if (bv->repr.kind != RK_SCALAR || bv->repr.as_ty != TY_INT ||
            cv->repr.kind != RK_SCALAR || cv->repr.as_ty != TY_INT)
          return "poly_slice2 int args mismatch";
      }
      else if (in->u.i == 1) {
        if (bv->repr.kind != RK_BOXED || cv->repr.kind != RK_BOXED)
          return "poly_slice2 poly args mismatch";
      }
      else {
        return "poly_slice2 invalid mode";
      }
      return NULL;
    case LIR_POLY_CASE_INT: {
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "poly_case_int arity error";
      if (dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_INT || av->repr.kind != RK_BOXED)
        return "poly_case_int repr mismatch";
      if (in->u.poly_case.nkeys <= 0 || !in->u.poly_case.keys)
        return "poly_case_int empty keys";
      for (int ki = 0; ki < in->u.poly_case.nkeys; ki++) {
        if (in->u.poly_case.keys[ki] == in->u.poly_case.miss)
          return "poly_case_int miss collides with key";
        for (int kj = 0; kj < ki; kj++)
          if (in->u.poly_case.keys[kj] == in->u.poly_case.keys[ki])
            return "poly_case_int duplicate key";
      }
      return NULL;
    }
    case LIR_RANGE_NEW:
      if (!dv || !av || !bv || in->c_op != -1 || in->nargs != 0)
        return "range_new arity error";
      if (dv->repr.kind != RK_STRUCT || dv->repr.as_ty != TY_RANGE ||
          av->repr.kind != RK_SCALAR || av->repr.as_ty != TY_INT ||
          bv->repr.kind != RK_SCALAR || bv->repr.as_ty != TY_INT)
        return "range_new requires int endpoints and range dst";
      return NULL;
    case LIR_OBJ_NEW: {
      if (!dv || in->a != -1 || in->b != -1 || in->c_op != -1) return "bad obj_new";
      if (in->u.ctor_id < 0 || in->u.ctor_id >= fn->nctors) return "bad obj_new ctor descriptor";
      const LirCtorDesc *ct = &fn->ctors[in->u.ctor_id];
      if (dv->repr.kind != RK_PTR || dv->repr.as_ty != ct->obj_ty)
        return "bad obj_new dst Repr";
      if (in->nargs != ct->nparams) return "obj_new arg count mismatch";
      for (int k = 0; k < in->nargs; k++) {
        int arg_v = in->args[k];
        if (arg_v < 0 || arg_v >= fn->nvals) return "obj_new arg out of range";
        if (ct->param_reprs && !lir_repr_compat(fn->vals[arg_v].repr, ct->param_reprs[k]))
          return "obj_new arg Repr mismatch";
      }
      return NULL;
    }
    case LIR_CLASS_PRESENT_CHK:
      if (in->dst >= 0 || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "class_present_chk arity error";
      if (in->u.cls.id < 0 || !in->u.cls.name || !in->u.cls.name[0] ||
          !lir_str_is_c_lit_safe(in->u.cls.name))
        return "bad class_present_chk";
      return NULL;
    case LIR_OBJ_CLS_ID:
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "obj_cls_id arity error";
      if (dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_INT)
        return "obj_cls_id dst must be int";
      if (av->repr.kind == RK_BOXED) {
        if (in->u.nil_msg != NULL) return "obj_cls_id boxed operand cannot carry nil_msg";
        return NULL;
      }
      if (av->repr.kind != RK_PTR || !ty_is_object(av->repr.as_ty))
        return "obj_cls_id operand must be object pointer or boxed";
      if (in->u.nil_msg && !in->u.nil_msg[0])
        return "obj_cls_id empty nil_msg";
      return NULL;
    case LIR_ARRAY_WIDEN:
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "array_widen arity error";
      if (av->repr.kind != RK_PTR ||
          (av->repr.as_ty != TY_INT_ARRAY && av->repr.as_ty != TY_FLOAT_ARRAY &&
           av->repr.as_ty != TY_STR_ARRAY) ||
          dv->repr.kind != RK_PTR || dv->repr.as_ty != TY_POLY_ARRAY)
        return "bad array_widen types";
      if (dv->non_null && !av->non_null)
        return "array_widen cannot fabricate non_null";
      if (!av->non_null && av->repr.may_nil && !dv->repr.may_nil)
        return "array_widen cannot drop may_nil";
      return NULL;
    case LIR_OBJ_CAST:
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "obj_cast arity error";
      if (dv->repr.kind != RK_PTR || !ty_is_object(dv->repr.as_ty) ||
          av->repr.kind != RK_PTR || !ty_is_object(av->repr.as_ty))
        return "obj_cast requires object pointer operands";
      if (dv->non_null && !av->non_null)
        return "obj_cast cannot fabricate non_null";
      if (!av->non_null && av->repr.may_nil && !dv->repr.may_nil)
        return "obj_cast cannot drop may_nil";
      return NULL;
    case LIR_OBJ_FIELD_GET: {
      if (!dv || !av || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "obj_field_get arity error";
      if (in->u.field.field_id < 0 || in->u.field.field_id >= fn->nfields)
        return "bad obj_field_get descriptor";
      const LirFieldDesc *fd = &fn->fields[in->u.field.field_id];
      if (!fd->c_field || !fd->c_field[0]) return "obj_field_get missing c_field";
      if (av->repr.kind != RK_PTR || av->repr.as_ty != fd->obj_ty)
        return "obj_field_get receiver Repr mismatch";
      if (!lir_repr_compat(dv->repr, fd->repr))
        return "obj_field_get dst Repr mismatch";
      if (!av->non_null && (!in->u.field.nil_msg || !in->u.field.nil_msg[0]))
        return "obj_field_get nullable receiver missing selector";
      return NULL;
    }
    case LIR_OBJ_FIELD_SET: {
      if (in->dst >= 0 || !av || !bv || in->c_op != -1 || in->nargs != 0)
        return "obj_field_set arity error";
      if (in->u.field.field_id < 0 || in->u.field.field_id >= fn->nfields)
        return "bad obj_field_set descriptor";
      const LirFieldDesc *fd = &fn->fields[in->u.field.field_id];
      if (!fd->c_field || !fd->c_field[0])
        return "obj_field_set invalid descriptor";
      if (av->repr.kind != RK_PTR || av->repr.as_ty != fd->obj_ty)
        return "obj_field_set receiver Repr mismatch";
      if (!lir_repr_compat(bv->repr, fd->repr))
        return "obj_field_set value Repr mismatch";
      if (!av->non_null && (!in->u.field.nil_msg || !in->u.field.nil_msg[0]))
        return "obj_field_set nullable receiver missing selector";
      return NULL;
    }
    case LIR_PTR_EQ:
      if (!dv || !av || !bv || in->c_op != -1 || in->nargs != 0)
        return "ptr_eq arity error";
      if (dv->repr.kind != RK_SCALAR || dv->repr.as_ty != TY_BOOL)
        return "ptr_eq dst must be bool";
      if (!((av->repr.kind == RK_PTR && bv->repr.kind == RK_PTR) ||
            (av->repr.kind == RK_BOXED && bv->repr.kind == RK_BOXED)))
        return "ptr_eq operands must be pointers or boxed";
      if (in->u.i != 0 && in->u.i != 1)
        return "ptr_eq invalid polarity";
      return NULL;
    case LIR_LOOP_POLL:
      if (in->dst >= 0 || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "loop_poll arity error";
      return NULL;
    case LIR_EXC_POP:
    case LIR_EXC_LAND:
    case LIR_EXC_RESCUE_EXIT:
      if (in->dst >= 0 || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "exc control op arity error";
      return NULL;
    case LIR_EXC_RESCUE_ENTER:
      if (in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "exc_rescue_enter arity error";
      if (in->dst >= 0 &&
          (!dv || (dv->repr.kind != RK_BOXED &&
                   !(dv->repr.kind == RK_PTR && dv->repr.as_ty == TY_EXCEPTION))))
        return "exc_rescue_enter dst must be boxed or exception ptr";
      return NULL;
    case LIR_EXC_MATCH_STD:
      if (in->dst < 0 || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "exc_match_std arity error";
      if (fn->vals[in->dst].repr.as_ty != TY_BOOL || fn->vals[in->dst].repr.kind != RK_SCALAR)
        return "exc_match_std dst must be scalar bool";
      if (in->u.exc_cls) {
        if (!in->u.exc_cls[0]) return "exc_match_std empty class name";
        for (const char *p = in->u.exc_cls; *p; p++) {
          unsigned char ch = (unsigned char)*p;
          if (ch < 0x20 || ch == '"' || ch == '\\')
            return "exc_match_std unsafe class name";
        }
      }
      return NULL;
    case LIR_EXC_SAVE:
      if (in->dst < 0 || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "exc_save arity error";
      if (fn->vals[in->dst].repr.kind != RK_BOXED)
        return "exc_save dst must be boxed";
      return NULL;
    case LIR_ENSURE_ENTER:
      if (in->dst >= 0 || in->a < 0 || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "ensure_enter arity error";
      if (fn->vals[in->a].repr.kind != RK_BOXED)
        return "ensure_enter operand must be boxed";
      if (in->u.ensure_slot < 0 || in->u.ensure_slot >= fn->n_ensure_slots)
        return "ensure_enter slot out of range";
      return NULL;
    case LIR_ENSURE_EXIT:
      if (in->dst >= 0 || in->a != -1 || in->b != -1 || in->c_op != -1 || in->nargs != 0)
        return "ensure_exit arity error";
      if (in->u.ensure_slot < 0 || in->u.ensure_slot >= fn->n_ensure_slots)
        return "ensure_exit slot out of range";
      return NULL;
  }
  return "unknown instruction op";
}

/* Cooper-Harvey-Kennedy immediate dominators over RPO (O(V+E)).
   Returns NULL on valid graph, or a static error string on the first violation. */
const char *lir_verify(const LirFunc *fn) {
  if (!fn || fn->nblocks <= 0) return "empty function";
  if (fn->blocks[0].nparams != 0) return "entry block has parameters";
  if (fn->is_toplevel && (!fn->abi.ret_void || fn->abi.takes_self))
    return "toplevel must be ret_void with no self";
  int nb = fn->nblocks;
  int *def_bb  = fn->nvals > 0 ? sp_xmalloc(sizeof(int) * (size_t)fn->nvals) : NULL;
  int *def_pos = fn->nvals > 0 ? sp_xmalloc(sizeof(int) * (size_t)fn->nvals) : NULL;
  const LirInst **def_inst = fn->nvals > 0 ? sp_xcalloc((size_t)fn->nvals, sizeof *def_inst) : NULL;
  for (int i = 0; i < fn->nvals; i++) { def_bb[i] = -1; def_pos[i] = -1; }

  const char *err = NULL;
  for (int i = 0; i < fn->nslots && !err; i++) {
    const LirSlotDesc *s1 = &fn->slots[i];
    if (s1->kind != HK_LOCAL) continue;
    for (int j = i + 1; j < fn->nslots; j++) {
      const LirSlotDesc *s2 = &fn->slots[j];
      if (s2->kind == HK_LOCAL && s2->idx == s1->idx && s2->is_cell != s1->is_cell) {
        err = "conflicting is_cell flags on same local slot";
        break;
      }
    }
  }
  for (int i = 0; i < fn->nvals && !err; i++) {
    const Repr vr = fn->vals[i].repr;
    if (vr.as_ty == TY_STRING && vr.kind == RK_PTR && !vr.handle)
      err = "string value missing handle=1";
    else if (fn->vals[i].gc_kind != lir_gc_kind_for(vr))
      err = "GC kind disagrees with value Repr";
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
        def_inst[dv] = &bb->insts[ii];
      }
    }
  }
  for (int bi = 0; bi < nb && !err; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    for (int ii = 0; ii < bb->ninsts && !err; ii++)
      err = lir_verify_inst(fn, &bb->insts[ii], def_inst);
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
      else if (t->kind == LIR_TERM_BRANCH || t->kind == LIR_TERM_TRY) {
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
      else if (t->kind == LIR_TERM_BRANCH || t->kind == LIR_TERM_TRY) {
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
    if (bb->unwind_bb != -1 &&
        (bb->unwind_bb <= 0 || bb->unwind_bb >= nb || bb->unwind_bb == bi ||
         !seen[bb->unwind_bb] || fn->blocks[bb->unwind_bb].nparams != 0)) {
      err = "invalid unwind_bb";
      break;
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
    if (t->is_private && t->kind != LIR_TERM_RAISE_NOMETHOD) {
      err = "is_private only valid on raise_nomethod";
      break;
    }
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
      case LIR_TERM_TRY:
        if (t->edge.nargs != 0 || t->else_edge.nargs != 0)
          err = "try edge must take 0 args";
        else if ((err = lir_verify_edge(fn, bi, &t->edge, def_bb, def_pos, idom)) == NULL)
          err = lir_verify_edge(fn, bi, &t->else_edge, def_bb, def_pos, idom);
        break;
      case LIR_TERM_RAISE:
        if (t->ret_val < -1 || t->ret_val >= fn->nvals) {
          err = "raise value out of range";
        }
        else if (t->exc_cls && !t->exc_cls[0]) {
          err = "raise empty exc_cls";
        }
        else if (t->ret_val < 0 && t->exc_cls) {
          err = "bare raise must not set exc_cls";
        }
        else if (t->ret_val >= 0) {
          if (!lir_use_dominates(fn, t->ret_val, bi, INT_MAX, def_bb, def_pos, idom))
            err = "raise value does not dominate use";
          else if (fn->vals[t->ret_val].repr.kind != RK_PTR ||
                   fn->vals[t->ret_val].repr.as_ty != TY_STRING ||
                   !fn->vals[t->ret_val].repr.handle)
            err = "raise value must be String handle";
        }
        break;
      case LIR_TERM_RAISE_NOMETHOD:
        if (t->ret_val < 0 || t->ret_val >= fn->nvals) {
          err = "raise_nomethod value out of range";
        }
        else if (!t->exc_cls || !t->exc_cls[0] || !lir_str_is_c_lit_safe(t->exc_cls)) {
          err = "raise_nomethod bad selector";
        }
        else if (!lir_use_dominates(fn, t->ret_val, bi, INT_MAX, def_bb, def_pos, idom)) {
          err = "raise_nomethod value does not dominate use";
        }
        else if (fn->vals[t->ret_val].repr.kind != RK_BOXED) {
          err = "raise_nomethod value must be boxed";
        }
        else if (t->nargs < 0 || (t->nargs > 0 && !t->args)) {
          err = "raise_nomethod bad args";
        }
        else {
          for (int k = 0; k < t->nargs && !err; k++) {
            int av = t->args[k];
            if (av < 0 || av >= fn->nvals) err = "raise_nomethod arg out of range";
            else if (!lir_use_dominates(fn, av, bi, INT_MAX, def_bb, def_pos, idom))
              err = "raise_nomethod arg does not dominate use";
            else if (fn->vals[av].repr.kind != RK_BOXED)
              err = "raise_nomethod arg must be boxed";
          }
        }
        break;
      case LIR_TERM_RERAISE:
        if (t->ret_val < -1 || t->ret_val >= fn->nvals) {
          err = "reraise value out of range";
        }
        else if (t->ret_val >= 0) {
          if (!lir_use_dominates(fn, t->ret_val, bi, INT_MAX, def_bb, def_pos, idom))
            err = "reraise value does not dominate use";
          else if (fn->vals[t->ret_val].repr.kind != RK_BOXED)
            err = "reraise value must be boxed";
        }
        break;
      case LIR_TERM_ABORT:
        if (t->ret_val < -1 || t->ret_val >= fn->nvals) {
          err = "abort value out of range";
        }
        else if (t->ret_val >= 0) {
          if (!lir_use_dominates(fn, t->ret_val, bi, INT_MAX, def_bb, def_pos, idom))
            err = "abort value does not dominate use";
          else if (fn->vals[t->ret_val].repr.kind != RK_PTR ||
                   fn->vals[t->ret_val].repr.as_ty != TY_STRING ||
                   !fn->vals[t->ret_val].repr.handle)
            err = "abort message must be String handle";
        }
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

  /* Verify structured exception-region invariants across all reachable blocks:
     every block's entry unwind_bb must match the active handler stack on every
     incoming ordinary edge, handlers begin with LIR_EXC_LAND and record their
     enclosing parent in unwind_bb, pops cannot underflow or precede raising
     operations in the same block (so block-level unwind_bb matches per-inst
     active handler during GC liveness), and returns leave the stack empty. */
  if (!err && fn->blocks[0].unwind_bb != -1)
    err = "entry in protected region";
  for (int bi = 0; bi < nb && !err; bi++) {
    if (!seen[bi]) continue;
    const LirBlock *b = &fn->blocks[bi];
    int active = b->unwind_bb;
    int popped = 0;
    for (int i = 0; i < b->ninsts; i++) {
      LirOp op = b->insts[i].op;
      if (op == LIR_EXC_LAND && (i != 0 || bi == 0)) {
        err = "unexpected landing";
        break;
      }
      if (op == LIR_EXC_POP) {
        if (active < 0) { err = "exception stack underflow"; break; }
        active = fn->blocks[active].unwind_bb;
        popped = 1;
      }
      else if (popped && lir_inst_effects(fn, &b->insts[i]).may_raise) {
        err = "raising instruction after exc_pop in same block";
        break;
      }
    }
    if (err) break;
    const LirTerm *t = &b->term;
    switch (t->kind) {
      case LIR_TERM_RET:
      case LIR_TERM_RET_VOID:
        if (active != -1) err = "return leaves handler installed";
        break;
      case LIR_TERM_RAISE:
      case LIR_TERM_RAISE_NOMETHOD:
      case LIR_TERM_RERAISE:
      case LIR_TERM_ABORT:
        if (popped) err = "raise/reraise/abort after exc_pop in same block";
        break;
      case LIR_TERM_TRY: {
        if (popped) { err = "try after exc_pop in same block"; break; }
        const LirBlock *land = &fn->blocks[t->else_edge.target];
        if (!land->ninsts || land->insts[0].op != LIR_EXC_LAND ||
            land->unwind_bb != active)
          err = "missing landing or inconsistent parent";
        else
          active = t->else_edge.target;
        break;
      }
      default:
        break;
    }
    if (err) break;
    int edges = t->kind == LIR_TERM_SWITCH ? t->ncases + 1 :
                t->kind == LIR_TERM_BRANCH ? 2 :
                (t->kind == LIR_TERM_JMP || t->kind == LIR_TERM_TRY) ? 1 : 0;
    for (int j = 0; j < edges; j++) {
      int target = j == 0 ? t->edge.target :
                   t->kind == LIR_TERM_BRANCH ? t->else_edge.target :
                   t->cases[j - 1].edge.target;
      const LirBlock *dst = &fn->blocks[target];
      if (dst->unwind_bb != active) {
        err = "unwind target disagrees with active handler";
        break;
      }
      if (dst->ninsts && dst->insts[0].op == LIR_EXC_LAND) {
        err = "ordinary edge enters landing";
        break;
      }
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
  free(def_inst);
  free(def_bb);
  free(def_pos);
  return err;
}

/* ---- O(1) Read-only Local & Self Alias Identification ---- */

static void lir_mark_readonly_aliases(LirFunc *fn) {
  int nlocals = fn->nlocals;
  unsigned char *written = nlocals > 0 ? sp_xcalloc((size_t)nlocals, 1) : NULL;
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      if (in->op == LIR_STORE_SLOT && in->u.slot_id >= 0 && in->u.slot_id < fn->nslots) {
        const LirSlotDesc *sl = &fn->slots[in->u.slot_id];
        if (sl->kind == HK_LOCAL && sl->idx >= 0 && sl->idx < nlocals)
          written[sl->idx] = 1;
      }
    }
  }
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      if (in->dst < 0) continue;
      LirVal *dv = &fn->vals[in->dst];
      if (in->op == LIR_LOAD_SELF) {
        if (fn->abi.self_kind != SA_SELF_BOXED)
          dv->alias_kind = LIR_ALIAS_SELF;
      }
      else if (in->op == LIR_LOAD_SLOT && in->u.slot_id >= 0 && in->u.slot_id < fn->nslots) {
        const LirSlotDesc *sl = &fn->slots[in->u.slot_id];
        if (sl->kind == HK_LOCAL && !sl->is_cell && sl->idx >= 0 && sl->idx < nlocals && !written[sl->idx]) {
          dv->alias_kind = LIR_ALIAS_LOCAL;
          dv->alias_slot = sl->idx;
        }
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
  if (bb->unwind_bb >= 0 && bb->unwind_bb < fn->nblocks && live_in[bb->unwind_bb]) {
    const uint64_t *uin = live_in[bb->unwind_bb];
    for (int w = 0; w < mwords; w++) cur[w] |= uin[w];
  }
  switch (bb->term.kind) {
    case LIR_TERM_JMP:
      lir_add_edge_live_m(fn, &bb->term.edge, val_to_m, live_in, mwords, cur);
      break;
    case LIR_TERM_BRANCH:
      lir_add_edge_live_m(fn, &bb->term.edge, val_to_m, live_in, mwords, cur);
      lir_add_edge_live_m(fn, &bb->term.else_edge, val_to_m, live_in, mwords, cur);
      mbs_set(cur, val_to_m, bb->term.cond);
      break;
    case LIR_TERM_TRY:
      lir_add_edge_live_m(fn, &bb->term.edge, val_to_m, live_in, mwords, cur);
      lir_add_edge_live_m(fn, &bb->term.else_edge, val_to_m, live_in, mwords, cur);
      break;
    case LIR_TERM_SWITCH:
      lir_add_edge_live_m(fn, &bb->term.edge, val_to_m, live_in, mwords, cur);
      for (int k = 0; k < bb->term.ncases; k++)
        lir_add_edge_live_m(fn, &bb->term.cases[k].edge, val_to_m, live_in, mwords, cur);
      mbs_set(cur, val_to_m, bb->term.cond);
      break;
    case LIR_TERM_RAISE_NOMETHOD:
      mbs_set(cur, val_to_m, bb->term.ret_val);
      for (int k = 0; k < bb->term.nargs; k++) mbs_set(cur, val_to_m, bb->term.args[k]);
      break;
    case LIR_TERM_RET:
    case LIR_TERM_RAISE:
    case LIR_TERM_RERAISE:
    case LIR_TERM_ABORT:
      mbs_set(cur, val_to_m, bb->term.ret_val);
      break;
    case LIR_TERM_RET_VOID:
    case LIR_TERM_UNREACHABLE:
    case LIR_TERM_NONE:
      break;
  }
}

static void lir_root_if_managed(LirFunc *fn, const unsigned char *is_static_const, int vid) {
  if (vid >= 0 && vid < fn->nvals &&
      !is_static_const[vid] &&
      fn->vals[vid].gc_kind != LIR_GC_NONE &&
      fn->vals[vid].alias_kind == LIR_ALIAS_NONE)
    fn->vals[vid].needs_root = 1;
}

/* True if instruction `in` can execute arbitrary Ruby code or overwrite
   `self`'s ivar `ivar_idx` (or a non-immortal constant when `ivar_idx < 0`).
   Used to prove that a freshly loaded `self->iv_X` (with `self` rooted by the
   caller under Spinel's non-moving GC) or `cst_X` (rooted in globals) stays
   transitively rooted across non-Ruby-calling allocations like Array#push/set. */
static int lir_inst_may_clobber_holder(const LirFunc *fn, const LirInst *in, int ivar_idx) {
  switch (in->op) {
    case LIR_CONST_INT:
    case LIR_CONST_FLOAT:
    case LIR_CONST_BOOL:
    case LIR_CONST_NIL:
    case LIR_CONST_STR:
    case LIR_CONST_SYM:
    case LIR_CONST_CLASS:
    case LIR_LOAD_SELF:
    case LIR_LOAD_SLOT:
    case LIR_BINOP:
    case LIR_UNOP:
    case LIR_BOX:
    case LIR_INT_TO_FLOAT:
    case LIR_OPT_WRAP:
    case LIR_OPT_UNWRAP:
    case LIR_IS_NIL:
    case LIR_TRUTHY:
    case LIR_IS_A_CORE:
    case LIR_ARRAY_ALLOC:
    case LIR_ARRAY_FILL:
    case LIR_ARRAY_GET:
    case LIR_ARRAY_SET:
    case LIR_ARRAY_PUSH:
    case LIR_ARRAY_WIDEN:
    case LIR_HASH_ALLOC:
    case LIR_OBJ_CLS_ID:
    case LIR_OBJ_CAST:
    case LIR_OBJ_FIELD_GET:
    case LIR_PTR_EQ:
    case LIR_CLASS_OF:
    case LIR_RANGE_NEW:
    case LIR_CALL_MATH:
      return 0;
    case LIR_RT_CALL: {
      const LirRtOpSpec *sp = lir_rt_op_spec(in->u.rt_op);
      return !sp || sp->clobbers_h;
    }
    case LIR_STORE_SLOT: {
      if (in->u.slot_id < 0 || in->u.slot_id >= fn->nslots) return 1;
      const LirSlotDesc *sl = &fn->slots[in->u.slot_id];
      if (sl->kind == HK_LOCAL) return 0;
      if (ivar_idx >= 0 && sl->kind == HK_IVAR && sl->idx != ivar_idx) return 0;
      if (ivar_idx < 0 && sl->kind == HK_IVAR) return 0;
      return 1;
    }
    default:
      return 1;
  }
}

/* True if managed value `vid` was loaded from `self->iv_X` (with SA_SELF_PTR)
   or `cst_X` in block `bb` BEFORE `safepoint_ii`, and nothing in
   `[def_ii + 1 .. safepoint_ii]` can clobber that holder slot. */
static int lir_holder_roots_val_at(const LirFunc *fn, const LirBlock *bb,
                                   const int *def_bb, const int *def_ii,
                                   int bi, int safepoint_ii, int vid) {
  if (vid < 0 || vid >= fn->nvals || def_bb[vid] != bi) return 0;
  int di = def_ii[vid];
  if (di < 0 || di >= safepoint_ii) return 0;
  const LirInst *def = &bb->insts[di];
  if (def->op != LIR_LOAD_SLOT || def->u.slot_id < 0 || def->u.slot_id >= fn->nslots) return 0;
  const LirSlotDesc *sl = &fn->slots[def->u.slot_id];
  int ivar_idx = -1;
  if (sl->kind == HK_IVAR) {
    if (fn->abi.self_kind != SA_SELF_PTR) return 0;
    ivar_idx = sl->idx;
  }
  else if (sl->kind == HK_CONST) {
    ivar_idx = -1;
  }
  else {
    return 0;
  }
  for (int k = di + 1; k <= safepoint_ii; k++) {
    if (lir_inst_may_clobber_holder(fn, &bb->insts[k], ivar_idx)) return 0;
  }
  return 1;
}

static void lir_root_protected_operands_at(LirFunc *fn, const LirBlock *bb,
                                           const int *def_bb, const int *def_ii,
                                           int bi, int safepoint_ii,
                                           const unsigned char *is_static_const,
                                           const LirInst *in, unsigned char protect_mask) {
  if ((protect_mask & LIR_PROT_A) && !lir_holder_roots_val_at(fn, bb, def_bb, def_ii, bi, safepoint_ii, in->a))
    lir_root_if_managed(fn, is_static_const, in->a);
  if ((protect_mask & LIR_PROT_B) && !lir_holder_roots_val_at(fn, bb, def_bb, def_ii, bi, safepoint_ii, in->b))
    lir_root_if_managed(fn, is_static_const, in->b);
  if ((protect_mask & LIR_PROT_C) && !lir_holder_roots_val_at(fn, bb, def_bb, def_ii, bi, safepoint_ii, in->c_op))
    lir_root_if_managed(fn, is_static_const, in->c_op);
  if (protect_mask & LIR_PROT_ARGS) {
    for (int k = 0; k < in->nargs; k++)
      if (!lir_holder_roots_val_at(fn, bb, def_bb, def_ii, bi, safepoint_ii, in->args[k]))
        lir_root_if_managed(fn, is_static_const, in->args[k]);
  }
}

static void lir_compute_local_slot_roots(LirFunc *fn) {
  free(fn->local_needs_root);
  fn->local_needs_root = NULL;
  int nl = fn->nlocals;
  if (nl <= 0) return;
  fn->local_needs_root = sp_xcalloc((size_t)nl, 1);

  int has_gc = 0;
  for (int bi = 0; bi < fn->nblocks && !has_gc; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    if (bb->unwind_bb >= 0) { has_gc = 1; break; }
    for (int ii = 0; ii < bb->ninsts; ii++) {
      if (lir_inst_effects(fn, &bb->insts[ii]).may_gc) { has_gc = 1; break; }
    }
  }
  if (!has_gc) return;

  /* Read-only locals aliased directly into SSA values rely on the prologue root. */
  for (int v = 0; v < fn->nvals; v++) {
    if (fn->vals[v].alias_kind == LIR_ALIAS_LOCAL &&
        fn->vals[v].alias_slot >= 0 && fn->vals[v].alias_slot < nl &&
        fn->vals[v].gc_kind != LIR_GC_NONE)
      fn->local_needs_root[fn->vals[v].alias_slot] = 1;
  }

  int lwords = (nl + 63) / 64;
  uint64_t **live_in = sp_xcalloc((size_t)fn->nblocks, sizeof(*live_in));
  uint64_t *cur = sp_xcalloc((size_t)lwords, sizeof(*cur));
  int changed = 1;
  while (changed) {
    changed = 0;
    for (int bi = fn->nblocks - 1; bi >= 0; bi--) {
      const LirBlock *bb = &fn->blocks[bi];
      memset(cur, 0, sizeof(uint64_t) * (size_t)lwords);
      int succs[2];
      int ns = 0;
      if (bb->unwind_bb >= 0 && bb->unwind_bb < fn->nblocks && live_in[bb->unwind_bb])
        for (int w = 0; w < lwords; w++) cur[w] |= live_in[bb->unwind_bb][w];
      const LirTerm *t = &bb->term;
      if (t->kind == LIR_TERM_JMP) { succs[ns++] = t->edge.target; }
      else if (t->kind == LIR_TERM_BRANCH || t->kind == LIR_TERM_TRY) {
        succs[ns++] = t->edge.target; succs[ns++] = t->else_edge.target;
      }
      else if (t->kind == LIR_TERM_SWITCH) {
        if (t->edge.target >= 0 && t->edge.target < fn->nblocks && live_in[t->edge.target])
          for (int w = 0; w < lwords; w++) cur[w] |= live_in[t->edge.target][w];
        for (int k = 0; k < t->ncases; k++) {
          int dt = t->cases[k].edge.target;
          if (dt >= 0 && dt < fn->nblocks && live_in[dt])
            for (int w = 0; w < lwords; w++) cur[w] |= live_in[dt][w];
        }
      }
      for (int s = 0; s < ns; s++) {
        int dt = succs[s];
        if (dt >= 0 && dt < fn->nblocks && live_in[dt])
          for (int w = 0; w < lwords; w++) cur[w] |= live_in[dt][w];
      }
      for (int ii = bb->ninsts - 1; ii >= 0; ii--) {
        const LirInst *in = &bb->insts[ii];
        if ((in->op == LIR_STORE_SLOT || in->op == LIR_LOAD_SLOT) &&
            in->u.slot_id >= 0 && in->u.slot_id < fn->nslots) {
          const LirSlotDesc *sl = &fn->slots[in->u.slot_id];
          if (sl->kind == HK_LOCAL && sl->idx >= 0 && sl->idx < nl) {
            if (in->op == LIR_STORE_SLOT)
              cur[sl->idx >> 6] &= ~(1ULL << (sl->idx & 63));
            else
              cur[sl->idx >> 6] |= (1ULL << (sl->idx & 63));
          }
        }
      }
      for (int w = 0; w < lwords; w++) {
        if (cur[w] == (live_in[bi] ? live_in[bi][w] : 0)) continue;
        if (!live_in[bi]) live_in[bi] = sp_xmalloc(sizeof(uint64_t) * (size_t)lwords);
        memcpy(live_in[bi], cur, sizeof(uint64_t) * (size_t)lwords);
        changed = 1;
        break;
      }
    }
  }

  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    memset(cur, 0, sizeof(uint64_t) * (size_t)lwords);
    if (bb->unwind_bb >= 0 && bb->unwind_bb < fn->nblocks && live_in[bb->unwind_bb])
      for (int w = 0; w < lwords; w++) cur[w] |= live_in[bb->unwind_bb][w];
    const LirTerm *t = &bb->term;
    if (t->kind == LIR_TERM_JMP && t->edge.target >= 0 && t->edge.target < fn->nblocks && live_in[t->edge.target])
      for (int w = 0; w < lwords; w++) cur[w] |= live_in[t->edge.target][w];
    else if (t->kind == LIR_TERM_BRANCH || t->kind == LIR_TERM_TRY) {
      if (t->edge.target >= 0 && t->edge.target < fn->nblocks && live_in[t->edge.target])
        for (int w = 0; w < lwords; w++) cur[w] |= live_in[t->edge.target][w];
      if (t->else_edge.target >= 0 && t->else_edge.target < fn->nblocks && live_in[t->else_edge.target])
        for (int w = 0; w < lwords; w++) cur[w] |= live_in[t->else_edge.target][w];
    }
    else if (t->kind == LIR_TERM_SWITCH) {
      if (t->edge.target >= 0 && t->edge.target < fn->nblocks && live_in[t->edge.target])
        for (int w = 0; w < lwords; w++) cur[w] |= live_in[t->edge.target][w];
      for (int k = 0; k < t->ncases; k++) {
        int dt = t->cases[k].edge.target;
        if (dt >= 0 && dt < fn->nblocks && live_in[dt])
          for (int w = 0; w < lwords; w++) cur[w] |= live_in[dt][w];
      }
    }
    if (bb->unwind_bb >= 0 &&
        (t->kind == LIR_TERM_TRY || t->kind == LIR_TERM_RAISE ||
         t->kind == LIR_TERM_RAISE_NOMETHOD || t->kind == LIR_TERM_RERAISE ||
         t->kind == LIR_TERM_ABORT)) {
      for (int w = 0; w < lwords; w++) {
        uint64_t bits = cur[w];
        while (bits) {
          int bit = __builtin_ctzll(bits);
          int li = (w << 6) + bit;
          if (li < nl) fn->local_needs_root[li] = 1;
          bits &= bits - 1;
        }
      }
    }
    for (int ii = bb->ninsts - 1; ii >= 0; ii--) {
      const LirInst *in = &bb->insts[ii];
      LirEffects ef = lir_inst_effects(fn, in);
      if (ef.may_gc || (bb->unwind_bb >= 0 && ef.may_raise)) {
        for (int w = 0; w < lwords; w++) {
          uint64_t bits = cur[w];
          while (bits) {
            int bit = __builtin_ctzll(bits);
            int li = (w << 6) + bit;
            if (li < nl) fn->local_needs_root[li] = 1;
            bits &= bits - 1;
          }
        }
      }
      if ((in->op == LIR_STORE_SLOT || in->op == LIR_LOAD_SLOT) &&
          in->u.slot_id >= 0 && in->u.slot_id < fn->nslots) {
        const LirSlotDesc *sl = &fn->slots[in->u.slot_id];
        if (sl->kind == HK_LOCAL && sl->idx >= 0 && sl->idx < nl) {
          if (in->op == LIR_STORE_SLOT)
            cur[sl->idx >> 6] &= ~(1ULL << (sl->idx & 63));
          else
            cur[sl->idx >> 6] |= (1ULL << (sl->idx & 63));
        }
      }
    }
  }
  for (int bi = 0; bi < fn->nblocks; bi++) free(live_in[bi]);
  free(live_in);
  free(cur);
}

void lir_compute_gc_roots(LirFunc *fn) {
  if (!fn || fn->nvals == 0 || fn->nblocks == 0) return;
  lir_mark_readonly_aliases(fn);
  lir_compute_local_slot_roots(fn);
  for (int i = 0; i < fn->nvals; i++) fn->vals[i].needs_root = 0;

  /* Static values (LIR_CONST_NIL, frozen LIR_CONST_STR, scalar boxes, and
     OBJ_CASTs of externally rooted pointers like `self`) never need stack GC roots. */
  unsigned char *is_static_const = sp_xcalloc((size_t)fn->nvals, 1);
  int *def_bb = sp_xmalloc(sizeof(int) * (size_t)fn->nvals);
  int *def_ii = sp_xmalloc(sizeof(int) * (size_t)fn->nvals);
  for (int i = 0; i < fn->nvals; i++) { def_bb[i] = -1; def_ii[i] = -1; }
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      if (in->dst >= 0 && in->dst < fn->nvals) {
        def_bb[in->dst] = bi;
        def_ii[in->dst] = ii;
        if (in->op == LIR_CONST_NIL || (in->op == LIR_CONST_STR && in->u.str.frozen) ||
            (in->op == LIR_BOX && in->a >= 0 && in->a < fn->nvals &&
             fn->vals[in->a].repr.kind != RK_BOXED && !fn->vals[in->a].repr.big &&
             (fn->vals[in->a].repr.as_ty == TY_INT || fn->vals[in->a].repr.as_ty == TY_FLOAT ||
              fn->vals[in->a].repr.as_ty == TY_BOOL || fn->vals[in->a].repr.as_ty == TY_SYMBOL ||
              fn->vals[in->a].repr.as_ty == TY_NIL)))
          is_static_const[in->dst] = 1;
      }
    }
  }
  /* Propagate external-root property through pointer-identity LIR_OBJ_CASTs. */
  for (int changed = 1; changed; ) {
    changed = 0;
    for (int bi = 0; bi < fn->nblocks; bi++) {
      const LirBlock *bb = &fn->blocks[bi];
      for (int ii = 0; ii < bb->ninsts; ii++) {
        const LirInst *in = &bb->insts[ii];
        if (in->op == LIR_OBJ_CAST && in->dst >= 0 && !is_static_const[in->dst] &&
            in->a >= 0 && in->a < fn->nvals &&
            (is_static_const[in->a] || fn->vals[in->a].alias_kind == LIR_ALIAS_SELF)) {
          is_static_const[in->dst] = 1;
          changed = 1;
        }
      }
    }
  }

  int nmanaged = 0;
  for (int v = 0; v < fn->nvals; v++) {
    if (!is_static_const[v] && fn->vals[v].gc_kind != LIR_GC_NONE && fn->vals[v].alias_kind == LIR_ALIAS_NONE)
      nmanaged++;
  }
  if (nmanaged == 0) { free(def_ii); free(def_bb); free(is_static_const); return; }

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
    if (bb->unwind_bb >= 0 &&
        (bb->term.kind == LIR_TERM_TRY || bb->term.kind == LIR_TERM_RAISE ||
         bb->term.kind == LIR_TERM_RAISE_NOMETHOD || bb->term.kind == LIR_TERM_RERAISE ||
         bb->term.kind == LIR_TERM_ABORT)) {
      for (int w = 0; w < mwords; w++) {
        uint64_t bits = cur[w];
        while (bits) {
          int bit = __builtin_ctzll(bits);
          int idx = (w << 6) + bit;
          if (idx < nmanaged) fn->vals[m_to_val[idx]].needs_root = 1;
          bits &= bits - 1;
        }
      }
    }
    for (int ii = bb->ninsts - 1; ii >= 0; ii--) {
      const LirInst *in = &bb->insts[ii];
      LirEffects ef = lir_inst_effects(fn, in);
      if (ef.may_gc || (bb->unwind_bb >= 0 && ef.may_raise)) {
        int dst_m = (in->dst >= 0) ? val_to_m[in->dst] : -1;
        for (int w = 0; w < mwords; w++) {
          uint64_t bits = cur[w];
          while (bits) {
            int bit = __builtin_ctzll(bits);
            int idx = (w << 6) + bit;
            if (idx != dst_m && idx < nmanaged) {
              int vid = m_to_val[idx];
              if (!lir_holder_roots_val_at(fn, bb, def_bb, def_ii, bi, ii, vid))
                fn->vals[vid].needs_root = 1;
            }
            bits &= bits - 1;
          }
        }
        lir_root_protected_operands_at(fn, bb, def_bb, def_ii, bi, ii, is_static_const, in, ef.protect_mask);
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
  free(def_ii);
  free(def_bb);
  free(is_static_const);
}

/* ---- Separated Expression-Inlining & Physical Frame Planner ---- */

int lir_inst_is_pure_const(const LirInst *in) {
  switch (in->op) {
    case LIR_CONST_INT:
    case LIR_CONST_FLOAT:
    case LIR_CONST_BOOL:
    case LIR_CONST_NIL:
    case LIR_CONST_SYM:
    case LIR_CONST_CLASS:
      return 1;
    case LIR_CONST_STR:
      return in->u.str.frozen != 0;
    default:
      return 0;
  }
}

int lir_inst_is_pure_inline_op(const LirFunc *fn, const LirInst *in) {
  switch (in->op) {
    case LIR_INT_TO_FLOAT:
    case LIR_OPT_WRAP:
    case LIR_IS_NIL:
    case LIR_TRUTHY:
      return 1;
    case LIR_UNOP:
      if (in->u.unop == LUN_NOT || in->u.unop == LUN_BNOT) return 1;
      if (in->u.unop == LUN_NEG && fn->vals[in->a].repr.as_ty == TY_FLOAT) return 1;
      return 0;
    case LIR_BINOP: {
      const LirVal *av = &fn->vals[in->a];
      const LirVal *bv = &fn->vals[in->b];
      LirBinOp bop = in->u.binop;
      if (av->repr.kind == RK_OPT || bv->repr.kind == RK_OPT) return 0;
      if (av->repr.as_ty == TY_STRING) return 0;
      if (av->repr.as_ty == TY_INT && bv->repr.as_ty == TY_INT) {
        return bop == LBIN_EQ || bop == LBIN_NE || bop == LBIN_LT || bop == LBIN_LE ||
               bop == LBIN_GT || bop == LBIN_GE || bop == LBIN_BAND || bop == LBIN_BOR ||
               bop == LBIN_BXOR;
      }
      if (av->repr.as_ty == TY_FLOAT && bv->repr.as_ty == TY_FLOAT)
        return bop != LBIN_MOD;
      if (av->repr.as_ty == TY_BOOL)
        return bop == LBIN_EQ || bop == LBIN_NE || bop == LBIN_BAND || bop == LBIN_BOR || bop == LBIN_BXOR;
      if (av->repr.as_ty == TY_SYMBOL)
        return bop == LBIN_EQ || bop == LBIN_NE;
      return 0;
    }
    default:
      return 0;
  }
}

static void lir_mark_use(int vid, int bb_id, int *use_cnt, int *use_bb,
                         unsigned char *multi_print, int is_multi) {
  if (vid < 0) return;
  use_cnt[vid]++;
  if (use_bb[vid] == -1) use_bb[vid] = bb_id;
  else if (use_bb[vid] != bb_id) use_bb[vid] = -2;
  if (is_multi) multi_print[vid] = 1;
}

void lir_frame_plan_free(LirFramePlan *plan) {
  if (!plan) return;
  free(plan->def_inst);
  free(plan->defined);
  free(plan->inlined);
  free(plan->home);
  free(plan->def_bb);
  free(plan->def_ii);
  free(plan->end_ii);
  free(plan->dead_hc_load);
  free(plan->spec_add);
  free(plan->fused_uw);
  memset(plan, 0, sizeof *plan);
}

static int lir_plan_find_hc_idx(const LirFramePlan *plan, int val_id) {
  if (!plan || plan->nhc <= 0 || val_id < 0 || val_id >= plan->nvals) return -1;
  const LirInst *def = plan->def_inst[val_id];
  if (!def || def->op != LIR_LOAD_SLOT) return -1;
  for (int k = 0; k < plan->nhc; k++)
    if (plan->hc_slot[k] == def->u.slot_id) return k;
  return -1;
}

/* Compute safe pure C expression inlining AND physical home assignments with
   exact intra-block materialized last-use intervals.
   - An intra-block rooted value v defined at def_ii[v] and consumed only by
     materialized instructions in the same block has interval [def_ii[v], last+1).
     Using last+1 keeps operands alive and protected through their last consuming
     instruction (even when that instruction allocates and writes a new result).
   - Any use in a terminator or an inlined expression pins end_ii[v] to bb->ninsts.
   - Block parameters and cross-block values always keep dedicated physical homes. */
void lir_plan_frame(const LirFunc *fn, LirFramePlan *plan) {
  memset(plan, 0, sizeof *plan);
  int nv = fn ? fn->nvals : 0;
  plan->nvals = nv;
  if (nv <= 0) return;

  plan->def_inst = sp_xcalloc((size_t)nv, sizeof *plan->def_inst);
  plan->defined  = sp_xcalloc((size_t)nv, 1);
  plan->inlined  = sp_xcalloc((size_t)nv, 1);
  plan->home     = sp_xmalloc(sizeof(int) * (size_t)nv);
  plan->def_bb   = sp_xmalloc(sizeof(int) * (size_t)nv);
  plan->def_ii   = sp_xmalloc(sizeof(int) * (size_t)nv);
  plan->end_ii   = sp_xmalloc(sizeof(int) * (size_t)nv);

  int *use_cnt = sp_xcalloc((size_t)nv, sizeof(int));
  int *use_bb  = sp_xmalloc(sizeof(int) * (size_t)nv);
  unsigned char *multi = sp_xcalloc((size_t)nv, 1);
  for (int i = 0; i < nv; i++) {
    plan->home[i] = i;
    plan->def_bb[i] = -1;
    plan->def_ii[i] = -1;
    plan->end_ii[i] = -1;
    use_bb[i] = -1;
  }

  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    for (int pi = 0; pi < bb->nparams; pi++) {
      int pv = bb->params[pi];
      plan->defined[pv] = 1;
      plan->def_bb[pv] = bi;
      plan->def_ii[pv] = -1;
    }
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      if (in->dst >= 0) {
        plan->def_inst[in->dst] = in;
        plan->defined[in->dst] = 1;
        plan->def_bb[in->dst] = bi;
        plan->def_ii[in->dst] = ii;
      }
      int ma = 0, mb = 0, mc = 0;
      switch (in->op) {
        case LIR_BINOP:
          if (fn->vals[in->a].repr.kind == RK_OPT || fn->vals[in->b].repr.kind == RK_OPT ||
              fn->vals[in->a].repr.as_ty == TY_STRING) { ma = 1; mb = 1; }
          break;
        case LIR_OPT_UNWRAP:
        case LIR_BOX:
        case LIR_UNBOX:
        case LIR_TO_S:
        case LIR_IS_A_CORE:
          ma = 1;
          break;
        case LIR_STR_APPEND:
        case LIR_ARRAY_FILL:
          ma = 1; mb = 1;
          break;
        case LIR_STORE_SLOT:
          if (in->u.slot_id >= 0 && in->u.slot_id < fn->nslots &&
              fn->slots[in->u.slot_id].kind == HK_IVAR && fn->slots[in->u.slot_id].is_opt)
            ma = 1;
          break;
        case LIR_ARRAY_GET:
        case LIR_ARRAY_SET:
        case LIR_ARRAY_PUSH:
        case LIR_HASH_GET:
        case LIR_HASH_HAS_KEY:
          if (!fn->vals[in->a].non_null) ma = 1;
          if (in->op == LIR_ARRAY_SET && in->b >= 0 &&
              (fn->vals[in->b].repr.kind == RK_OPT || fn->vals[in->b].repr.kind == RK_BOXED)) {
            ma = 1; mb = 1;
          }
          if (in->op == LIR_ARRAY_SET && in->c_op >= 0 &&
              fn->vals[in->c_op].repr.kind == RK_BOXED) {
            ma = 1; mc = 1;
          }
          break;
        case LIR_HASH_SET:
          if (!fn->vals[in->a].non_null || !in->u.skip_frozen) ma = 1;
          break;
        case LIR_OBJ_FIELD_GET:
          if (in->u.field.field_id >= 0 && in->u.field.field_id < fn->nfields &&
              (!fn->vals[in->a].non_null || fn->fields[in->u.field.field_id].is_opt))
            ma = 1;
          break;
        case LIR_OBJ_FIELD_SET:
          ma = 1;
          if (in->u.field.field_id >= 0 && in->u.field.field_id < fn->nfields &&
              fn->fields[in->u.field.field_id].is_opt)
            mb = 1;
          break;
        case LIR_CALL_DIRECT:
          if (in->a >= 0 && !fn->vals[in->a].non_null) ma = 1;
          break;
        case LIR_PROC_CALL:
          ma = 1;
          break;
        case LIR_OBJ_CLS_ID:
          if (in->a >= 0 && (fn->vals[in->a].repr.kind == RK_BOXED || !fn->vals[in->a].non_null)) ma = 1;
          break;
        case LIR_CLASS_OF:
          if (in->a >= 0 && !fn->vals[in->a].non_null) ma = 1;
          break;
        case LIR_ARRAY_WIDEN:
          if (in->a >= 0 && !fn->vals[in->a].non_null) ma = 1;
          break;
        case LIR_CALL_OP: {
          const BuiltinOp *row = in->u.bop.row;
          if (!row || row->prim == BP_ZERO_TEMPLATE || row->prim == BP_STR_SETBYTE ||
              row->prim == BP_ARR_CLEAR || row->prim == BP_ARR_ROTATE_BANG ||
              row->prim == BP_ARR_REVERSE_BANG ||
              row->prim == BP_ARR_FILL || row->prim == BP_ARR_CONCAT ||
              row->prim == BP_ARR_SLICE_BANG2 || row->prim == BP_ARR_MIN ||
              row->prim == BP_ARR_MAX || row->prim == BP_ARR_INCLUDE ||
              row->prim == BP_HASH_DELETE || row->prim == BP_RANGE_COVER_POLY ||
              row->prim == BP_RANGE_INCLUDE || !fn->vals[in->a].non_null) ma = 1;
          if (row && (row->prim == BP_ARR_FILL || row->prim == BP_ARR_CONCAT ||
                      row->prim == BP_ARR_SLICE_BANG2 || row->prim == BP_RANGE_COVER_POLY ||
                      row->prim == BP_RANGE_INCLUDE) && in->b >= 0) mb = 1;
          else if (row && (row->prim == BP_STR_PLUS || row->prim == BP_STR_INCLUDE ||
                           row->prim == BP_STR_START_WITH || row->prim == BP_STR_END_WITH ||
                           row->prim == BP_STR_SPLIT || row->prim == BP_STR_INDEX ||
                           row->prim == BP_STR_GSUB2 || row->prim == BP_ARR_JOIN ||
                           row->prim == BP_ARR_INCLUDE || row->prim == BP_HASH_DELETE) &&
                   in->b >= 0 && !fn->vals[in->b].non_null) mb = 1;
          if (row && row->prim == BP_ARR_SLICE_BANG2 && in->c_op >= 0)
            mc = 1;
          else if (row && row->prim == BP_STR_GSUB2 &&
                   in->c_op >= 0 && !fn->vals[in->c_op].non_null)
            mc = 1;
          break;
        }
        case LIR_POLY_SLICE2:
          ma = 1;
          if (in->u.i == 1) { mb = 1; mc = 1; }
          break;
        case LIR_POLY_CASE_INT:
        case LIR_ENSURE_ENTER:
          ma = 1;
          break;
        default:
          break;
      }
      lir_mark_use(in->a, bi, use_cnt, use_bb, multi, ma);
      lir_mark_use(in->b, bi, use_cnt, use_bb, multi, mb);
      lir_mark_use(in->c_op, bi, use_cnt, use_bb, multi, mc);
      int margs = (in->op == LIR_PROC_CALL);
      for (int k = 0; k < in->nargs; k++)
        lir_mark_use(in->args[k], bi, use_cnt, use_bb, multi, margs);
    }
    const LirTerm *t = &bb->term;
    if (t->kind == LIR_TERM_JMP) {
      for (int k = 0; k < t->edge.nargs; k++)
        lir_mark_use(t->edge.args[k], bi, use_cnt, use_bb, multi, 1);
    }
    else if (t->kind == LIR_TERM_BRANCH) {
      lir_mark_use(t->cond, bi, use_cnt, use_bb, multi, 0);
      for (int k = 0; k < t->edge.nargs; k++)
        lir_mark_use(t->edge.args[k], bi, use_cnt, use_bb, multi, 1);
      for (int k = 0; k < t->else_edge.nargs; k++)
        lir_mark_use(t->else_edge.args[k], bi, use_cnt, use_bb, multi, 1);
    }
    else if (t->kind == LIR_TERM_SWITCH) {
      lir_mark_use(t->cond, bi, use_cnt, use_bb, multi, 0);
      for (int k = 0; k < t->edge.nargs; k++)
        lir_mark_use(t->edge.args[k], bi, use_cnt, use_bb, multi, 1);
      for (int c = 0; c < t->ncases; c++)
        for (int k = 0; k < t->cases[c].edge.nargs; k++)
          lir_mark_use(t->cases[c].edge.args[k], bi, use_cnt, use_bb, multi, 1);
    }
    else if (t->kind == LIR_TERM_RET || t->kind == LIR_TERM_RAISE ||
             t->kind == LIR_TERM_RAISE_NOMETHOD || t->kind == LIR_TERM_RERAISE ||
             t->kind == LIR_TERM_ABORT) {
      int m = ((t->kind == LIR_TERM_RAISE || t->kind == LIR_TERM_ABORT) &&
               t->ret_val >= 0 && !fn->vals[t->ret_val].non_null) ? 1 : 0;
      lir_mark_use(t->ret_val, bi, use_cnt, use_bb, multi, m);
      if (t->kind == LIR_TERM_RAISE_NOMETHOD)
        for (int k = 0; k < t->nargs; k++) lir_mark_use(t->args[k], bi, use_cnt, use_bb, multi, 0);
    }
  }

  unsigned char *depth = sp_xcalloc((size_t)nv, 1);
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      int v = in->dst;
      if (v < 0 || fn->vals[v].alias_kind != LIR_ALIAS_NONE || fn->vals[v].needs_root) continue;
      if (lir_inst_is_pure_const(in)) {
        plan->inlined[v] = 1;
        depth[v] = 0;
        continue;
      }
      if (use_cnt[v] == 1 && use_bb[v] == bi && !multi[v] && lir_inst_is_pure_inline_op(fn, in)) {
        unsigned char da = (in->a >= 0 && plan->inlined[in->a]) ? depth[in->a] : 0;
        unsigned char db = (in->b >= 0 && plan->inlined[in->b]) ? depth[in->b] : 0;
        unsigned char d = (da > db ? da : db) + 1;
        if (d <= 3) {
          plan->inlined[v] = 1;
          depth[v] = d;
        }
      }
    }
  }

  /* Compute conservative materialized last-use index per value within its defining block. */
  int *last_mat = sp_xcalloc((size_t)nv, sizeof(int));
  int *seen_mat = sp_xcalloc((size_t)nv, sizeof(int));
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      if (in->dst >= 0 && plan->inlined[in->dst]) continue;
      for (int k = -3; k < in->nargs; k++) {
        int a = k == -3 ? in->a : k == -2 ? in->b : k == -1 ? in->c_op : in->args[k];
        if (a < 0) continue;
        seen_mat[a]++;
        last_mat[a] = ii + 1;
      }
    }
  }

  /* Assign physical homes for intra-block values (both rooted and non-rooted,
     keeping rooted and non-rooted pools disjoint), reusing a free home of exact
     matching C storage type once its previous occupant's last materialized use
     has completed (`until[p] <= ii`). */
  int *pool = sp_xmalloc(sizeof(int) * (size_t)nv);
  int *until = sp_xcalloc((size_t)nv, sizeof(int));
  int pool_sz = 0;
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    int n_used = 0;
    for (int ii = 0; ii < bb->ninsts; ii++) {
      int v = bb->insts[ii].dst;
      if (v < 0 || use_bb[v] != bi ||
          fn->vals[v].alias_kind != LIR_ALIAS_NONE || plan->inlined[v])
        continue;
      int end_pos = (seen_mat[v] == use_cnt[v] && use_cnt[v] > 0) ? last_mat[v] : bb->ninsts;
      if (end_pos <= ii) end_pos = ii + 1;
      plan->end_ii[v] = end_pos;
      const LirVal *vv = &fn->vals[v];
      int found = -1;
      for (int p = 0; p < pool_sz; p++) {
        if (until[p] > ii) continue;
        const LirVal *pv = &fn->vals[pool[p]];
        if (pv->needs_root == vv->needs_root &&
            pv->gc_kind == vv->gc_kind &&
            pv->repr.as_ty == vv->repr.as_ty &&
            pv->repr.kind == vv->repr.kind) {
          found = p;
          break;
        }
      }
      if (found < 0) {
        found = pool_sz++;
        pool[found] = v;
      }
      until[found] = end_pos;
      plan->home[v] = pool[found];
      n_used++;
    }
    if (n_used > 0) memset(until, 0, (size_t)pool_sz * sizeof(int));
  }

  for (int v = 0; v < nv; v++) {
    const LirVal *vv = &fn->vals[v];
    if (!plan->defined[v] || !vv->needs_root || vv->alias_kind != LIR_ALIAS_NONE) continue;
    plan->n_logical_roots++;
    if (plan->home[v] == v) plan->n_physical_roots++;
  }

  free(until);
  free(pool);
  free(seen_mat);
  free(last_mat);
  free(depth);
  free(multi);
  /* Plan read-only loop array-header caches, dead-load elision, fused checked
     unwraps, and speculative small-offset index adds as explicit IR plan fields
     using unified LirEffects.mutates_array (verified by lir_verify_frame_plan). */
  int has_try = 0, has_loop = 0, arrays_ro = 1;
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    if (bb->term.kind == LIR_TERM_TRY) { has_try = 1; arrays_ro = 0; }
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      if (in->op == LIR_LOOP_POLL) { has_loop = 1; continue; }
      if (arrays_ro) {
        LirEffects ef = lir_inst_effects(fn, in);
        if (ef.may_gc || ef.mutates_array) arrays_ro = 0;
      }
    }
  }
  if (arrays_ro && has_loop && !has_try) {
    unsigned char *slot_wr = fn->nslots > 0 ? sp_xcalloc((size_t)fn->nslots, 1) : NULL;
    for (int bi = 0; bi < fn->nblocks; bi++) {
      for (int ii = 0; ii < fn->blocks[bi].ninsts; ii++) {
        const LirInst *in = &fn->blocks[bi].insts[ii];
        if (in->op == LIR_STORE_SLOT && in->u.slot_id >= 0 && in->u.slot_id < fn->nslots)
          slot_wr[in->u.slot_id] = 1;
      }
    }
    for (int bi = 0; bi < fn->nblocks && plan->nhc < 4; bi++) {
      for (int ii = 0; ii < fn->blocks[bi].ninsts && plan->nhc < 4; ii++) {
        const LirInst *in = &fn->blocks[bi].insts[ii];
        if (in->op != LIR_ARRAY_GET || in->a < 0 || in->a >= nv) continue;
        TyKind at = fn->vals[in->a].repr.as_ty;
        if (at != TY_INT_ARRAY && at != TY_FLOAT_ARRAY) continue;
        const LirInst *def = plan->def_inst[in->a];
        if (!def || def->op != LIR_LOAD_SLOT || def->u.slot_id < 0 || def->u.slot_id >= fn->nslots)
          continue;
        int sid = def->u.slot_id;
        if (slot_wr && slot_wr[sid]) continue;
        const LirSlotDesc *sl = &fn->slots[sid];
        if ((sl->kind != HK_IVAR && sl->kind != HK_LOCAL && sl->kind != HK_CONST) ||
            sl->const_init_guard || sl->is_cell)
          continue;
        if (sl->kind == HK_CONST) {
          if (fn->is_toplevel) continue;
          int aliased_wr = 0;
          for (int w = 0; slot_wr && w < fn->nslots; w++) {
            if (slot_wr[w] && fn->slots[w].kind == HK_CONST &&
                fn->slots[w].c_name && sl->c_name &&
                strcmp(fn->slots[w].c_name, sl->c_name) == 0) {
              aliased_wr = 1;
              break;
            }
          }
          if (aliased_wr) continue;
        }
        int dup = 0;
        for (int k = 0; k < plan->nhc; k++) if (plan->hc_slot[k] == sid) { dup = 1; break; }
        if (!dup) {
          plan->hc_slot[plan->nhc] = sid;
          plan->hc_ty[plan->nhc] = at;
          plan->nhc++;
        }
      }
    }
    free(slot_wr);
    if (plan->nhc > 0) {
      int *hc_uc = sp_xcalloc((size_t)nv, sizeof(int));
      for (int bi = 0; bi < fn->nblocks; bi++) {
        const LirBlock *bb = &fn->blocks[bi];
        for (int ii = 0; ii < bb->ninsts; ii++) {
          const LirInst *in = &bb->insts[ii];
          if (in->op == LIR_ARRAY_GET && in->a >= 0 && in->a < nv &&
              (fn->vals[in->a].repr.as_ty == TY_INT_ARRAY || fn->vals[in->a].repr.as_ty == TY_FLOAT_ARRAY) &&
              lir_plan_find_hc_idx(plan, in->a) >= 0)
            hc_uc[in->a]++;
        }
      }
      plan->dead_hc_load = sp_xcalloc((size_t)nv, 1);
      for (int v = 0; v < nv; v++) {
        const LirInst *def = plan->def_inst[v];
        if (def && def->op == LIR_LOAD_SLOT && lir_plan_find_hc_idx(plan, v) >= 0 &&
            hc_uc[v] == use_cnt[v] && !fn->vals[v].needs_root &&
            fn->vals[v].alias_kind == LIR_ALIAS_NONE)
          plan->dead_hc_load[v] = 1;
      }
      plan->fused_uw = sp_xcalloc((size_t)nv, sizeof(const LirInst *));
      if (!fn->promote_mode) plan->spec_add = sp_xcalloc((size_t)nv, 1);
      for (int bi = 0; bi < fn->nblocks; bi++) {
        const LirBlock *bb = &fn->blocks[bi];
        for (int ii = 0; ii < bb->ninsts; ii++) {
          const LirInst *in = &bb->insts[ii];
          if (in->op != LIR_ARRAY_GET || in->a < 0 || in->a >= nv) continue;
          TyKind at = fn->vals[in->a].repr.as_ty;
          if ((at != TY_INT_ARRAY && at != TY_FLOAT_ARRAY) || lir_plan_find_hc_idx(plan, in->a) < 0) continue;
          if (plan->spec_add && ii > 0) {
            int idx_v = in->b;
            const LirInst *prev = &bb->insts[ii - 1];
            if (idx_v >= 0 && use_cnt[idx_v] == 1 &&
                prev->dst == idx_v && prev->op == LIR_BINOP && prev->u.binop == LBIN_ADD &&
                prev->a >= 0 && prev->b >= 0 &&
                fn->vals[prev->a].repr.as_ty == TY_INT && fn->vals[prev->a].repr.kind == RK_SCALAR) {
              const LirInst *kdef = plan->def_inst[prev->b];
              if (kdef && kdef->op == LIR_CONST_INT && kdef->u.i >= -1024 && kdef->u.i <= 1024)
                plan->spec_add[idx_v] = 1;
            }
          }
          if (in->u.get.opt && in->dst >= 0 && use_cnt[in->dst] == 1 &&
              !plan->inlined[in->dst] && !fn->vals[in->dst].needs_root &&
              ii + 1 < bb->ninsts) {
            const LirInst *next = &bb->insts[ii + 1];
            if (next->op == LIR_OPT_UNWRAP && next->a == in->dst &&
                next->dst >= 0 && !plan->inlined[next->dst] &&
                fn->vals[next->dst].alias_kind == LIR_ALIAS_NONE)
              plan->fused_uw[in->dst] = next;
          }
        }
      }
      free(hc_uc);
    }
  }

  free(use_bb);
  free(use_cnt);
}

/* Independent frame-plan invariant checker: re-walks every instruction, inlined
   use, terminator, and edge in `fn` to prove that physical home reuse never
   aliases mismatched storage types/root flags, block parameters, cross-block
   values, or overlapping live intervals (checking both canonical homes and
   their aliases). */
static const char *lir_vfp_check_use(const LirFramePlan *plan, const int *home_cnt,
                                     int vid, int use_bb, int use_pos) {
  if (vid < 0) return NULL;
  if (vid >= plan->nvals) return "frame plan use out of range";
  int h = plan->home[vid];
  if (home_cnt[h] <= 1) return NULL;
  if (plan->def_bb[vid] != use_bb) return "shared home used outside defining block";
  if (use_pos >= plan->end_ii[vid]) return "shared home used past recorded interval end";
  return NULL;
}

const char *lir_verify_frame_plan(const LirFunc *fn, const LirFramePlan *plan) {
  if (!fn || !plan || plan->nvals != fn->nvals) return "frame plan size mismatch";
  int nv = fn->nvals;
  if (nv == 0) return NULL;

  int *home_cnt = sp_xcalloc((size_t)nv, sizeof(int));
  const char *err = NULL;
  for (int v = 0; v < nv && !err; v++) {
    int h = plan->home[v];
    if (h < 0 || h >= nv) { err = "frame home out of range"; break; }
    if (plan->home[h] != h) { err = "frame home is not canonical"; break; }
    home_cnt[h]++;
    if (h != v) {
      const LirVal *vv = &fn->vals[v], *hv = &fn->vals[h];
      if (vv->needs_root != hv->needs_root ||
          vv->gc_kind != hv->gc_kind || vv->repr.as_ty != hv->repr.as_ty ||
          vv->repr.kind != hv->repr.kind)
        err = "frame home C storage type mismatch";
    }
  }
  /* Verify every inlined value is an unrooted, non-aliased, instruction-defined
     pure constant or pure inlineable op (never undefined, a block parameter, or
     a collecting producer). Non-constant inlined ops must be single-use within
     their defining block (matching lir_plan_frame's locality invariant so
     cross-block home reuse cannot clobber their operands). */
  for (int v = 0; v < nv && !err; v++) {
    if (!plan->inlined[v]) continue;
    const LirInst *in = plan->def_inst[v];
    if (!plan->defined[v] || !in || in->dst != v ||
        fn->vals[v].needs_root || fn->vals[v].alias_kind != LIR_ALIAS_NONE ||
        !(lir_inst_is_pure_const(in) || lir_inst_is_pure_inline_op(fn, in))) {
      err = "invalid inline producer";
      break;
    }
  }
  for (int bi = 0; bi < fn->nblocks && !err; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    for (int p = 0; p < bb->nparams; p++) {
      int pv = bb->params[p];
      if (pv >= 0 && pv < nv && plan->inlined[pv]) {
        err = "block param cannot be inlined";
        break;
      }
    }
  }
  /* Every member of a shared home (including the canonical home itself!) must be
     an instruction-defined, non-inlined, non-aliased intra-block value with a
     valid interval [def_ii, end_ii). */
  for (int v = 0; v < nv && !err; v++) {
    if (home_cnt[plan->home[v]] <= 1) continue;
    if (!plan->defined[v] || plan->inlined[v] || fn->vals[v].alias_kind != LIR_ALIAS_NONE ||
        plan->def_bb[v] < 0 || plan->def_ii[v] < 0 || plan->end_ii[v] <= plan->def_ii[v])
      err = "shared home includes block param, cross-block, inlined, or invalid-interval value";
  }
  /* Re-verify every actual use in fn against the recorded [def_ii, end_ii), and
     enforce single-use intra-block locality for non-constant inlined ops. */
  int *inl_uses = sp_xcalloc((size_t)nv, sizeof(int));
#define LIR_VFP_USE(val, blk, pos) do { \
    int _uv = (val); \
    if ((err = lir_vfp_check_use(plan, home_cnt, _uv, (blk), (pos)))) break; \
    if (_uv >= 0 && _uv < nv && plan->inlined[_uv] && \
        plan->def_inst[_uv] && !lir_inst_is_pure_const(plan->def_inst[_uv])) { \
      if (plan->def_bb[_uv] != (blk)) { err = "non-constant inlined value used cross-block"; break; } \
      if (++inl_uses[_uv] > 1) { err = "non-constant inlined value has multiple uses"; break; } \
    } \
  } while (0)
  for (int bi = 0; bi < fn->nblocks && !err; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    int bb_end_use = bb->ninsts > 0 ? bb->ninsts - 1 : 0;
    for (int ii = 0; ii < bb->ninsts && !err; ii++) {
      const LirInst *in = &bb->insts[ii];
      int upos = (in->dst >= 0 && plan->inlined[in->dst]) ? bb_end_use : ii;
      LIR_VFP_USE(in->a, bi, upos); if (err) break;
      LIR_VFP_USE(in->b, bi, upos); if (err) break;
      LIR_VFP_USE(in->c_op, bi, upos); if (err) break;
      for (int k = 0; k < in->nargs && !err; k++) { LIR_VFP_USE(in->args[k], bi, upos); }
    }
    if (err) break;
    const LirTerm *t = &bb->term;
    if (t->kind == LIR_TERM_JMP) {
      for (int k = 0; k < t->edge.nargs && !err; k++) { LIR_VFP_USE(t->edge.args[k], bi, bb_end_use); }
    }
    else if (t->kind == LIR_TERM_BRANCH) {
      LIR_VFP_USE(t->cond, bi, bb_end_use);
      for (int k = 0; k < t->edge.nargs && !err; k++) { LIR_VFP_USE(t->edge.args[k], bi, bb_end_use); }
      for (int k = 0; k < t->else_edge.nargs && !err; k++) { LIR_VFP_USE(t->else_edge.args[k], bi, bb_end_use); }
    }
    else if (t->kind == LIR_TERM_SWITCH) {
      LIR_VFP_USE(t->cond, bi, bb_end_use);
      for (int k = 0; k < t->edge.nargs && !err; k++) { LIR_VFP_USE(t->edge.args[k], bi, bb_end_use); }
      for (int c = 0; c < t->ncases && !err; c++)
        for (int k = 0; k < t->cases[c].edge.nargs && !err; k++) { LIR_VFP_USE(t->cases[c].edge.args[k], bi, bb_end_use); }
    }
    else if (t->kind == LIR_TERM_RET || t->kind == LIR_TERM_RAISE ||
             t->kind == LIR_TERM_RAISE_NOMETHOD || t->kind == LIR_TERM_RERAISE ||
             t->kind == LIR_TERM_ABORT) {
      LIR_VFP_USE(t->ret_val, bi, bb_end_use);
      if (t->kind == LIR_TERM_RAISE_NOMETHOD)
        for (int k = 0; k < t->nargs && !err; k++) { LIR_VFP_USE(t->args[k], bi, bb_end_use); }
    }
  }
#undef LIR_VFP_USE
  free(inl_uses);
  /* Verify no two distinct values sharing a home in the same block have
     overlapping intervals [def_ii, end_ii). */
  int *active_end = sp_xcalloc((size_t)nv, sizeof(int));
  for (int bi = 0; bi < fn->nblocks && !err; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    for (int ii = 0; ii < bb->ninsts && !err; ii++) {
      int v = bb->insts[ii].dst;
      if (v < 0 || home_cnt[plan->home[v]] <= 1) continue;
      int h = plan->home[v];
      if (active_end[h] > ii) {
        err = "frame home reused across overlapping live intervals";
        break;
      }
      active_end[h] = plan->end_ii[v];
    }
    for (int ii = 0; ii < bb->ninsts; ii++) {
      int v = bb->insts[ii].dst;
      if (v >= 0) active_end[plan->home[v]] = 0;
    }
  }
  free(active_end);
  free(home_cnt);
  /* Verify read-only loop array-cache & fused-read plan invariants (A4). */
  if (!err && (plan->nhc < 0 || plan->nhc > 4))
    err = "frame plan nhc out of range";
  if (!err && plan->nhc > 0) {
    unsigned char *slot_wr = fn->nslots > 0 ? sp_xcalloc((size_t)fn->nslots, 1) : NULL;
    for (int bi = 0; bi < fn->nblocks && !err; bi++) {
      const LirBlock *bb = &fn->blocks[bi];
      if (bb->term.kind == LIR_TERM_TRY) { err = "array cache disallowed with LIR_TERM_TRY"; break; }
      for (int ii = 0; ii < bb->ninsts && !err; ii++) {
        const LirInst *in = &bb->insts[ii];
        if (in->op == LIR_STORE_SLOT && in->u.slot_id >= 0 && in->u.slot_id < fn->nslots)
          slot_wr[in->u.slot_id] = 1;
        if (in->op == LIR_LOOP_POLL) continue;
        LirEffects ef = lir_inst_effects(fn, in);
        if (ef.may_gc || ef.mutates_array)
          err = "array cache active across collecting or array-mutating instruction";
      }
    }
    for (int k = 0; k < plan->nhc && !err; k++) {
      int sid = plan->hc_slot[k];
      if (sid < 0 || sid >= fn->nslots) { err = "array cache slot out of range"; break; }
      const LirSlotDesc *sl = &fn->slots[sid];
      if ((plan->hc_ty[k] != TY_INT_ARRAY && plan->hc_ty[k] != TY_FLOAT_ARRAY) ||
          sl->ty != plan->hc_ty[k]) {
        err = "array cache slot type mismatch"; break;
      }
      if ((sl->kind != HK_IVAR && sl->kind != HK_LOCAL && sl->kind != HK_CONST) ||
          sl->const_init_guard || sl->is_cell || (sl->kind == HK_CONST && fn->is_toplevel)) {
        err = "array cache slot kind ineligible"; break;
      }
      if (slot_wr && slot_wr[sid]) { err = "array cache slot is written in function"; break; }
      if (sl->kind == HK_CONST && slot_wr) {
        for (int w = 0; w < fn->nslots; w++) {
          if (slot_wr[w] && fn->slots[w].kind == HK_CONST &&
              fn->slots[w].c_name && sl->c_name && strcmp(fn->slots[w].c_name, sl->c_name) == 0) {
            err = "array cache const slot has aliased write"; break;
          }
        }
      }
      for (int j = 0; j < k && !err; j++)
        if (plan->hc_slot[j] == sid) { err = "duplicate array cache slot"; break; }
    }
    free(slot_wr);
  }
  if (!err && (plan->dead_hc_load || plan->spec_add || plan->fused_uw)) {
    int *uc = sp_xcalloc((size_t)nv, sizeof(int));
    int *hc_uc = sp_xcalloc((size_t)nv, sizeof(int));
#define LIR_VFP_CNT(v) do { int _vv = (v); if (_vv >= 0 && _vv < nv) uc[_vv]++; } while (0)
    for (int bi = 0; bi < fn->nblocks; bi++) {
      const LirBlock *bb = &fn->blocks[bi];
      for (int ii = 0; ii < bb->ninsts; ii++) {
        const LirInst *in = &bb->insts[ii];
        LIR_VFP_CNT(in->a); LIR_VFP_CNT(in->b); LIR_VFP_CNT(in->c_op);
        for (int k = 0; k < in->nargs; k++) LIR_VFP_CNT(in->args[k]);
        if (in->op == LIR_ARRAY_GET && in->a >= 0 && in->a < nv &&
            lir_plan_find_hc_idx(plan, in->a) >= 0)
          hc_uc[in->a]++;
      }
      const LirTerm *t = &bb->term;
      if (t->kind == LIR_TERM_JMP) {
        for (int k = 0; k < t->edge.nargs; k++) LIR_VFP_CNT(t->edge.args[k]);
      }
      else if (t->kind == LIR_TERM_BRANCH) {
        LIR_VFP_CNT(t->cond);
        for (int k = 0; k < t->edge.nargs; k++) LIR_VFP_CNT(t->edge.args[k]);
        for (int k = 0; k < t->else_edge.nargs; k++) LIR_VFP_CNT(t->else_edge.args[k]);
      }
      else if (t->kind == LIR_TERM_SWITCH) {
        LIR_VFP_CNT(t->cond);
        for (int k = 0; k < t->edge.nargs; k++) LIR_VFP_CNT(t->edge.args[k]);
        for (int c = 0; c < t->ncases; c++)
          for (int k = 0; k < t->cases[c].edge.nargs; k++) LIR_VFP_CNT(t->cases[c].edge.args[k]);
      }
      else if (t->kind == LIR_TERM_RET || t->kind == LIR_TERM_RAISE ||
               t->kind == LIR_TERM_RAISE_NOMETHOD || t->kind == LIR_TERM_RERAISE ||
               t->kind == LIR_TERM_ABORT) {
        LIR_VFP_CNT(t->ret_val);
        if (t->kind == LIR_TERM_RAISE_NOMETHOD)
          for (int k = 0; k < t->nargs; k++) LIR_VFP_CNT(t->args[k]);
      }
    }
#undef LIR_VFP_CNT
    for (int v = 0; v < nv && !err; v++) {
      if (plan->dead_hc_load && plan->dead_hc_load[v]) {
        const LirInst *def = plan->def_inst[v];
        if (!def || def->op != LIR_LOAD_SLOT || lir_plan_find_hc_idx(plan, v) < 0 ||
            fn->vals[v].needs_root || fn->vals[v].alias_kind != LIR_ALIAS_NONE ||
            hc_uc[v] != uc[v])
          err = "invalid dead_hc_load entry";
      }
      if (!err && plan->spec_add && plan->spec_add[v]) {
        const LirInst *def = plan->def_inst[v];
        int dbb = plan->def_bb[v], dii = plan->def_ii[v];
        const LirInst *kdef = (def && def->b >= 0 && def->b < nv) ? plan->def_inst[def->b] : NULL;
        const LirInst *nxt = (dbb >= 0 && dbb < fn->nblocks && dii >= 0 &&
                              dii + 1 < fn->blocks[dbb].ninsts)
          ? &fn->blocks[dbb].insts[dii + 1] : NULL;
        if (fn->promote_mode || plan->nhc <= 0 || !def || def->op != LIR_BINOP ||
            def->u.binop != LBIN_ADD || def->a < 0 || def->a >= nv || def->b < 0 || def->b >= nv ||
            fn->vals[def->a].repr.as_ty != TY_INT || fn->vals[def->a].repr.kind != RK_SCALAR ||
            !kdef || kdef->op != LIR_CONST_INT || kdef->u.i < -1024 || kdef->u.i > 1024 ||
            uc[v] != 1 || !nxt || nxt->op != LIR_ARRAY_GET || nxt->b != v ||
            lir_plan_find_hc_idx(plan, nxt->a) < 0)
          err = "invalid spec_add entry";
      }
      if (!err && plan->fused_uw && plan->fused_uw[v]) {
        const LirInst *def = plan->def_inst[v];
        const LirInst *uw = plan->fused_uw[v];
        int dbb = plan->def_bb[v], dii = plan->def_ii[v];
        const LirInst *nxt = (dbb >= 0 && dbb < fn->nblocks && dii >= 0 &&
                              dii + 1 < fn->blocks[dbb].ninsts)
          ? &fn->blocks[dbb].insts[dii + 1] : NULL;
        if (plan->nhc <= 0 || !def || def->op != LIR_ARRAY_GET || !def->u.get.opt ||
            lir_plan_find_hc_idx(plan, def->a) < 0 ||
            uw->op != LIR_OPT_UNWRAP || uw->a != v || plan->inlined[v] ||
            fn->vals[v].needs_root || uw->dst < 0 || uw->dst >= nv ||
            plan->inlined[uw->dst] || fn->vals[uw->dst].alias_kind != LIR_ALIAS_NONE ||
            uc[v] != 1 || uw != nxt)
          err = "invalid fused_uw entry";
      }
    }
    free(hc_uc);
    free(uc);
  }
  return err;
}

/* ---- Compiler-Free Verifier & Frame-Planner Self-Tests ---- */

static Repr lir_test_repr(TyKind t, ReprKind k, int handle, int may_nil) {
  Repr r;
  memset(&r, 0, sizeof r);
  r.ty = r.as_ty = t;
  r.narrowed = TY_UNKNOWN;
  r.kind = (unsigned char)k;
  r.handle = (unsigned char)handle;
  r.may_nil = (unsigned char)may_nil;
  return r;
}

static int lir_self_test_part1(void) {
  int fails = 0;
  Repr ri = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
  Repr rb = lir_test_repr(TY_BOOL, RK_SCALAR, 0, 0);
  Repr ro = lir_test_repr(TY_INT, RK_OPT, 0, 1);
  Repr rs = lir_test_repr(TY_STRING, RK_PTR, 1, 0);
  Repr rsn = lir_test_repr(TY_STRING, RK_PTR, 1, 1);
  Repr rh = lir_test_repr(TY_STR_INT_HASH, RK_PTR, 0, 0);
  ScopeAbi int_abi = {0};
  int_abi.ret = ri;
  const BuiltinOp str_len_row = {
    TY_STRING, "length", 0, 0, BF_ANY, TY_INT, BOPE_TEMPLATE,
    "sp_str_length($r)", 0, 0, BOPF_NO_RAISE,
    .prim = BP_STR_LEN, .eff_flags = BOP_EFF_NO_GC | BOP_EFF_RECV_CSTR
  };
  const BuiltinOp str_plus_row = {
    TY_STRING, "+", 1, 1, BF_ANY, TY_STRING, BOPE_NONE,
    NULL, 0, 0, 0,
    .prim = BP_STR_PLUS, .eff_flags = BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0
  };

  /* 1. Integer passed as LIR_ARRAY_GET receiver must be rejected. */
  {
    LirFunc *fn = lir_func_new(NULL, int_abi, 0);
    int bb0 = lir_new_block(fn);
    int vi = lir_new_val(fn, ri);
    int vd = lir_new_val(fn, ri);
    lir_emit(fn, bb0, LIR_CONST_INT, vi, -1)->u.i = 7;
    LirInst *ag = lir_emit(fn, bb0, LIR_ARRAY_GET, vd, -1);
    ag->a = vi; ag->b = vi;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vd;
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#1 int array_get)\n"); fails++; }
    lir_func_free(fn);
  }

  /* 2. Load from slot -1 must be rejected. */
  {
    LirFunc *fn = lir_func_new(NULL, int_abi, 0);
    int bb0 = lir_new_block(fn);
    int vd = lir_new_val(fn, ri);
    LirInst *ld = lir_emit(fn, bb0, LIR_LOAD_SLOT, vd, -1);
    ld->u.slot_id = -1;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vd;
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#2 slot -1)\n"); fails++; }
    lir_func_free(fn);
  }

  /* 3. Self-use (non-dominating intra-block use) must be rejected. */
  {
    LirFunc *fn = lir_func_new(NULL, int_abi, 0);
    int bb0 = lir_new_block(fn);
    int vd = lir_new_val(fn, ri);
    LirInst *op = lir_emit(fn, bb0, LIR_BINOP, vd, -1);
    op->u.binop = LBIN_ADD; op->a = vd; op->b = vd;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vd;
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#3 self-use)\n"); fails++; }
    lir_func_free(fn);
  }

  /* 4. Edge arity mismatch must be rejected. */
  {
    LirFunc *fn = lir_func_new(NULL, int_abi, 0);
    int bb0 = lir_new_block(fn);
    int bb1 = lir_new_block(fn);
    int pv = lir_block_add_param(fn, bb1, ri);
    fn->blocks[bb0].term.kind = LIR_TERM_JMP;
    lir_edge_set(&fn->blocks[bb0].term.edge, bb1, NULL, 0);
    fn->blocks[bb1].term.kind = LIR_TERM_RET;
    fn->blocks[bb1].term.ret_val = pv;
    if (!lir_verify_structure(fn) || !lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#4 edge arity)\n");
      fails++;
    }
    lir_func_free(fn);
  }

  /* 5. Valid minimal graph must pass structure + full verifier. */
  {
    LirFunc *fn = lir_func_new(NULL, int_abi, 0);
    int bb0 = lir_new_block(fn);
    int vi = lir_new_val(fn, ri);
    lir_emit(fn, bb0, LIR_CONST_INT, vi, -1)->u.i = 42;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vi;
    const char *e1 = lir_verify_structure(fn), *e2 = lir_verify(fn);
    if (e1 || e2) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#5 valid graph: %s)\n", e1 ? e1 : e2);
      fails++;
    }
    lir_func_free(fn);
  }

  /* 6. TY_STRING value with handle == 0 must be rejected. */
  {
    LirFunc *fn = lir_func_new(NULL, int_abi, 0);
    int bb0 = lir_new_block(fn);
    Repr bad_str = lir_test_repr(TY_STRING, RK_PTR, 0, 0);
    int vs = lir_new_val(fn, bad_str);
    LirInst *cs = lir_emit(fn, bb0, LIR_CONST_STR, vs, -1);
    cs->u.str.bytes = "hi"; cs->u.str.len = 2;
    int vi = lir_new_val(fn, ri);
    lir_emit(fn, bb0, LIR_CONST_INT, vi, -1)->u.i = 0;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vi;
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#6 handle=0 string)\n"); fails++; }
    lir_func_free(fn);
  }

  /* 7. Unsupported String arithmetic (`-`) must be rejected. */
  {
    ScopeAbi str_abi = {0}; str_abi.ret = rs;
    LirFunc *fn = lir_func_new(NULL, str_abi, 0);
    int bb0 = lir_new_block(fn);
    int vx = lir_new_val(fn, rs), vy = lir_new_val(fn, rs);
    LirInst *cs = lir_emit(fn, bb0, LIR_CONST_STR, vx, -1);
    cs->u.str.bytes = "a"; cs->u.str.len = 1;
    LirInst *op = lir_emit(fn, bb0, LIR_BINOP, vy, -1);
    op->u.binop = LBIN_SUB; op->a = vx; op->b = vx;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vy;
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#7 string -)\n"); fails++; }
    lir_func_free(fn);
  }

  /* 8 & 9. String#length extra operand, RK_OPT dst, and non_null const_nil. */
  {
    LirFunc *fn = lir_func_new(NULL, int_abi, 0);
    int bb0 = lir_new_block(fn);
    int vx = lir_new_val(fn, rs), vy = lir_new_val(fn, ri);
    LirInst *cs = lir_emit(fn, bb0, LIR_CONST_STR, vx, -1);
    cs->u.str.bytes = "a"; cs->u.str.len = 1;
    LirInst *op = lir_emit(fn, bb0, LIR_CALL_OP, vy, -1);
    op->u.bop.row = &str_len_row; op->a = vx; op->b = vx;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vy;
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#8a str.len extra op)\n"); fails++; }
    op->b = -1;
    fn->abi.ret = ro; fn->vals[vy].repr = ro; fn->vals[vy].gc_kind = (unsigned char)lir_gc_kind_for(ro);
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#8b str.len opt dst)\n"); fails++; }
    fn->abi.ret = ri; fn->vals[vy].repr = ri;
    fn->blocks[bb0].insts[0].op = LIR_CONST_NIL;
    fn->vals[vx].non_null = 1;
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#9 non_null const_nil)\n"); fails++; }
    lir_func_free(fn);
  }

  /* 10. Jump to entry block bb0 must be rejected. */
  {
    ScopeAbi void_abi = {0}; void_abi.ret_void = 1;
    LirFunc *fn = lir_func_new(NULL, void_abi, 0);
    int bb0 = lir_new_block(fn);
    fn->blocks[bb0].term.kind = LIR_TERM_JMP;
    lir_edge_set(&fn->blocks[bb0].term.edge, bb0, NULL, 0);
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#10 jmp bb0)\n"); fails++; }
    lir_func_free(fn);
  }

  /* 11. Review v4 §2.1: LIR_UNOP on RK_OPT, extra operand, or unknown unop rejected. */
  {
    LirFunc *fn = lir_func_new(NULL, int_abi, 0);
    int bb0 = lir_new_block(fn);
    int vx = lir_new_val(fn, ri), vo = lir_new_val(fn, ro), vz = lir_new_val(fn, ri);
    lir_emit(fn, bb0, LIR_CONST_INT, vx, -1)->u.i = 0;
    lir_emit(fn, bb0, LIR_OPT_WRAP, vo, -1)->a = vx;
    LirInst *op = lir_emit(fn, bb0, LIR_UNOP, vz, -1);
    op->u.unop = LUN_BNOT; op->a = vx;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = vz;
    if (lir_verify(fn) != NULL) { fprintf(stderr, "lir-verify-self-test: FAIL (#11a valid ~scalar)\n"); fails++; }
    op->a = vo;
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#11b ~optional)\n"); fails++; }
    op->a = vx; op->b = vx;
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#11c unop extra op)\n"); fails++; }
    op->b = -1; op->u.unop = (LirUnOp)99;
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#11d unknown unop)\n"); fails++; }
    lir_func_free(fn);
  }

  /* 12 & 13. Review v4 §2.1: nil -> non_null param and String param with gc_kind=NONE. */
  {
    LirFunc *fn = lir_func_new(NULL, int_abi, 0);
    int bb0 = lir_new_block(fn);
    int bb1 = lir_new_block(fn);
    int vx = lir_new_val(fn, rsn);
    int vy = lir_block_add_param(fn, bb1, rsn);
    int vz = lir_new_val(fn, ri);
    lir_emit(fn, bb0, LIR_CONST_NIL, vx, -1);
    fn->blocks[bb0].term.kind = LIR_TERM_JMP;
    lir_edge_set(&fn->blocks[bb0].term.edge, bb1, &vx, 1);
    LirInst *op = lir_emit(fn, bb1, LIR_CALL_OP, vz, -1);
    op->u.bop.row = &str_len_row; op->a = vy;
    fn->blocks[bb1].term.kind = LIR_TERM_RET;
    fn->blocks[bb1].term.ret_val = vz;
    if (lir_verify(fn) != NULL) { fprintf(stderr, "lir-verify-self-test: FAIL (#12a valid nil->nullable)\n"); fails++; }
    fn->vals[vy].non_null = 1;
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#12b nil->non_null param)\n"); fails++; }
    fn->vals[vy].non_null = 0;
    fn->vals[vy].gc_kind = LIR_GC_NONE;
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#13 string gc_kind=NONE)\n"); fails++; }
    lir_func_free(fn);
  }

  /* 14. Review v4 §2.1: LIR_HASH_SET skip_frozen requires fresh LIR_HASH_ALLOC receiver. */
  {
    ScopeAbi void_abi = {0}; void_abi.ret_void = 1;
    LirFunc *fn = lir_func_new(NULL, void_abi, 1);
    LirSlotDesc sl = { .kind = HK_LOCAL, .cid = -1, .idx = 0, .ivar_nilbit_idx = -1,
                       .ty = TY_STR_INT_HASH, .repr = rh, .c_name = "lv_h" };
    int sid = lir_add_slot(fn, &sl);
    int bb0 = lir_new_block(fn);
    int vh = lir_new_val(fn, rh), vk = lir_new_val(fn, rs), vv = lir_new_val(fn, ri);
    lir_emit(fn, bb0, LIR_LOAD_SLOT, vh, -1)->u.slot_id = sid;
    LirInst *cs = lir_emit(fn, bb0, LIR_CONST_STR, vk, -1);
    cs->u.str.bytes = "k"; cs->u.str.len = 1; cs->u.str.frozen = 1;
    lir_emit(fn, bb0, LIR_CONST_INT, vv, -1)->u.i = 1;
    LirInst *hs = lir_emit(fn, bb0, LIR_HASH_SET, -1, -1);
    hs->a = vh; hs->b = vk; hs->c_op = vv; hs->u.skip_frozen = 1;
    fn->blocks[bb0].term.kind = LIR_TERM_RET_VOID;
    if (!lir_verify(fn)) { fprintf(stderr, "lir-verify-self-test: FAIL (#14 hash skip_frozen on slot)\n"); fails++; }
    lir_func_free(fn);
  }

  /* 15. Review v4 §2.3: Straight-line frame home reuse + overlapping live args + pinned inline use. */
  {
    ScopeAbi str_abi = {0}; str_abi.ret = rs;
    LirFunc *fn = lir_func_new(NULL, str_abi, 1);
    LirSlotDesc sl = { .kind = HK_LOCAL, .cid = -1, .idx = 0, .ivar_nilbit_idx = -1,
                       .ty = TY_STRING, .repr = rs, .c_name = "lv_s" };
    int sid = lir_add_slot(fn, &sl);
    int bb0 = lir_new_block(fn);
    int bang = lir_new_val(fn, rs);
    LirInst *cb = lir_emit(fn, bb0, LIR_CONST_STR, bang, -1);
    cb->u.str.bytes = "!"; cb->u.str.len = 1; cb->u.str.frozen = 1;
    for (int k = 0; k < 20; k++) {
      int cur = lir_new_val(fn, rs);
      lir_emit(fn, bb0, LIR_LOAD_SLOT, cur, -1)->u.slot_id = sid;
      int nxt = lir_new_val(fn, rs);
      LirInst *add = lir_emit(fn, bb0, LIR_CALL_OP, nxt, -1);
      add->u.bop.row = &str_plus_row; add->a = cur; add->b = bang;
      LirInst *st = lir_emit(fn, bb0, LIR_STORE_SLOT, -1, -1);
      st->u.slot_id = sid; st->a = nxt;
    }
    int fin = lir_new_val(fn, rs);
    lir_emit(fn, bb0, LIR_LOAD_SLOT, fin, -1)->u.slot_id = sid;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = fin;
    lir_compute_gc_roots(fn);
    LirFramePlan plan;
    lir_plan_frame(fn, &plan);
    const char *fe = lir_verify_frame_plan(fn, &plan);
    if (fe || plan.n_physical_roots > 2) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#15a straight-line reuse: err=%s phys=%d)\n",
              fe ? fe : "-", plan.n_physical_roots);
      fails++;
    }
    lir_frame_plan_free(&plan);
    lir_func_free(fn);

    /* 15b. Two live strings simultaneously passed to str.+ must NOT share a home. */
    fn = lir_func_new(NULL, str_abi, 0);
    bb0 = lir_new_block(fn);
    int s1 = lir_new_val(fn, rs), s2 = lir_new_val(fn, rs), s3 = lir_new_val(fn, rs);
    LirInst *c1 = lir_emit(fn, bb0, LIR_CONST_STR, s1, -1);
    c1->u.str.bytes = "a"; c1->u.str.len = 1;
    LirInst *c2 = lir_emit(fn, bb0, LIR_CONST_STR, s2, -1);
    c2->u.str.bytes = "b"; c2->u.str.len = 1;
    LirInst *cat = lir_emit(fn, bb0, LIR_CALL_OP, s3, -1);
    cat->u.bop.row = &str_plus_row; cat->a = s1; cat->b = s2;
    fn->blocks[bb0].term.kind = LIR_TERM_RET;
    fn->blocks[bb0].term.ret_val = s3;
    lir_compute_gc_roots(fn);
    lir_plan_frame(fn, &plan);
    fe = lir_verify_frame_plan(fn, &plan);
    if (fe || plan.home[s1] == plan.home[s2]) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#15b overlapping args shared home)\n");
      fails++;
    }
    /* 15c. Tampering the frame plan to alias overlapping s2 onto s1 must be rejected. */
    plan.home[s2] = plan.home[s1];
    if (!lir_verify_frame_plan(fn, &plan)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#15c verifier accepted overlapping alias)\n");
      fails++;
    }
    lir_frame_plan_free(&plan);
    lir_func_free(fn);
  }

  /* 16. Exception region (LIR_TERM_TRY + unwind_bb): a managed String defined
     before try and only used in catch_bb MUST be rooted across a raising op
     inside try_bb, and a LIR_TERM_TRY with edge args must be rejected. */
  {
    Repr rs = { .ty = TY_STRING, .as_ty = TY_STRING, .kind = RK_PTR, .handle = 1 };
    ScopeAbi sa = {0}; sa.ret = rs;
    LirFunc *fn = lir_func_new(NULL, sa, 0);
    int b_entry = lir_new_block(fn);
    int b_try = lir_new_block(fn);
    int b_catch = lir_new_block(fn);
    int b_merge = lir_new_block(fn);
    int s0 = lir_new_val(fn, rs);
    LirInst *cs = lir_emit(fn, b_entry, LIR_CONST_STR, s0, -1);
    cs->u.str.bytes = "kept"; cs->u.str.len = 4;
    fn->blocks[b_entry].term.kind = LIR_TERM_TRY;
    lir_edge_set(&fn->blocks[b_entry].term.edge, b_try, NULL, 0);
    lir_edge_set(&fn->blocks[b_entry].term.else_edge, b_catch, NULL, 0);

    fn->blocks[b_try].unwind_bb = b_catch;
    int c1 = lir_new_val(fn, ri), c0 = lir_new_val(fn, ri), q = lir_new_val(fn, ri);
    lir_emit(fn, b_try, LIR_CONST_INT, c1, -1)->u.i = 1;
    lir_emit(fn, b_try, LIR_CONST_INT, c0, -1)->u.i = 0;
    LirInst *dv = lir_emit(fn, b_try, LIR_BINOP, q, -1);
    dv->u.binop = LBIN_DIV; dv->a = c1; dv->b = c0;
    lir_emit(fn, b_try, LIR_EXC_POP, -1, -1);
    int s_ok = lir_new_val(fn, rs);
    LirInst *ok_s = lir_emit(fn, b_try, LIR_CONST_STR, s_ok, -1);
    ok_s->u.str.bytes = "ok"; ok_s->u.str.len = 2;
    fn->blocks[b_try].term.kind = LIR_TERM_JMP;
    lir_edge_set(&fn->blocks[b_try].term.edge, b_merge, &s_ok, 1);

    lir_emit(fn, b_catch, LIR_EXC_LAND, -1, -1);
    fn->blocks[b_catch].term.kind = LIR_TERM_JMP;
    lir_edge_set(&fn->blocks[b_catch].term.edge, b_merge, &s0, 1);

    int mp = lir_block_add_param(fn, b_merge, rs);
    fn->blocks[b_merge].term.kind = LIR_TERM_RET;
    fn->blocks[b_merge].term.ret_val = mp;

    const char *e16 = lir_verify(fn);
    lir_compute_gc_roots(fn);
    if (e16 || !fn->vals[s0].needs_root) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#16a try/unwind_bb root: err=%s root=%d)\n",
              e16 ? e16 : "-", fn->vals[s0].needs_root);
      fails++;
    }
    /* Negative control: LIR_TERM_TRY edge with args must be rejected. */
    lir_block_add_param(fn, b_catch, rs);
    lir_edge_set(&fn->blocks[b_entry].term.else_edge, b_catch, &s0, 1);
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#16b accepted try edge with args)\n");
      fails++;
    }
    /* Negative control #16c: invalid unwind_bb must be rejected by lir_verify(). */
    lir_edge_set(&fn->blocks[b_entry].term.else_edge, b_catch, NULL, 0);
    fn->blocks[b_catch].nparams = 0;
    fn->blocks[b_try].unwind_bb = b_try;
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#16c accepted self-loop unwind_bb)\n");
      fails++;
    }
    /* #16d: raising LIR_TERM_RERAISE in a block with unwind_bb must root managed live value. */
    fn->blocks[b_try].unwind_bb = b_catch;
    fn->blocks[b_try].ninsts = 0;
    fn->blocks[b_try].term.kind = LIR_TERM_RERAISE;
    fn->blocks[b_try].term.ret_val = -1;
    fn->vals[s0].needs_root = 0;
    const char *e16d = lir_verify(fn);
    lir_compute_gc_roots(fn);
    if (e16d || !fn->vals[s0].needs_root) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#16d reraise terminator root: err=%s root=%d)\n",
              e16d ? e16d : "-", fn->vals[s0].needs_root);
      fails++;
    }
    lir_func_free(fn);
  }

  /* #17: LIR_LOAD_SELF validates self_kind against destination Repr and abi.takes_self. */
  {
    Repr t_int = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    Repr t_str = lir_test_repr(TY_STRING, RK_PTR, 1, 0);
    ScopeAbi iabi;
    memset(&iabi, 0, sizeof iabi);
    iabi.ret = t_int;
    iabi.takes_self = 1;
    iabi.self_kind = SA_SELF_INT;
    LirFunc *fn = lir_func_new(NULL, iabi, 0);
    int b0 = lir_new_block(fn);
    int v0 = lir_new_val(fn, t_int);
    lir_emit(fn, b0, LIR_LOAD_SELF, v0, 0);
    fn->blocks[b0].term.kind = LIR_TERM_RET;
    fn->blocks[b0].term.ret_val = v0;
    if (lir_verify(fn) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#17a valid SA_SELF_INT load_self)\n");
      fails++;
    }
    fn->vals[v0].repr = t_str;
    fn->vals[v0].gc_kind = LIR_GC_PTR;
    fn->abi.ret = t_str;
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#17b accepted SA_SELF_INT with String dst)\n");
      fails++;
    }
    fn->vals[v0].repr = t_int;
    fn->vals[v0].gc_kind = LIR_GC_NONE;
    fn->abi.ret = t_int;
    fn->abi.takes_self = 0;
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#17c accepted load_self when takes_self=0)\n");
      fails++;
    }
    lir_func_free(fn);
  }
  /* #17d: HK_IVAR load allowed on SA_SELF_VOBJ, HK_IVAR store rejected on SA_SELF_VOBJ. */
  {
    Repr t_int = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    ScopeAbi vabi;
    memset(&vabi, 0, sizeof vabi);
    vabi.ret = t_int;
    vabi.takes_self = 1;
    vabi.self_kind = SA_SELF_VOBJ;
    vabi.self_deref = ".";
    LirFunc *fn = lir_func_new(NULL, vabi, 0);
    LirSlotDesc sd;
    memset(&sd, 0, sizeof sd);
    sd.kind = HK_IVAR; sd.cid = 1; sd.idx = 0; sd.ivar_nilbit_idx = -1;
    sd.ty = TY_INT; sd.repr = t_int; sd.c_name = "self.iv_x";
    int sid = lir_add_slot(fn, &sd);
    int b0 = lir_new_block(fn);
    int v0 = lir_new_val(fn, t_int);
    LirInst *ld = lir_emit(fn, b0, LIR_LOAD_SLOT, v0, 0);
    ld->u.slot_id = sid;
    fn->blocks[b0].term.kind = LIR_TERM_RET;
    fn->blocks[b0].term.ret_val = v0;
    if (lir_verify(fn) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#17d valid SA_SELF_VOBJ ivar load)\n");
      fails++;
    }
    LirInst *st = lir_emit(fn, b0, LIR_STORE_SLOT, -1, 0);
    st->u.slot_id = sid; st->a = v0;
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#17e accepted SA_SELF_VOBJ ivar store)\n");
      fails++;
    }
    lir_func_free(fn);
  }
  /* #18: PtrArray (TY_INT_ARRAY_ARRAY) alloc, push, get verification. */
  {
    Repr t_iaa = lir_test_repr(TY_INT_ARRAY_ARRAY, RK_PTR, 0, 0);
    Repr t_ia  = lir_test_repr(TY_INT_ARRAY, RK_PTR, 0, 1);
    Repr t_int = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    Repr t_str = lir_test_repr(TY_STRING, RK_PTR, 1, 0);
    ScopeAbi pabi;
    memset(&pabi, 0, sizeof pabi);
    pabi.ret = t_ia;
    LirFunc *fn = lir_func_new(NULL, pabi, 0);
    int b0 = lir_new_block(fn);
    int a  = lir_new_val(fn, t_iaa); fn->vals[a].non_null = 1;
    int el = lir_new_val(fn, t_ia);  fn->vals[el].non_null = 1;
    int i0 = lir_new_val(fn, t_int);
    int r  = lir_new_val(fn, t_ia);
    LirInst *al = lir_emit(fn, b0, LIR_ARRAY_ALLOC, a, 0);
    al->u.alloc.ty = TY_INT_ARRAY_ARRAY; al->u.alloc.cap = 1;
    LirInst *ae = lir_emit(fn, b0, LIR_ARRAY_ALLOC, el, 0);
    ae->u.alloc.ty = TY_INT_ARRAY; ae->u.alloc.cap = 0;
    LirInst *ps = lir_emit(fn, b0, LIR_ARRAY_PUSH, -1, 0);
    ps->a = a; ps->b = el;
    LirInst *ci = lir_emit(fn, b0, LIR_CONST_INT, i0, 0); ci->u.i = 0;
    LirInst *gt = lir_emit(fn, b0, LIR_ARRAY_GET, r, 0);
    gt->a = a; gt->b = i0; gt->u.get.opt = 0;
    fn->blocks[b0].term.kind = LIR_TERM_RET;
    fn->blocks[b0].term.ret_val = r;
    if (lir_verify(fn) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#18a valid PtrArray alloc/push/get)\n");
      fails++;
    }
    int bad = lir_new_val(fn, t_str);
    LirInst *cs = lir_emit(fn, b0, LIR_CONST_STR, bad, 0); cs->u.str.bytes = "x"; cs->u.str.len = 1; cs->u.str.frozen = 1;
    ps->b = bad;
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#18b accepted String pushed into IntArrayArray)\n");
      fails++;
    }
    lir_func_free(fn);
  }
  /* #19: HK_CONST read-only slot + LIR_TO_S / LIR_STR_APPEND / LIR_RT_PUTS_POLY / LIR_RT_P_POLY_FLUSH. */
  {
    Repr t_int = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    Repr t_str = lir_test_repr(TY_STRING, RK_PTR, 1, 0);
    Repr t_box = lir_test_repr(TY_POLY, RK_BOXED, 0, 1);
    ScopeAbi cabi;
    memset(&cabi, 0, sizeof cabi);
    cabi.ret = t_str;
    LirFunc *fn = lir_func_new(NULL, cabi, 0);
    LirSlotDesc cs;
    memset(&cs, 0, sizeof cs);
    cs.kind = HK_CONST; cs.cid = -1; cs.idx = 0; cs.ivar_nilbit_idx = -1;
    cs.ty = TY_INT; cs.repr = t_int; cs.c_name = "cst_MAX";
    int csid = lir_add_slot(fn, &cs);
    int b0 = lir_new_block(fn);
    int v_c = lir_new_val(fn, t_int);
    int v_s = lir_new_val(fn, t_str); fn->vals[v_s].non_null = 1;
    int v_a = lir_new_val(fn, t_str); fn->vals[v_a].non_null = 1;
    int v_b = lir_new_val(fn, t_box);
    LirInst *ld = lir_emit(fn, b0, LIR_LOAD_SLOT, v_c, 0); ld->u.slot_id = csid;
    LirInst *ts = lir_emit(fn, b0, LIR_TO_S, v_s, 0); ts->a = v_c;
    LirInst *ac = lir_emit(fn, b0, LIR_CONST_STR, v_a, 0); ac->u.str.bytes = ""; ac->u.str.len = 0; ac->u.str.frozen = 0;
    LirInst *ap = lir_emit(fn, b0, LIR_STR_APPEND, -1, 0); ap->a = v_a; ap->b = v_s; ap->u.str_append_allow_nil = 1;
    LirInst *bx = lir_emit(fn, b0, LIR_BOX, v_b, 0); bx->a = v_a;
    LirInst *pt = lir_emit(fn, b0, LIR_RT_CALL, -1, 0); pt->u.rt_op = LIR_RT_PUTS_POLY; pt->a = v_b;
    LirInst *kp = lir_emit(fn, b0, LIR_RT_CALL, -1, 0); kp->u.rt_op = LIR_RT_P_POLY_FLUSH; kp->a = v_b;
    fn->blocks[b0].term.kind = LIR_TERM_RET;
    fn->blocks[b0].term.ret_val = v_a;
    if (lir_verify(fn) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#19a valid const/to_s/str_append/puts/p)\n");
      fails++;
    }
    LirInst *st = lir_emit(fn, b0, LIR_STORE_SLOT, -1, 0); st->u.slot_id = csid; st->a = v_c;
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#19b accepted store to HK_CONST)\n");
      fails++;
    }
    lir_func_free(fn);
  }
  /* #20: LIR_OBJ_CLS_ID and LIR_OBJ_CAST (valid + non_null fabrication rejection). */
  {
    Repr t_int = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    Repr t_o0 = lir_test_repr(ty_object(0), RK_PTR, 0, 1);
    Repr t_o1 = lir_test_repr(ty_object(1), RK_PTR, 0, 1);
    ScopeAbi cabi;
    memset(&cabi, 0, sizeof cabi);
    cabi.ret = t_int;
    cabi.takes_self = 1;
    cabi.self_kind = SA_SELF_PTR;
    LirFunc *fn = lir_func_new(NULL, cabi, 0);
    int b0 = lir_new_block(fn);
    int v_s = lir_new_val(fn, t_o0);
    int v_c = lir_new_val(fn, t_o1);
    int v_k = lir_new_val(fn, t_int);
    lir_emit(fn, b0, LIR_LOAD_SELF, v_s, 0);
    LirInst *ca = lir_emit(fn, b0, LIR_OBJ_CAST, v_c, 0); ca->a = v_s;
    LirInst *ci = lir_emit(fn, b0, LIR_OBJ_CLS_ID, v_k, 0); ci->a = v_c; ci->u.nil_msg = "foo";
    fn->blocks[b0].term.kind = LIR_TERM_RET;
    fn->blocks[b0].term.ret_val = v_k;
    if (lir_verify(fn) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#20a valid obj_cast/obj_cls_id)\n");
      fails++;
    }
    fn->vals[v_c].non_null = 1;
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#20b accepted non_null fabrication in obj_cast)\n");
      fails++;
    }
    fn->vals[v_c].non_null = 0;
    fn->vals[v_c].repr.may_nil = 0;
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#20c accepted dropping may_nil in obj_cast)\n");
      fails++;
    }
    lir_func_free(fn);
  }
  /* #21: LIR_OBJ_FIELD_GET/SET, LIR_PTR_EQ, LIR_CALL_MATH, LIR_HASH_HAS_KEY. */
  {
    Repr t_flt = lir_test_repr(TY_FLOAT, RK_SCALAR, 0, 0);
    Repr t_int = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    Repr t_bool = lir_test_repr(TY_BOOL, RK_SCALAR, 0, 0);
    Repr t_o0 = lir_test_repr(ty_object(0), RK_PTR, 0, 1);
    ScopeAbi mabi;
    memset(&mabi, 0, sizeof mabi);
    mabi.ret = t_flt;
    mabi.takes_self = 1;
    mabi.self_kind = SA_SELF_PTR;
    LirFunc *fn = lir_func_new(NULL, mabi, 0);
    LirFieldDesc fd = { .recv_cid = 0, .ivar_idx = 0, .obj_ty = ty_object(0),
                        .repr = t_int, .ivar_nilbit_idx = -1, .c_field = "iv_x" };
    int fid = lir_add_field(fn, &fd);
    int b0 = lir_new_block(fn);
    int vs = lir_new_val(fn, t_o0); fn->vals[vs].non_null = 1;
    int vx = lir_new_val(fn, t_int);
    int veq = lir_new_val(fn, t_bool);
    int vf = lir_new_val(fn, t_flt);
    int vr = lir_new_val(fn, t_flt);
    lir_emit(fn, b0, LIR_LOAD_SELF, vs, 0);
    LirInst *fg = lir_emit(fn, b0, LIR_OBJ_FIELD_GET, vx, 0); fg->a = vs; fg->u.field.field_id = fid;
    LirInst *fs = lir_emit(fn, b0, LIR_OBJ_FIELD_SET, -1, 0); fs->a = vs; fs->b = vx; fs->u.field.field_id = fid;
    LirInst *pe = lir_emit(fn, b0, LIR_PTR_EQ, veq, 0); pe->a = vs; pe->b = vs; pe->u.i = 0;
    lir_emit(fn, b0, LIR_INT_TO_FLOAT, vf, 0)->a = vx;
    LirInst *mc = lir_emit(fn, b0, LIR_CALL_MATH, vr, 0); mc->a = vf; mc->u.math.op = BMATH_SQRT; mc->u.math.may_raise = 1;
    fn->blocks[b0].term.kind = LIR_TERM_RET;
    fn->blocks[b0].term.ret_val = vr;
    if (lir_verify(fn) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#21a valid field/ptr_eq/math)\n");
      fails++;
    }
    mc->u.math.op = BMATH_ATAN2; /* 2-arg math op missing b */
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#21b accepted 2-arg math missing b)\n");
      fails++;
    }
    mc->u.math.op = BMATH_SQRT;
    fn->vals[vs].non_null = 0; /* nullable receiver missing nil_msg */
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#21c accepted nullable field_get missing nil_msg)\n");
      fails++;
    }
    lir_func_free(fn);
  }
  return fails;
}

static int lir_self_test_part2(void) {
  int fails = 0;
  /* #22: Exception-region stack checks, STR_APPEND builder provenance, and frame-plan inlining checks. */
  {
    Repr t_int = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    Repr t_str = lir_test_repr(TY_STRING, RK_PTR, 1, 0);
    ScopeAbi sabi;
    memset(&sabi, 0, sizeof sabi);
    sabi.ret = t_str;

    /* #22a: missing unwind_bb on protected body must be rejected. */
    LirFunc *fn = lir_func_new(NULL, sabi, 0);
    int b0 = lir_new_block(fn), b_try = lir_new_block(fn), b_catch = lir_new_block(fn);
    int s0 = lir_new_val(fn, t_str);
    LirInst *c0 = lir_emit(fn, b0, LIR_CONST_STR, s0, -1);
    c0->u.str.bytes = "held"; c0->u.str.len = 4;
    fn->blocks[b0].term.kind = LIR_TERM_TRY;
    lir_edge_set(&fn->blocks[b0].term.edge, b_try, NULL, 0);
    lir_edge_set(&fn->blocks[b0].term.else_edge, b_catch, NULL, 0);
    int c1 = lir_new_val(fn, t_int), c2 = lir_new_val(fn, t_int), q = lir_new_val(fn, t_int);
    lir_emit(fn, b_try, LIR_CONST_INT, c1, -1)->u.i = 1;
    lir_emit(fn, b_try, LIR_CONST_INT, c2, -1)->u.i = 0;
    LirInst *dv = lir_emit(fn, b_try, LIR_BINOP, q, -1);
    dv->u.binop = LBIN_DIV; dv->a = c1; dv->b = c2;
    lir_emit(fn, b_try, LIR_EXC_POP, -1, -1);
    fn->blocks[b_try].term.kind = LIR_TERM_RET;
    fn->blocks[b_try].term.ret_val = s0;
    lir_emit(fn, b_catch, LIR_EXC_LAND, -1, -1);
    fn->blocks[b_catch].term.kind = LIR_TERM_RET;
    fn->blocks[b_catch].term.ret_val = s0;
    /* unwind_bb intentionally omitted on b_try */
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#22a accepted missing unwind_bb on protected body)\n");
      fails++;
    }
    /* Fix unwind_bb -> valid control. */
    fn->blocks[b_try].unwind_bb = b_catch;
    if (lir_verify(fn) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#22a valid try control rejected: %s)\n", lir_verify(fn));
      fails++;
    }
    /* #22b: missing EXC_POP before RET must be rejected. */
    fn->blocks[b_try].ninsts--;
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#22b accepted return without exc_pop)\n");
      fails++;
    }
    /* #22c: missing EXC_LAND on landing must be rejected. */
    lir_emit(fn, b_try, LIR_EXC_POP, -1, -1);
    fn->blocks[b_catch].ninsts = 0;
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#22c accepted missing exc_land)\n");
      fails++;
    }
    /* #22d: raising instruction after EXC_POP in same block must be rejected. */
    lir_emit(fn, b_catch, LIR_EXC_LAND, -1, -1);
    int q2 = lir_new_val(fn, t_int);
    LirInst *dv2 = lir_emit(fn, b_try, LIR_BINOP, q2, -1);
    dv2->u.binop = LBIN_DIV; dv2->a = c1; dv2->b = c2;
    if (!lir_verify(fn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#22d accepted raising inst after exc_pop)\n");
      fails++;
    }
    /* #22f: force-inlining a rooted collecting producer must be rejected by lir_verify_frame_plan. */
    fn->blocks[b_try].ninsts--;
    lir_compute_gc_roots(fn);
    LirFramePlan fp22;
    lir_plan_frame(fn, &fp22);
    fp22.inlined[s0] = 1;
    if (!lir_verify_frame_plan(fn, &fp22)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#22f accepted inlining rooted collecting producer)\n");
      fails++;
    }
    lir_frame_plan_free(&fp22);
    lir_func_free(fn);

    /* #22e: LIR_STR_APPEND allow_nil=1 on frozen empty string must be rejected. */
    LirFunc *fb = lir_func_new(NULL, sabi, 0);
    int bb = lir_new_block(fb);
    int dst = lir_new_val(fb, t_str), src = lir_new_val(fb, t_str);
    LirInst *di = lir_emit(fb, bb, LIR_CONST_STR, dst, -1);
    di->u.str.bytes = ""; di->u.str.len = 0; di->u.str.frozen = 1;
    fb->vals[dst].non_null = 1;
    LirInst *si = lir_emit(fb, bb, LIR_CONST_STR, src, -1);
    si->u.str.bytes = "a"; si->u.str.len = 1;
    LirInst *ap = lir_emit(fb, bb, LIR_STR_APPEND, -1, -1);
    ap->a = dst; ap->b = src; ap->u.str_append_allow_nil = 1;
    fb->blocks[bb].term.kind = LIR_TERM_RET;
    fb->blocks[bb].term.ret_val = dst;
    if (!lir_verify(fb)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#22e accepted frozen str_append buffer)\n");
      fails++;
    }
    di->u.str.frozen = 0;
    if (lir_verify(fb) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#22e valid mutable buffer rejected)\n");
      fails++;
    }
    lir_func_free(fb);

    /* #22g: LIR_TERM_TRY after LIR_EXC_POP in same block must be rejected. */
    LirFunc *ft = lir_func_new(NULL, sabi, 0);
    int tb0 = lir_new_block(ft), tb1 = lir_new_block(ft), tl1 = lir_new_block(ft);
    int tb2 = lir_new_block(ft), tl2 = lir_new_block(ft);
    int ts0 = lir_new_val(ft, t_str);
    LirInst *tc0 = lir_emit(ft, tb0, LIR_CONST_STR, ts0, -1);
    tc0->u.str.bytes = "x"; tc0->u.str.len = 1;
    ft->blocks[tb0].term.kind = LIR_TERM_TRY;
    lir_edge_set(&ft->blocks[tb0].term.edge, tb1, NULL, 0);
    lir_edge_set(&ft->blocks[tb0].term.else_edge, tl1, NULL, 0);
    ft->blocks[tb1].unwind_bb = tl1;
    lir_emit(ft, tb1, LIR_EXC_POP, -1, -1);
    ft->blocks[tb1].term.kind = LIR_TERM_TRY;
    lir_edge_set(&ft->blocks[tb1].term.edge, tb2, NULL, 0);
    lir_edge_set(&ft->blocks[tb1].term.else_edge, tl2, NULL, 0);
    ft->blocks[tb2].unwind_bb = tl2;
    lir_emit(ft, tb2, LIR_EXC_POP, -1, -1);
    ft->blocks[tb2].term.kind = LIR_TERM_RET; ft->blocks[tb2].term.ret_val = ts0;
    lir_emit(ft, tl1, LIR_EXC_LAND, -1, -1);
    ft->blocks[tl1].term.kind = LIR_TERM_RET; ft->blocks[tl1].term.ret_val = ts0;
    lir_emit(ft, tl2, LIR_EXC_LAND, -1, -1);
    ft->blocks[tl2].term.kind = LIR_TERM_RET; ft->blocks[tl2].term.ret_val = ts0;
    if (!lir_verify(ft)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#22g accepted try after exc_pop)\n");
      fails++;
    }
    lir_func_free(ft);

    /* #22h: non-constant inlined op used cross-block must be rejected by lir_verify_frame_plan. */
    ScopeAbi iabi2;
    memset(&iabi2, 0, sizeof iabi2);
    iabi2.ret = t_int;
    LirFunc *fx = lir_func_new(NULL, iabi2, 0);
    int xb0 = lir_new_block(fx), xb1 = lir_new_block(fx);
    int xv0 = lir_new_val(fx, t_int), xv1 = lir_new_val(fx, t_int), xv2 = lir_new_val(fx, t_int);
    lir_emit(fx, xb0, LIR_CONST_INT, xv0, -1)->u.i = 1;
    lir_emit(fx, xb0, LIR_CONST_INT, xv1, -1)->u.i = 2;
    LirInst *xa = lir_emit(fx, xb0, LIR_BINOP, xv2, -1);
    xa->u.binop = LBIN_BOR; xa->a = xv0; xa->b = xv1;
    fx->blocks[xb0].term.kind = LIR_TERM_JMP;
    lir_edge_set(&fx->blocks[xb0].term.edge, xb1, NULL, 0);
    fx->blocks[xb1].term.kind = LIR_TERM_RET;
    fx->blocks[xb1].term.ret_val = xv2;
    LirFramePlan fpx;
    lir_plan_frame(fx, &fpx);
    fpx.inlined[xv2] = 1;
    const char *e22h = lir_verify_frame_plan(fx, &fpx);
    if (!e22h || !strstr(e22h, "cross-block")) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#22h expected cross-block rejection, got %s)\n",
              e22h ? e22h : "NULL");
      fails++;
    }
    lir_frame_plan_free(&fpx);
    lir_func_free(fx);
  }
  /* #23: v5.8 opcodes (LIR_ARRAY_FILL, LIR_TERM_RAISE, boxed LIR_OBJ_CLS_ID,
     String ordered LIR_BINOP, LIR_OPT_UNWRAP kind bounds). */
  {
    Repr t_int = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    Repr t_bool = lir_test_repr(TY_BOOL, RK_SCALAR, 0, 0);
    Repr t_str = lir_test_repr(TY_STRING, RK_PTR, 1, 1);
    Repr t_poly = lir_test_repr(TY_POLY, RK_BOXED, 0, 1);
    Repr t_iarr = lir_test_repr(TY_INT_ARRAY, RK_PTR, 0, 0);
    Repr t_oint = lir_test_repr(TY_INT, RK_OPT, 0, 1);

    /* #23a: valid LIR_ARRAY_FILL + invalid non-int size rejection. */
    ScopeAbi aabi;
    memset(&aabi, 0, sizeof aabi);
    aabi.ret = t_iarr;
    LirFunc *fa = lir_func_new(NULL, aabi, 0);
    int b0 = lir_new_block(fa);
    int vn = lir_new_val(fa, t_int), vf = lir_new_val(fa, t_oint), va = lir_new_val(fa, t_iarr);
    fa->vals[va].non_null = 1;
    lir_emit(fa, b0, LIR_CONST_INT, vn, 0)->u.i = 3;
    LirInst *ow = lir_emit(fa, b0, LIR_OPT_WRAP, vf, 0); ow->a = vn;
    LirInst *af = lir_emit(fa, b0, LIR_ARRAY_FILL, va, 0); af->u.ty = TY_INT_ARRAY; af->a = vn; af->b = vf;
    fa->blocks[b0].term.kind = LIR_TERM_RET; fa->blocks[b0].term.ret_val = va;
    if (lir_verify(fa) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#23a valid array_fill rejected)\n");
      fails++;
    }
    af->a = vf;
    if (!lir_verify(fa)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#23a accepted non-scalar array_fill size)\n");
      fails++;
    }
    lir_func_free(fa);

    /* #23b: LIR_TERM_RAISE (valid string + reject non-string). */
    ScopeAbi rabi;
    memset(&rabi, 0, sizeof rabi);
    rabi.ret = t_int;
    LirFunc *fr = lir_func_new(NULL, rabi, 0);
    int rb0 = lir_new_block(fr);
    int rs = lir_new_val(fr, t_str), ri = lir_new_val(fr, t_int);
    LirInst *cs = lir_emit(fr, rb0, LIR_CONST_STR, rs, 0); cs->u.str.bytes = "err"; cs->u.str.len = 3;
    lir_emit(fr, rb0, LIR_CONST_INT, ri, 0)->u.i = 1;
    fr->blocks[rb0].term.kind = LIR_TERM_RAISE; fr->blocks[rb0].term.ret_val = rs;
    if (lir_verify(fr) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#23b valid raise rejected)\n");
      fails++;
    }
    fr->blocks[rb0].term.ret_val = ri;
    if (!lir_verify(fr)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#23b accepted int raise payload)\n");
      fails++;
    }
    lir_func_free(fr);

    /* #23c: boxed LIR_OBJ_CLS_ID + String ordered LIR_BINOP + invalid LIR_OPT_UNWRAP kind. */
    ScopeAbi cabi;
    memset(&cabi, 0, sizeof cabi);
    cabi.ret = t_bool;
    LirFunc *fc = lir_func_new(NULL, cabi, 0);
    int cb0 = lir_new_block(fc);
    int cp = lir_new_val(fc, t_poly), ck = lir_new_val(fc, t_int);
    int cs1 = lir_new_val(fc, t_str), cs2 = lir_new_val(fc, t_str), cb = lir_new_val(fc, t_bool);
    lir_emit(fc, cb0, LIR_CONST_NIL, cp, 0);
    LirInst *ci = lir_emit(fc, cb0, LIR_OBJ_CLS_ID, ck, 0); ci->a = cp; ci->u.nil_msg = NULL;
    LirInst *l1 = lir_emit(fc, cb0, LIR_CONST_STR, cs1, 0); l1->u.str.bytes = "a"; l1->u.str.len = 1;
    LirInst *l2 = lir_emit(fc, cb0, LIR_CONST_STR, cs2, 0); l2->u.str.bytes = "b"; l2->u.str.len = 1;
    LirInst *cmp = lir_emit(fc, cb0, LIR_BINOP, cb, 0); cmp->u.binop = LBIN_LT; cmp->a = cs1; cmp->b = cs2;
    fc->blocks[cb0].term.kind = LIR_TERM_RET; fc->blocks[cb0].term.ret_val = cb;
    if (lir_verify(fc) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#23c valid boxed obj_cls_id / str lt rejected)\n");
      fails++;
    }
    ci->u.nil_msg = "bad";
    if (!lir_verify(fc)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#23c accepted boxed obj_cls_id with nil_msg)\n");
      fails++;
    }
    ci->u.nil_msg = NULL;
    int uo = lir_new_val(fc, t_oint), uv = lir_new_val(fc, t_int);
    lir_emit(fc, cb0, LIR_CONST_NIL, uo, 0);
    LirInst *uw = lir_emit(fc, cb0, LIR_OPT_UNWRAP, uv, 0); uw->a = uo; uw->u.unwrap.kind = 99;
    if (!lir_verify(fc)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#23c accepted invalid opt_unwrap kind)\n");
      fails++;
    }
    lir_func_free(fc);
  }
  /* #24: v5.9 opcodes (LIR_IS_A_CORE, LIR_TERM_RAISE_NOMETHOD, LIR_TERM_RAISE exc_cls). */
  {
    Repr t_bool = lir_test_repr(TY_BOOL, RK_SCALAR, 0, 0);
    Repr t_poly = lir_test_repr(TY_POLY, RK_BOXED, 0, 1);
    Repr t_int = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    ScopeAbi babi;
    memset(&babi, 0, sizeof babi);
    babi.ret = t_bool;
    LirFunc *fi = lir_func_new(NULL, babi, 0);
    int b0 = lir_new_block(fi);
    int vp = lir_new_val(fi, t_poly), vb = lir_new_val(fi, t_bool);
    lir_emit(fi, b0, LIR_CONST_NIL, vp, 0);
    LirInst *ia = lir_emit(fi, b0, LIR_IS_A_CORE, vb, 0);
    ia->a = vp; ia->u.core_cls = LIR_CORE_INT;
    fi->blocks[b0].term.kind = LIR_TERM_RET; fi->blocks[b0].term.ret_val = vb;
    if (lir_verify(fi) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#24a valid is_a_core rejected)\n");
      fails++;
    }
    ia->u.core_cls = (LirCoreCls)99;
    if (!lir_verify(fi)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#24a accepted invalid is_a_core cls)\n");
      fails++;
    }
    ia->u.core_cls = LIR_CORE_INT;
    fi->blocks[b0].term.kind = LIR_TERM_RAISE_NOMETHOD;
    fi->blocks[b0].term.ret_val = vp;
    fi->blocks[b0].term.exc_cls = "foo";
    if (lir_verify(fi) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#24b valid raise_nomethod rejected)\n");
      fails++;
    }
    fi->blocks[b0].term.exc_cls = "";
    if (!lir_verify(fi)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#24b accepted empty raise_nomethod selector)\n");
      fails++;
    }
    int vi = lir_new_val(fi, t_int);
    lir_emit(fi, b0, LIR_CONST_INT, vi, 0)->u.i = 1;
    fi->blocks[b0].term.exc_cls = "foo";
    fi->blocks[b0].term.ret_val = vi;
    if (!lir_verify(fi)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#24b accepted non-boxed raise_nomethod)\n");
      fails++;
    }
    fi->blocks[b0].term.kind = LIR_TERM_RAISE;
    fi->blocks[b0].term.ret_val = -1;
    fi->blocks[b0].term.exc_cls = "ArgumentError";
    if (!lir_verify(fi)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#24c accepted bare raise with exc_cls)\n");
      fails++;
    }
    lir_func_free(fi);
  }
  /* #25: v6.0 call_op extensions (BP_INT_BIT, boxed poly binop/ord, LIR_TO_S mode). */
  {
    Repr t_int = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    Repr t_bool = lir_test_repr(TY_BOOL, RK_SCALAR, 0, 0);
    Repr t_poly = lir_test_repr(TY_POLY, RK_BOXED, 0, 1);
    Repr t_str = lir_test_repr(TY_STRING, RK_PTR, 1, 0);
    BuiltinOp r_add = { .recv = TY_POLY, .name = "+", .prim = BP_ADD,
                        .eff_flags = BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0 };
    BuiltinOp r_lt  = { .recv = TY_POLY, .name = "<", .prim = BP_LT,
                        .eff_flags = BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0 };
    BuiltinOp r_bit = { .recv = TY_INT, .name = "[]", .prim = BP_INT_BIT,
                        .eff_flags = BOP_EFF_NO_GC };
    ScopeAbi abi;
    memset(&abi, 0, sizeof abi);
    abi.ret = t_str;
    LirFunc *fp = lir_func_new(NULL, abi, 0);
    int b0 = lir_new_block(fp);
    int vi = lir_new_val(fp, t_int), vb = lir_new_val(fp, t_int);
    int vp = lir_new_val(fp, t_poly), va = lir_new_val(fp, t_poly);
    int vc = lir_new_val(fp, t_bool), vs = lir_new_val(fp, t_str);
    lir_emit(fp, b0, LIR_CONST_INT, vi, 0)->u.i = 5;
    LirInst *ib = lir_emit(fp, b0, LIR_CALL_OP, vb, 0);
    ib->u.bop.row = &r_bit; ib->a = vi; ib->b = vi;
    lir_emit(fp, b0, LIR_CONST_NIL, vp, 0);
    LirInst *pa = lir_emit(fp, b0, LIR_CALL_OP, va, 0);
    pa->u.bop.row = &r_add; pa->a = vp; pa->b = vp;
    LirInst *pl = lir_emit(fp, b0, LIR_CALL_OP, vc, 0);
    pl->u.bop.row = &r_lt; pl->a = va; pl->b = vp;
    LirInst *ts = lir_emit(fp, b0, LIR_TO_S, vs, 0);
    ts->a = va; ts->u.i = 1;
    fp->blocks[b0].term.kind = LIR_TERM_RET; fp->blocks[b0].term.ret_val = vs;
    if (lir_verify(fp) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#25a valid v6.0 poly binop/bit/to_s rejected)\n");
      fails++;
    }
    ts->u.i = 2;
    if (!lir_verify(fp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#25b accepted invalid to_s mode)\n");
      fails++;
    }
    ts->u.i = 1;
    ts->a = vi;
    if (!lir_verify(fp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#25c accepted unboxed operand in to_s mode 1)\n");
      fails++;
    }
    ts->a = va;
    pa->a = vi;
    if (!lir_verify(fp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#25d accepted unboxed operand in poly binop)\n");
      fails++;
    }
    pa->a = vp;
    BuiltinOp r_eq_bad = { .recv = TY_NIL, .name = "==", .prim = BP_EQ,
                           .eff_flags = BOP_EFF_NO_GC };
    pl->u.bop.row = &r_eq_bad;
    if (!lir_verify(fp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#25e accepted NO_GC row in poly cmp call_op)\n");
      fails++;
    }
    lir_func_free(fp);
  }
  /* #26: v6.1 opt_unwrap bitrecv (kind=4) & symbol switch verification. */
  {
    Repr t_int = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    Repr t_oint = lir_test_repr(TY_INT, RK_OPT, 0, 1);
    Repr t_oflt = lir_test_repr(TY_FLOAT, RK_OPT, 0, 1);
    Repr t_flt = lir_test_repr(TY_FLOAT, RK_SCALAR, 0, 0);
    Repr t_sym = lir_test_repr(TY_SYMBOL, RK_SCALAR, 0, 0);
    ScopeAbi abi;
    memset(&abi, 0, sizeof abi);
    abi.ret = t_int;
    LirFunc *fb = lir_func_new(NULL, abi, 0);
    int b0 = lir_new_block(fb), b1 = lir_new_block(fb), b2 = lir_new_block(fb);
    int vi = lir_new_val(fb, t_int), vo = lir_new_val(fb, t_oint), vu = lir_new_val(fb, t_int);
    int vs = lir_new_val(fb, t_sym);
    lir_emit(fb, b0, LIR_CONST_INT, vi, 0)->u.i = 7;
    lir_emit(fb, b0, LIR_OPT_WRAP, vo, 0)->a = vi;
    LirInst *uw = lir_emit(fb, b0, LIR_OPT_UNWRAP, vu, 0);
    uw->a = vo; uw->u.unwrap.kind = 4; uw->u.unwrap.nil_msg = "&";
    LirInst *cs = lir_emit(fb, b0, LIR_CONST_SYM, vs, 0);
    cs->u.sym.id = 0; cs->u.sym.name = "a";
    fb->blocks[b0].term.kind = LIR_TERM_SWITCH;
    fb->blocks[b0].term.cond = vs;
    lir_edge_set(&fb->blocks[b0].term.edge, b2, NULL, 0);
    lir_term_add_case(&fb->blocks[b0].term, 0, b1, NULL, 0);
    fb->blocks[b1].term.kind = LIR_TERM_RET; fb->blocks[b1].term.ret_val = vu;
    fb->blocks[b2].term.kind = LIR_TERM_RET; fb->blocks[b2].term.ret_val = vi;
    if (lir_verify(fb) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#26a valid bitrecv unwrap + sym switch rejected)\n");
      fails++;
    }
    uw->u.unwrap.nil_msg = NULL;
    if (!lir_verify(fb)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#26b accepted bitrecv unwrap without op name)\n");
      fails++;
    }
    uw->u.unwrap.kind = 5; uw->u.unwrap.nil_msg = NULL;
    if (lir_verify(fb) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#26c valid opt_unwrap kind=5 rejected)\n");
      fails++;
    }
    uw->u.unwrap.kind = 6; uw->u.unwrap.nil_msg = "Integer";
    if (lir_verify(fb) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#26d valid opt_unwrap kind=6 rejected)\n");
      fails++;
    }
    uw->u.unwrap.kind = 6; uw->u.unwrap.nil_msg = NULL;
    if (!lir_verify(fb)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#26d2 accepted opt_unwrap kind=6 without class name)\n");
      fails++;
    }
    uw->u.unwrap.kind = 7; uw->u.unwrap.nil_msg = "&";
    if (!lir_verify(fb)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#26d3 accepted opt_unwrap kind=7)\n");
      fails++;
    }
    lir_func_free(fb);

    LirFunc *ff = lir_func_new(NULL, abi, 0);
    int f0 = lir_new_block(ff);
    int vf = lir_new_val(ff, t_flt), vof = lir_new_val(ff, t_oflt), vuf = lir_new_val(ff, t_flt);
    int vr = lir_new_val(ff, t_int);
    lir_emit(ff, f0, LIR_CONST_FLOAT, vf, 0)->u.f = 1.0;
    lir_emit(ff, f0, LIR_OPT_WRAP, vof, 0)->a = vf;
    LirInst *uf = lir_emit(ff, f0, LIR_OPT_UNWRAP, vuf, 0);
    uf->a = vof; uf->u.unwrap.kind = 4; uf->u.unwrap.nil_msg = "&";
    lir_emit(ff, f0, LIR_CONST_INT, vr, 0)->u.i = 0;
    ff->blocks[f0].term.kind = LIR_TERM_RET; ff->blocks[f0].term.ret_val = vr;
    if (!lir_verify(ff)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#26e accepted bitrecv unwrap on float)\n");
      fails++;
    }
    uf->u.unwrap.kind = 5; uf->u.unwrap.nil_msg = NULL;
    if (!lir_verify(ff)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#26f accepted arg_of unwrap on float)\n");
      fails++;
    }
    lir_func_free(ff);
  }

  /* #27: v6.3 ops (FIBER_YIELD, CLASS_OF, POLY_INDEX, MASSIGN_GET, RANGE_NEW,
     ARRAY_SPLICE, TERM_ABORT) and no_gc CALL_DIRECT root-liveness contract. */
  {
    Repr t_int   = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    Repr t_poly  = lir_test_repr(TY_POLY, RK_BOXED, 0, 1);
    Repr t_str   = lir_test_repr(TY_STRING, RK_PTR, 1, 0);
    Repr t_cls   = lir_test_repr(TY_CLASS, RK_STRUCT, 0, 0);
    Repr t_rng   = lir_test_repr(TY_RANGE, RK_STRUCT, 0, 0);
    Repr t_iarr  = lir_test_repr(TY_INT_ARRAY, RK_PTR, 0, 0);
    Repr t_parr  = lir_test_repr(TY_POLY_ARRAY, RK_PTR, 0, 0);
    ScopeAbi abi;
    memset(&abi, 0, sizeof abi);
    abi.ret = t_poly;

    /* 27a: valid FIBER_YIELD, CLASS_OF, POLY_INDEX, MASSIGN_GET, RANGE_NEW, ARRAY_SPLICE */
    LirFunc *f = lir_func_new(NULL, abi, 0);
    int b0 = lir_new_block(f);
    int vi = lir_new_val(f, t_int), v0 = lir_new_val(f, t_int);
    int vp = lir_new_val(f, t_poly), vy = lir_new_val(f, t_poly);
    int vc = lir_new_val(f, t_cls), vpx = lir_new_val(f, t_poly);
    int vmg = lir_new_val(f, t_poly), vr = lir_new_val(f, t_rng);
    int va = lir_new_val(f, t_iarr);
    int vpa = lir_new_val(f, t_parr);
    lir_emit(f, b0, LIR_CONST_INT, vi, 0)->u.i = 1;
    lir_emit(f, b0, LIR_CONST_INT, v0, 0)->u.i = 0;
    lir_emit(f, b0, LIR_BOX, vp, 0)->a = vi;
    LirInst *fy = lir_emit(f, b0, LIR_RT_CALL, vy, 0);
    fy->u.rt_op = LIR_RT_FIBER_YIELD; fy->a = vp;
    LirInst *co = lir_emit(f, b0, LIR_CLASS_OF, vc, 0);
    co->a = vy;
    LirInst *pi = lir_emit(f, b0, LIR_RT_CALL, vpx, 0);
    pi->u.rt_op = LIR_RT_POLY_ARR_GET_HASH; pi->a = vy; pi->b = v0;
    LirInst *mg = lir_emit(f, b0, LIR_RT_CALL, vmg, 0);
    mg->u.rt_op = LIR_RT_MASSIGN_GET; mg->a = vpx; mg->b = v0;
    LirInst *rn = lir_emit(f, b0, LIR_RANGE_NEW, vr, 0);
    rn->a = v0; rn->b = vi; rn->u.i = 1;
    LirInst *al = lir_emit(f, b0, LIR_ARRAY_ALLOC, va, 0);
    al->u.alloc.ty = TY_INT_ARRAY; al->u.alloc.cap = 0;
    LirInst *sp = lir_emit(f, b0, LIR_RT_CALL, -1, 0);
    sp->u.rt_op = LIR_RT_INT_ARR_SPLICE; sp->a = va; sp->b = v0; sp->c_op = v0;
    lir_inst_set_args(sp, &vp, 1);
    LirInst *alp = lir_emit(f, b0, LIR_ARRAY_ALLOC, vpa, 0);
    alp->u.alloc.ty = TY_POLY_ARRAY; alp->u.alloc.cap = 0;
    LirInst *spp = lir_emit(f, b0, LIR_RT_CALL, -1, 0);
    spp->u.rt_op = LIR_RT_POLY_ARR_SPLICE; spp->a = vpa; spp->b = v0; spp->c_op = v0;
    lir_inst_set_args(spp, &vp, 1);
    f->blocks[b0].term.kind = LIR_TERM_RET;
    f->blocks[b0].term.ret_val = vmg;
    if (lir_verify(f) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#27a valid v6.3 ops rejected: %s)\n", lir_verify(f));
      fails++;
    }
    /* Negative checks: wrong operand/dst kinds */
    fy->a = vi;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#27b accepted non-boxed fiber_yield arg)\n");
      fails++;
    }
    fy->a = vp;
    f->vals[vc].repr = t_int;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#27c accepted non-class class_of dst)\n");
      fails++;
    }
    f->vals[vc].repr = t_cls;
    pi->a = vi;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#27d accepted non-boxed poly_index recv)\n");
      fails++;
    }
    pi->a = vy;
    f->vals[vmg].repr = t_int;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#27e accepted non-boxed massign_get dst)\n");
      fails++;
    }
    f->vals[vmg].repr = t_poly;
    rn->b = vp;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#27f accepted non-int range_new bound)\n");
      fails++;
    }
    rn->b = vi;
    sp->nargs = 0;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#27g accepted array_splice missing rhs)\n");
      fails++;
    }
    sp->nargs = 1;
    /* TERM_ABORT valid (String) vs invalid (int) */
    int vs = lir_new_val(f, t_str);
    LirInst *cs = lir_emit(f, b0, LIR_CONST_STR, vs, 0);
    cs->u.str.bytes = "boom"; cs->u.str.len = 4;
    f->vals[vs].non_null = 1;
    f->blocks[b0].term.kind = LIR_TERM_ABORT;
    f->blocks[b0].term.ret_val = vs;
    if (lir_verify(f) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#27h valid term_abort rejected)\n");
      fails++;
    }
    f->blocks[b0].term.ret_val = vi;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#27i accepted int term_abort msg)\n");
      fails++;
    }
    lir_func_free(f);

    /* 27j: no_gc CALL_DIRECT skips rooting live managed value across the call,
       while collecting CALL_DIRECT roots it. */
    ScopeAbi sabi;
    memset(&sabi, 0, sizeof sabi);
    sabi.ret = t_str;
    LirFunc *fn_ng = lir_func_new(NULL, sabi, 0);
    LirCalleeDesc cd;
    memset(&cd, 0, sizeof cd);
    cd.c_name = "sp_leaf_nogc";
    cd.abi.ret = t_int;
    cd.no_gc = 1;
    int cid_ng = lir_add_callee(fn_ng, &cd);
    int gb0 = lir_new_block(fn_ng);
    int gstr = lir_new_val(fn_ng, t_str), gres = lir_new_val(fn_ng, t_int);
    LirInst *gcs = lir_emit(fn_ng, gb0, LIR_CONST_STR, gstr, 0);
    gcs->u.str.bytes = "hi"; gcs->u.str.len = 2; fn_ng->vals[gstr].non_null = 1;
    LirInst *gc = lir_emit(fn_ng, gb0, LIR_CALL_DIRECT, gres, 0);
    gc->u.call.callee_id = cid_ng; gc->u.call.name = "leaf";
    fn_ng->blocks[gb0].term.kind = LIR_TERM_RET;
    fn_ng->blocks[gb0].term.ret_val = gstr;
    lir_compute_gc_roots(fn_ng);
    if (fn_ng->vals[gstr].needs_root) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#27j no_gc call unnecessarily rooted live str)\n");
      fails++;
    }
    fn_ng->callees[cid_ng].no_gc = 0;
    lir_compute_gc_roots(fn_ng);
    if (!fn_ng->vals[gstr].needs_root) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#27k collecting call failed to root live str)\n");
      fails++;
    }
    lir_func_free(fn_ng);

    /* 28: is_toplevel + HK_CONST store verification rules */
    ScopeAbi tabi;
    memset(&tabi, 0, sizeof tabi);
    tabi.ret_void = 1;
    LirFunc *ft = lir_func_new(NULL, tabi, 0);
    ft->is_toplevel = 1;
    LirSlotDesc csd;
    memset(&csd, 0, sizeof csd);
    csd.kind = HK_CONST;
    csd.cid = -1;
    csd.idx = 0;
    csd.ty = TY_INT;
    csd.repr = t_int;
    csd.c_name = "cst_X";
    csd.const_set_flag = "cst_X__set";
    csd.debug_name = "X";
    int csid = lir_add_slot(ft, &csd);
    int tb0 = lir_new_block(ft);
    int tv = lir_new_val(ft, t_int);
    LirInst *tc = lir_emit(ft, tb0, LIR_CONST_INT, tv, 0);
    tc->u.i = 42;
    LirInst *ts = lir_emit(ft, tb0, LIR_STORE_SLOT, -1, 0);
    ts->u.slot_id = csid;
    ts->a = tv;
    ft->blocks[tb0].term.kind = LIR_TERM_RET_VOID;
    if (lir_verify(ft) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#28a valid toplevel const store rejected)\n");
      fails++;
    }
    ft->is_toplevel = 0;
    if (!lir_verify(ft)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#28b accepted const store in non-toplevel)\n");
      fails++;
    }
    ft->is_toplevel = 1;
    ft->abi.ret_void = 0;
    ft->abi.ret = t_int;
    if (!lir_verify(ft)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#28d accepted non-void toplevel)\n");
      fails++;
    }
    ft->abi.ret_void = 1;
    LirSlotDesc bad_ls;
    memset(&bad_ls, 0, sizeof bad_ls);
    bad_ls.kind = HK_GVAR;
    bad_ls.cid = -1;
    bad_ls.idx = 0;
    bad_ls.ty = TY_INT;
    bad_ls.repr = t_int;
    bad_ls.c_name = "gv_x";
    bad_ls.const_set_flag = "cst_X__set";
    int bad_sid = lir_add_slot(ft, &bad_ls);
    ts->u.slot_id = bad_sid;
    if (!lir_verify(ft)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#28e accepted const_set_flag on non-HK_CONST)\n");
      fails++;
    }
    lir_func_free(ft);

  }
  return fails;
}

static int lir_self_test_part3(void) {
  int fails = 0;
  {
    Repr t_int   = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    Repr t_poly  = lir_test_repr(TY_POLY, RK_BOXED, 0, 1);
    Repr t_str   = lir_test_repr(TY_STRING, RK_PTR, 1, 0);
    Repr t_cls   = lir_test_repr(TY_CLASS, RK_STRUCT, 0, 0);
    Repr t_rng   = lir_test_repr(TY_RANGE, RK_STRUCT, 0, 0);
    Repr t_iarr  = lir_test_repr(TY_INT_ARRAY, RK_PTR, 0, 0);

    /* #29: v6.6 cell slots (never aliased), typed rescue + rescue_enter dst,
       LIR_RT_ARGV_STR, and LIR_RT_POLY_INTEGER verification. */
    ScopeAbi v66abi;
    memset(&v66abi, 0, sizeof v66abi);
    v66abi.ret = t_int;
    LirFunc *f66 = lir_func_new(NULL, v66abi, 1);
    lir_set_local_cname(f66, 0, "lv_x");
    LirSlotDesc cell_d;
    memset(&cell_d, 0, sizeof cell_d);
    cell_d.kind = HK_LOCAL;
    cell_d.is_cell = 1;
    cell_d.cid = -1;
    cell_d.idx = 0;
    cell_d.ty = TY_INT;
    cell_d.repr = t_int;
    cell_d.c_name = "(*_cell_x)";
    int csid66 = lir_add_slot(f66, &cell_d);
    int b66 = lir_new_block(f66);
    int vcell = lir_new_val(f66, t_int);
    LirInst *lcell = lir_emit(f66, b66, LIR_LOAD_SLOT, vcell, 0);
    lcell->u.slot_id = csid66;
    Repr t_sarr = lir_test_repr(TY_STR_ARRAY, RK_PTR, 0, 0);
    Repr t_poly66 = lir_test_repr(TY_POLY, RK_BOXED, 0, 1);
    int vargv = lir_new_val(f66, t_sarr);
    f66->vals[vargv].non_null = 1;
    lir_emit(f66, b66, LIR_RT_CALL, vargv, 0)->u.rt_op = LIR_RT_ARGV_STR;
    int vbx66 = lir_new_val(f66, t_poly66);
    lir_emit(f66, b66, LIR_BOX, vbx66, 0)->a = vcell;
    int vconv = lir_new_val(f66, t_int);
    LirInst *kc = lir_emit(f66, b66, LIR_RT_CALL, vconv, 0);
    kc->u.rt_op = LIR_RT_POLY_INTEGER; kc->a = vbx66;
    f66->blocks[b66].term.kind = LIR_TERM_RET;
    f66->blocks[b66].term.ret_val = vconv;
    if (lir_verify(f66) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#29a valid cell/argv/kconv rejected)\n");
      fails++;
    }
    lir_compute_gc_roots(f66);
    if (f66->vals[vcell].alias_kind != LIR_ALIAS_NONE) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#29b cell local was aliased)\n");
      fails++;
    }
    f66->slots[csid66].kind = HK_GVAR;
    if (!lir_verify(f66)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#29c accepted is_cell on HK_GVAR)\n");
      fails++;
    }
    f66->slots[csid66].kind = HK_LOCAL;
    f66->vals[vargv].repr = t_int;
    if (!lir_verify(f66)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#29d accepted non-array argv_str dst)\n");
      fails++;
    }
    f66->vals[vargv].repr = t_sarr;
    kc->u.rt_op = LIR_RT_COUNT;
    if (!lir_verify(f66)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#29e accepted bad rt_call op)\n");
      fails++;
    }
    kc->u.rt_op = LIR_RT_POLY_INTEGER;
    kc->a = vargv;
    if (!lir_verify(f66)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#29f accepted StrArray arg to poly_Integer)\n");
      fails++;
    }
    lir_func_free(f66);

    /* #29g: LIR_EXC_RESCUE_ENTER boxed dst valid vs non-boxed rejected */
    LirFunc *fex = lir_func_new(NULL, v66abi, 0);
    int eb0 = lir_new_block(fex), eb_try = lir_new_block(fex), eb_c = lir_new_block(fex);
    int eb_r = lir_new_block(fex), eb_rr = lir_new_block(fex);
    fex->blocks[eb0].term.kind = LIR_TERM_TRY;
    lir_edge_set(&fex->blocks[eb0].term.edge, eb_try, NULL, 0);
    lir_edge_set(&fex->blocks[eb0].term.else_edge, eb_c, NULL, 0);
    fex->blocks[eb_try].unwind_bb = eb_c;
    int ezero = lir_new_val(fex, t_int);
    lir_emit(fex, eb_try, LIR_CONST_INT, ezero, 0)->u.i = 0;
    lir_emit(fex, eb_try, LIR_EXC_POP, -1, 0);
    fex->blocks[eb_try].term.kind = LIR_TERM_RET;
    fex->blocks[eb_try].term.ret_val = ezero;
    lir_emit(fex, eb_c, LIR_EXC_LAND, -1, 0);
    int em = lir_new_val(fex, lir_test_repr(TY_BOOL, RK_SCALAR, 0, 0));
    LirInst *emi = lir_emit(fex, eb_c, LIR_EXC_MATCH_STD, em, 0);
    emi->u.exc_cls = "ArgumentError";
    fex->blocks[eb_c].term.kind = LIR_TERM_BRANCH;
    fex->blocks[eb_c].term.cond = em;
    lir_edge_set(&fex->blocks[eb_c].term.edge, eb_r, NULL, 0);
    lir_edge_set(&fex->blocks[eb_c].term.else_edge, eb_rr, NULL, 0);
    fex->blocks[eb_rr].term.kind = LIR_TERM_RERAISE;
    fex->blocks[eb_rr].term.ret_val = -1;
    int ebox = lir_new_val(fex, t_poly);
    lir_emit(fex, eb_r, LIR_EXC_RESCUE_ENTER, ebox, 0);
    lir_emit(fex, eb_r, LIR_EXC_RESCUE_EXIT, -1, 0);
    int eone = lir_new_val(fex, t_int);
    lir_emit(fex, eb_r, LIR_CONST_INT, eone, 0)->u.i = 1;
    fex->blocks[eb_r].term.kind = LIR_TERM_RET;
    fex->blocks[eb_r].term.ret_val = eone;
    if (lir_verify(fex) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#29g valid typed rescue + boxed dst rejected)\n");
      fails++;
    }
    fex->vals[ebox].repr = t_int;
    if (!lir_verify(fex)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#29h accepted int rescue_enter dst)\n");
      fails++;
    }
    fex->vals[ebox].repr = t_poly;
    emi->u.exc_cls = "";
    if (!lir_verify(fex)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#29k accepted empty exc_cls)\n");
      fails++;
    }
    emi->u.exc_cls = "Bad\"Name";
    if (!lir_verify(fex)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#29k2 accepted unsafe exc_cls)\n");
      fails++;
    }
    emi->u.exc_cls = "ArgumentError";
    /* #29l: conflicting is_cell on same HK_LOCAL idx rejected */
    LirSlotDesc sc0 = { .kind = HK_LOCAL, .cid = -1, .idx = 0, .ivar_nilbit_idx = -1, .c_name = "lv_x", .repr = t_int, .is_cell = 0 };
    LirSlotDesc sc1 = { .kind = HK_LOCAL, .cid = -1, .idx = 0, .ivar_nilbit_idx = -1, .c_name = "(*_cell_x)", .repr = t_int, .is_cell = 1 };
    lir_add_slot(fex, &sc0);
    lir_add_slot(fex, &sc1);
    if (!lir_verify(fex)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#29l accepted conflicting is_cell on same local)\n");
      fails++;
    }
    lir_func_free(fex);

    /* #29i: BP_POLY_TO_I valid vs NO_GC / bad dst rejected */
    LirFunc *fpn = lir_func_new(NULL, v66abi, 0);
    int pb0 = lir_new_block(fpn);
    int pv = lir_new_val(fpn, t_poly);
    lir_emit(fpn, pb0, LIR_CONST_NIL, pv, 0);
    int pi_dst = lir_new_val(fpn, t_int);
    BuiltinOp good_pti = { BOP_POLY_BINOP, "to_i", 0, 0, BF_ANY, TY_INT, BOPE_NONE, NULL, 0, 0, 0, .prim = BP_POLY_TO_I, .eff_flags = BOP_EFF_PROTECT_RECV };
    BuiltinOp bad_pti = good_pti;
    bad_pti.eff_flags |= BOP_EFF_NO_GC;
    LirInst *pinst = lir_emit(fpn, pb0, LIR_CALL_OP, pi_dst, 0);
    pinst->u.bop.row = &good_pti;
    pinst->a = pv;
    fpn->blocks[pb0].term.kind = LIR_TERM_RET;
    fpn->blocks[pb0].term.ret_val = pi_dst;
    if (lir_verify(fpn) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#29i valid BP_POLY_TO_I rejected)\n");
      fails++;
    }
    pinst->u.bop.row = &bad_pti;
    if (!lir_verify(fpn)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#29j accepted NO_GC BP_POLY_TO_I)\n");
      fails++;
    }
    lir_func_free(fpn);
  }
  /* #30: v6.7 LIR_CONST_CLASS and BP_STR_START_WITH/HASH_KEYS/HASH_DELETE/RANGE_TO_A/POW */
  {
    Repr t_int = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    ScopeAbi v67abi;
    memset(&v67abi, 0, sizeof v67abi);
    v67abi.ret = t_int;
    Repr t_cls = lir_test_repr(TY_CLASS, RK_STRUCT, 0, 0);
    Repr t_str = lir_test_repr(TY_STRING, RK_PTR, 1, 0);
    Repr t_str_nil = lir_test_repr(TY_STRING, RK_PTR, 1, 1);
    Repr t_bool = lir_test_repr(TY_BOOL, RK_SCALAR, 0, 0);
    Repr t_flt = lir_test_repr(TY_FLOAT, RK_SCALAR, 0, 0);
    Repr t_sih = lir_test_repr(TY_STR_INT_HASH, RK_PTR, 0, 0);
    Repr t_ssh = lir_test_repr(TY_STR_STR_HASH, RK_PTR, 0, 0);
    Repr t_symh = lir_test_repr(TY_SYM_POLY_HASH, RK_PTR, 0, 0);
    Repr t_sarr = lir_test_repr(TY_STR_ARRAY, RK_PTR, 0, 0);
    Repr t_iarr = lir_test_repr(TY_INT_ARRAY, RK_PTR, 0, 0);
    Repr t_rng = lir_test_repr(TY_RANGE, RK_STRUCT, 0, 0);

    /* #30a-d: LIR_CONST_CLASS */
    LirFunc *fc = lir_func_new(NULL, v67abi, 0);
    int cb = lir_new_block(fc);
    int vc1 = lir_new_val(fc, t_cls);
    int vc2 = lir_new_val(fc, t_cls);
    int vret = lir_new_val(fc, t_int);
    LirInst *ic1 = lir_emit(fc, cb, LIR_CONST_CLASS, vc1, 0);
    ic1->u.cls.id = 42; ic1->u.cls.name = NULL;
    LirInst *ic2 = lir_emit(fc, cb, LIR_CONST_CLASS, vc2, 0);
    ic2->u.cls.id = -1; ic2->u.cls.name = "Math";
    lir_emit(fc, cb, LIR_CONST_INT, vret, 0)->u.i = 0;
    fc->blocks[cb].term.kind = LIR_TERM_RET;
    fc->blocks[cb].term.ret_val = vret;
    if (lir_verify(fc) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30a valid const_class rejected)\n");
      fails++;
    }
    fc->vals[vc1].repr = t_int;
    if (!lir_verify(fc)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30b accepted non-class const_class dst)\n");
      fails++;
    }
    fc->vals[vc1].repr = t_cls;
    ic2->u.cls.name = "";
    if (!lir_verify(fc)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30c accepted empty const_class name)\n");
      fails++;
    }
    ic2->u.cls.name = "Bad\"Cls";
    if (!lir_verify(fc)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30d accepted unsafe const_class name)\n");
      fails++;
    }
    lir_func_free(fc);

    /* #30e-f: BP_STR_START_WITH */
    LirFunc *fs = lir_func_new(NULL, v67abi, 0);
    int sb = lir_new_block(fs);
    int vs1 = lir_new_val(fs, t_str); fs->vals[vs1].non_null = 1;
    int vs2 = lir_new_val(fs, t_str); fs->vals[vs2].non_null = 1;
    int vb = lir_new_val(fs, t_bool);
    int vi = lir_new_val(fs, t_int);
    LirInst *cs1 = lir_emit(fs, sb, LIR_CONST_STR, vs1, 0); cs1->u.str.bytes = "ab"; cs1->u.str.len = 2; cs1->u.str.frozen = 1;
    LirInst *cs2 = lir_emit(fs, sb, LIR_CONST_STR, vs2, 0); cs2->u.str.bytes = "a"; cs2->u.str.len = 1; cs2->u.str.frozen = 1;
    lir_emit(fs, sb, LIR_CONST_INT, vi, 0)->u.i = 1;
    BuiltinOp r_sw = { TY_STRING, "start_with?", 1, 1, BF_ANY, TY_BOOL, BOPE_NONE, NULL, BOP_K(TY_STRING), 0, 0, .prim = BP_STR_START_WITH, .eff_flags = BOP_EFF_NO_GC | BOP_EFF_RECV_CSTR };
    LirInst *isw = lir_emit(fs, sb, LIR_CALL_OP, vb, 0);
    isw->u.bop.row = &r_sw; isw->a = vs1; isw->b = vs2;
    fs->blocks[sb].term.kind = LIR_TERM_RET;
    fs->blocks[sb].term.ret_val = vi;
    if (lir_verify(fs) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30e valid BP_STR_START_WITH rejected)\n");
      fails++;
    }
    isw->b = vi;
    if (!lir_verify(fs)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30f accepted int arg to BP_STR_START_WITH)\n");
      fails++;
    }
    lir_func_free(fs);

    /* #30g-o: BP_HASH_KEYS and BP_HASH_DELETE */
    LirFunc *fh = lir_func_new(NULL, v67abi, 0);
    int hb = lir_new_block(fh);
    int vh1 = lir_new_val(fh, t_sih); fh->vals[vh1].non_null = 1;
    int vh2 = lir_new_val(fh, t_ssh); fh->vals[vh2].non_null = 1;
    int vh3 = lir_new_val(fh, t_symh); fh->vals[vh3].non_null = 1;
    int vk = lir_new_val(fh, t_str); fh->vals[vk].non_null = 1;
    int vks = lir_new_val(fh, t_sarr); fh->vals[vks].non_null = 1;
    int vdel = lir_new_val(fh, t_str_nil);
    int vdel_i = lir_new_val(fh, lir_test_repr(TY_INT, RK_OPT, 0, 1));
    int vdel_p = lir_new_val(fh, lir_test_repr(TY_POLY, RK_BOXED, 0, 0));
    int vsym = lir_new_val(fh, lir_test_repr(TY_SYMBOL, RK_SCALAR, 0, 0)); fh->vals[vsym].non_null = 1;
    int vret2 = lir_new_val(fh, t_int);
    lir_emit(fh, hb, LIR_HASH_ALLOC, vh1, 0)->u.ty = TY_STR_INT_HASH;
    lir_emit(fh, hb, LIR_HASH_ALLOC, vh2, 0)->u.ty = TY_STR_STR_HASH;
    lir_emit(fh, hb, LIR_HASH_ALLOC, vh3, 0)->u.ty = TY_SYM_POLY_HASH;
    LirInst *ck = lir_emit(fh, hb, LIR_CONST_STR, vk, 0); ck->u.str.bytes = "k"; ck->u.str.len = 1; ck->u.str.frozen = 1;
    LirInst *csym = lir_emit(fh, hb, LIR_CONST_SYM, vsym, 0); csym->u.sym.id = 0; csym->u.sym.name = "k";
    lir_emit(fh, hb, LIR_CONST_INT, vret2, 0)->u.i = 0;
    BuiltinOp r_hk = { BOP_ANY_HASH, "keys", 0, 0, BF_ANY, BOPR_HASH_KEYS, BOPE_HASH_KEYS, .prim = BP_HASH_KEYS, .eff_flags = BOP_EFF_PROTECT_RECV };
    BuiltinOp r_hk_nogc = r_hk; r_hk_nogc.eff_flags |= BOP_EFF_NO_GC;
    BuiltinOp r_hd = { BOP_ANY_HASH, "delete", 1, 1, BF_NONE, BOPR_HASH_VAL, BOPE_HASH_DELETE, NULL, 0, 0, BOPF_MAY_NIL, .prim = BP_HASH_DELETE, .eff_flags = BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0 };
    BuiltinOp r_hd_noprot = r_hd; r_hd_noprot.eff_flags = BOP_EFF_PROTECT_RECV;
    LirInst *ihk = lir_emit(fh, hb, LIR_CALL_OP, vks, 0); ihk->u.bop.row = &r_hk; ihk->a = vh1;
    LirInst *ihd = lir_emit(fh, hb, LIR_CALL_OP, vdel, 0); ihd->u.bop.row = &r_hd; ihd->a = vh2; ihd->b = vk;
    LirInst *ihdi = lir_emit(fh, hb, LIR_CALL_OP, vdel_i, 0); ihdi->u.bop.row = &r_hd; ihdi->a = vh1; ihdi->b = vk;
    LirInst *ihdp = lir_emit(fh, hb, LIR_CALL_OP, vdel_p, 0); ihdp->u.bop.row = &r_hd; ihdp->a = vh3; ihdp->b = vsym;
    fh->blocks[hb].term.kind = LIR_TERM_RET;
    fh->blocks[hb].term.ret_val = vret2;
    if (lir_verify(fh) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30g valid hash.keys/delete rejected)\n");
      fails++;
    }
    fh->vals[vks].repr = t_iarr;
    if (!lir_verify(fh)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30h accepted wrong hash.keys dst)\n");
      fails++;
    }
    fh->vals[vks].repr = t_sarr;
    ihk->a = vh3;
    if (!lir_verify(fh)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30i accepted TY_SYM_POLY_HASH hash.keys)\n");
      fails++;
    }
    ihk->a = vh1;
    ihk->u.bop.row = &r_hk_nogc;
    if (!lir_verify(fh)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30j accepted NO_GC hash.keys)\n");
      fails++;
    }
    ihk->u.bop.row = &r_hk;
    ihd->u.bop.row = &r_hd_noprot;
    if (!lir_verify(fh)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30j2 accepted missing PROTECT_ARG0 hash.delete)\n");
      fails++;
    }
    ihd->u.bop.row = &r_hd;
    fh->vals[vdel].non_null = 1;
    if (!lir_verify(fh)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30k accepted non_null hash.delete str dst)\n");
      fails++;
    }
    fh->vals[vdel].non_null = 0;
    fh->vals[vdel].repr = t_str;
    if (!lir_verify(fh)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30l accepted may_nil=0 hash.delete str dst)\n");
      fails++;
    }
    fh->vals[vdel].repr = t_str_nil;
    ihd->b = vret2;
    if (!lir_verify(fh)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30m accepted int key for str hash.delete)\n");
      fails++;
    }
    ihd->b = vk;
    fh->vals[vdel_i].repr = t_int;
    if (!lir_verify(fh)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30n1 accepted non-opt int hash.delete dst)\n");
      fails++;
    }
    fh->vals[vdel_i].repr = lir_test_repr(TY_INT, RK_OPT, 0, 1);
    fh->vals[vdel_p].repr = t_int;
    if (!lir_verify(fh)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30n2 accepted non-boxed poly hash.delete dst)\n");
      fails++;
    }
    lir_func_free(fh);

    /* #30o-t: BP_RANGE_TO_A and BP_POW */
    LirFunc *fp = lir_func_new(NULL, v67abi, 0);
    int pb = lir_new_block(fp);
    int va = lir_new_val(fp, t_int);
    int ve = lir_new_val(fp, t_int);
    int vf = lir_new_val(fp, t_flt);
    int vopt = lir_new_val(fp, lir_test_repr(TY_INT, RK_OPT, 0, 1));
    int vrng = lir_new_val(fp, t_rng);
    int vra = lir_new_val(fp, t_iarr); fp->vals[vra].non_null = 1;
    int vpi = lir_new_val(fp, t_int);
    int vpf = lir_new_val(fp, t_flt);
    lir_emit(fp, pb, LIR_CONST_INT, va, 0)->u.i = 2;
    lir_emit(fp, pb, LIR_CONST_INT, ve, 0)->u.i = 3;
    lir_emit(fp, pb, LIR_CONST_FLOAT, vf, 0)->u.f = 0.5;
    lir_emit(fp, pb, LIR_OPT_WRAP, vopt, 0)->a = va;
    LirInst *irn = lir_emit(fp, pb, LIR_RANGE_NEW, vrng, 0); irn->a = va; irn->b = ve; irn->u.i = 0;
    BuiltinOp r_rta = { TY_RANGE, "to_a", 0, 0, BF_NONE, TY_INT_ARRAY, BOPE_NONE, NULL, 0, 0, 0, .prim = BP_RANGE_TO_A };
    BuiltinOp r_pow = { TY_INT, "**", 1, 1, BF_ANY, TY_UNKNOWN, BOPE_NONE, NULL, BOP_K(TY_INT), 0, 0, .prim = BP_POW, .eff_flags = BOP_EFF_NO_GC };
    LirInst *irta = lir_emit(fp, pb, LIR_CALL_OP, vra, 0); irta->u.bop.row = &r_rta; irta->a = vrng;
    LirInst *ip1 = lir_emit(fp, pb, LIR_CALL_OP, vpi, 0); ip1->u.bop.row = &r_pow; ip1->a = va; ip1->b = ve;
    LirInst *ip2 = lir_emit(fp, pb, LIR_CALL_OP, vpf, 0); ip2->u.bop.row = &r_pow; ip2->a = va; ip2->b = vf;
    fp->blocks[pb].term.kind = LIR_TERM_RET;
    fp->blocks[pb].term.ret_val = vpi;
    if (lir_verify(fp) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30o valid range.to_a/pow rejected)\n");
      fails++;
    }
    fp->vals[vra].repr = t_sarr;
    if (!lir_verify(fp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30p accepted StrArray range.to_a dst)\n");
      fails++;
    }
    fp->vals[vra].repr = t_iarr;
    fp->vals[vpi].repr = t_flt;
    if (!lir_verify(fp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30q accepted int**int -> float)\n");
      fails++;
    }
    fp->vals[vpi].repr = t_int;
    ip2->a = vf; ip2->b = ve;
    if (!lir_verify(fp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30r accepted float**int -> float)\n");
      fails++;
    }
    ip2->a = va; ip2->b = vf;
    ip1->a = vopt;
    if (!lir_verify(fp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30s accepted RK_OPT recv to pow)\n");
      fails++;
    }
    ip1->a = va;
    fp->vals[vpi].repr.big = 1;
    if (!lir_verify(fp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#30t accepted big dst to pow)\n");
      fails++;
    }
    lir_func_free(fp);
  }
  /* #31: v6.8 LIR_CLASS_PRESENT_CHK, LIR_TERM_RAISE_NOMETHOD args,
     BP_ARR_DUP/REVERSE_BANG/POP/SHIFT/EQ/NE, LIR_STR_APPEND mode 3, LIR_PIDX_SYM */
  {
    Repr t_int = lir_test_repr(TY_INT, RK_SCALAR, 0, 0);
    Repr t_oint = lir_test_repr(TY_INT, RK_OPT, 0, 1);
    Repr t_bool = lir_test_repr(TY_BOOL, RK_SCALAR, 0, 0);
    Repr t_sym = lir_test_repr(TY_SYMBOL, RK_SCALAR, 0, 0);
    Repr t_str = lir_test_repr(TY_STRING, RK_PTR, 1, 0);
    Repr t_str_nil = lir_test_repr(TY_STRING, RK_PTR, 1, 1);
    Repr t_poly = lir_test_repr(TY_POLY, RK_BOXED, 0, 0);
    Repr t_iarr = lir_test_repr(TY_INT_ARRAY, RK_PTR, 0, 0);
    Repr t_iarr_nil = lir_test_repr(TY_INT_ARRAY, RK_PTR, 0, 1);
    Repr t_sarr = lir_test_repr(TY_STR_ARRAY, RK_PTR, 0, 0);
    Repr t_parr = lir_test_repr(TY_POLY_ARRAY, RK_PTR, 0, 0);
    ScopeAbi v68abi;
    memset(&v68abi, 0, sizeof v68abi);
    v68abi.ret = t_int;

    /* #31a-d: LIR_CLASS_PRESENT_CHK */
    LirFunc *fcp = lir_func_new(NULL, v68abi, 0);
    int bcp = lir_new_block(fcp);
    LirInst *icp = lir_emit(fcp, bcp, LIR_CLASS_PRESENT_CHK, -1, 0);
    icp->u.cls.id = 3; icp->u.cls.name = "Optcarrot::Pad";
    int vr0 = lir_new_val(fcp, t_int);
    lir_emit(fcp, bcp, LIR_CONST_INT, vr0, 0)->u.i = 0;
    fcp->blocks[bcp].term.kind = LIR_TERM_RET;
    fcp->blocks[bcp].term.ret_val = vr0;
    if (lir_verify(fcp) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31a valid class_present_chk rejected)\n");
      fails++;
    }
    icp->u.cls.id = -1;
    if (!lir_verify(fcp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31b accepted negative class_present_chk id)\n");
      fails++;
    }
    icp->u.cls.id = 3; icp->u.cls.name = "";
    if (!lir_verify(fcp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31c accepted empty class_present_chk name)\n");
      fails++;
    }
    icp->u.cls.name = "Bad\"Name";
    if (!lir_verify(fcp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31d accepted unsafe class_present_chk name)\n");
      fails++;
    }
    lir_func_free(fcp);

    /* #31e-h: LIR_TERM_RAISE_NOMETHOD with boxed args */
    LirFunc *fnm = lir_func_new(NULL, v68abi, 0);
    int bnm = lir_new_block(fnm);
    int vnr = lir_new_val(fnm, t_poly);
    int vna = lir_new_val(fnm, t_poly);
    int vni = lir_new_val(fnm, t_int);
    lir_emit(fnm, bnm, LIR_CONST_NIL, vnr, 0);
    lir_emit(fnm, bnm, LIR_CONST_NIL, vna, 0);
    lir_emit(fnm, bnm, LIR_CONST_INT, vni, 0)->u.i = 1;
    fnm->blocks[bnm].term.kind = LIR_TERM_RAISE_NOMETHOD;
    fnm->blocks[bnm].term.ret_val = vnr;
    fnm->blocks[bnm].term.exc_cls = "missing_op";
    int nma[1] = { vna };
    lir_term_set_args(&fnm->blocks[bnm].term, nma, 1);
    if (lir_verify(fnm) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31e valid raise_nomethod args rejected)\n");
      fails++;
    }
    fnm->blocks[bnm].term.args[0] = vni;
    if (!lir_verify(fnm)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31f accepted non-boxed raise_nomethod arg)\n");
      fails++;
    }
    fnm->blocks[bnm].term.args[0] = vna;
    fnm->blocks[bnm].term.exc_cls = "bad\"sel";
    if (!lir_verify(fnm)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31g accepted unsafe raise_nomethod selector)\n");
      fails++;
    }
    fnm->blocks[bnm].term.exc_cls = NULL;
    fnm->blocks[bnm].term.kind = LIR_TERM_RET;
    fnm->blocks[bnm].term.ret_val = vni;
    if (!lir_verify_structure(fnm)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31h accepted args on non-nomethod terminator)\n");
      fails++;
    }
    lir_func_free(fnm);

    /* #31i-p: BP_ARR_DUP, BP_ARR_REVERSE_BANG, BP_ARR_POP, BP_ARR_SHIFT, BP_ARR_EQ, BP_ARR_NE */
    LirFunc *fa = lir_func_new(NULL, v68abi, 0);
    int ba = lir_new_block(fa);
    int via = lir_new_val(fa, t_iarr); fa->vals[via].non_null = 1;
    int vian = lir_new_val(fa, t_iarr_nil);
    int vsa = lir_new_val(fa, t_sarr); fa->vals[vsa].non_null = 1;
    int vpa = lir_new_val(fa, t_parr); fa->vals[vpa].non_null = 1;
    int vdup = lir_new_val(fa, t_iarr_nil);
    int vrev = lir_new_val(fa, t_iarr); fa->vals[vrev].non_null = 1;
    int vpopi = lir_new_val(fa, t_oint);
    int vpops = lir_new_val(fa, t_str_nil);
    int vpopp = lir_new_val(fa, t_poly);
    int veq = lir_new_val(fa, t_bool);
    int vret = lir_new_val(fa, t_int);
    lir_emit(fa, ba, LIR_ARRAY_ALLOC, via, 0)->u.alloc.ty = TY_INT_ARRAY;
    lir_emit(fa, ba, LIR_CONST_NIL, vian, 0);
    lir_emit(fa, ba, LIR_ARRAY_ALLOC, vsa, 0)->u.alloc.ty = TY_STR_ARRAY;
    lir_emit(fa, ba, LIR_ARRAY_ALLOC, vpa, 0)->u.alloc.ty = TY_POLY_ARRAY;
    lir_emit(fa, ba, LIR_CONST_INT, vret, 0)->u.i = 0;
    BuiltinOp r_dup = { BOP_ANY_ARRAY, "dup", 0, 0, BF_ANY, BOPR_SELF, BOPE_NONE, NULL, 0, 0, 0, .prim = BP_ARR_DUP, .eff_flags = BOP_EFF_PROTECT_RECV };
    BuiltinOp r_dup_nogc = r_dup; r_dup_nogc.eff_flags |= BOP_EFF_NO_GC;
    BuiltinOp r_rev = { BOP_ANY_ARRAY, "reverse!", 0, 0, BF_ANY, BOPR_SELF, BOPE_NONE, NULL, 0, 0, 0, .prim = BP_ARR_REVERSE_BANG, .eff_flags = BOP_EFF_PROTECT_RECV };
    BuiltinOp r_pop = { BOP_ANY_ARRAY, "pop", 0, 0, BF_ANY, BOPR_ELEM, BOPE_NONE, NULL, 0, 0, 0, .prim = BP_ARR_POP, .eff_flags = BOP_EFF_PROTECT_RECV };
    BuiltinOp r_eq  = { BOP_ANY_ARRAY, "==", 1, 1, BF_ANY, TY_UNKNOWN, BOPE_NONE, NULL, 0, 0, 0, .prim = BP_ARR_EQ, .eff_flags = BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0 };
    BuiltinOp r_eq_noprot = r_eq; r_eq_noprot.eff_flags = BOP_EFF_PROTECT_RECV;
    LirInst *idup = lir_emit(fa, ba, LIR_CALL_OP, vdup, 0); idup->u.bop.row = &r_dup; idup->a = vian;
    LirInst *irev = lir_emit(fa, ba, LIR_CALL_OP, vrev, 0); irev->u.bop.row = &r_rev; irev->a = via;
    LirInst *ipopi = lir_emit(fa, ba, LIR_CALL_OP, vpopi, 0); ipopi->u.bop.row = &r_pop; ipopi->a = via;
    LirInst *ipops = lir_emit(fa, ba, LIR_CALL_OP, vpops, 0); ipops->u.bop.row = &r_pop; ipops->a = vsa;
    LirInst *ipopp = lir_emit(fa, ba, LIR_CALL_OP, vpopp, 0); ipopp->u.bop.row = &r_pop; ipopp->a = vpa;
    LirInst *ieq = lir_emit(fa, ba, LIR_CALL_OP, veq, 0); ieq->u.bop.row = &r_eq; ieq->a = via; ieq->b = vian;
    fa->blocks[ba].term.kind = LIR_TERM_RET;
    fa->blocks[ba].term.ret_val = vret;
    if (lir_verify(fa) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31i valid array dup/rev/pop/eq rejected)\n");
      fails++;
    }
    fa->vals[vdup].non_null = 1;
    if (!lir_verify(fa)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31j accepted non_null dup dst for nullable recv)\n");
      fails++;
    }
    fa->vals[vdup].non_null = 0;
    idup->u.bop.row = &r_dup_nogc;
    if (!lir_verify(fa)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31k accepted NO_GC arr.dup)\n");
      fails++;
    }
    idup->u.bop.row = &r_dup;
    irev->a = vian; irev->u.bop.nil_msg = NULL;
    if (!lir_verify(fa)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31l accepted nullable reverse! without nil_msg)\n");
      fails++;
    }
    irev->a = via;
    fa->vals[vpopi].repr = t_int;
    if (!lir_verify(fa)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31m accepted non-opt int pop dst)\n");
      fails++;
    }
    fa->vals[vpopi].repr = t_oint;
    fa->vals[vpops].repr = t_str;
    if (!lir_verify(fa)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31n accepted non-nullable str pop dst)\n");
      fails++;
    }
    fa->vals[vpops].repr = t_str_nil;
    ieq->b = vsa;
    if (!lir_verify(fa)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31o accepted mismatched array kinds in arr.eq)\n");
      fails++;
    }
    ieq->b = vian; ieq->u.bop.row = &r_eq_noprot;
    if (!lir_verify(fa)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31p accepted missing PROTECT_ARG0 in arr.eq)\n");
      fails++;
    }
    lir_func_free(fa);

    /* #31q-t: LIR_STR_APPEND mode 3 and LIR_RT_POLY_GET_SYM */
    LirFunc *fsp = lir_func_new(NULL, v68abi, 0);
    int bsp = lir_new_block(fsp);
    int vbuf = lir_new_val(fsp, t_str); fsp->vals[vbuf].non_null = 1;
    int vbx = lir_new_val(fsp, t_poly);
    int vsym = lir_new_val(fsp, t_sym); fsp->vals[vsym].non_null = 1;
    int vgot = lir_new_val(fsp, t_poly);
    int vri = lir_new_val(fsp, t_int);
    LirInst *cbuf = lir_emit(fsp, bsp, LIR_CONST_STR, vbuf, 0); cbuf->u.str.bytes = ""; cbuf->u.str.len = 0; cbuf->u.str.frozen = 0;
    lir_emit(fsp, bsp, LIR_CONST_NIL, vbx, 0);
    LirInst *csym = lir_emit(fsp, bsp, LIR_CONST_SYM, vsym, 0); csym->u.sym.id = 0; csym->u.sym.name = "k";
    LirInst *ipi = lir_emit(fsp, bsp, LIR_RT_CALL, vgot, 0); ipi->u.rt_op = LIR_RT_POLY_GET_SYM; ipi->a = vbx; ipi->b = vsym;
    LirInst *isa = lir_emit(fsp, bsp, LIR_STR_APPEND, -1, 0); isa->a = vbuf; isa->b = vgot; isa->u.str_append_allow_nil = 3;
    lir_emit(fsp, bsp, LIR_CONST_INT, vri, 0)->u.i = 0;
    fsp->blocks[bsp].term.kind = LIR_TERM_RET;
    fsp->blocks[bsp].term.ret_val = vri;
    if (lir_verify(fsp) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31q valid str_append mode 3 / pidx_sym rejected)\n");
      fails++;
    }
    isa->b = vri;
    if (!lir_verify(fsp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31r accepted non-boxed arg to str_append mode 3)\n");
      fails++;
    }
    isa->b = vgot; isa->u.str_append_allow_nil = 4;
    if (!lir_verify(fsp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31s accepted invalid str_append mode 4)\n");
      fails++;
    }
    isa->u.str_append_allow_nil = 3;
    fsp->vals[vsym].non_null = 0;
    if (!lir_verify(fsp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31t accepted nullable sym in LIR_RT_POLY_GET_SYM)\n");
      fails++;
    }
    lir_func_free(fsp);

    /* #31u: BP_ARR_REVERSE_BANG rejects ty_is_ptr_array */
    LirFunc *fp = lir_func_new(NULL, v68abi, 0);
    int bp = lir_new_block(fp);
    Repr t_pa = { .kind = RK_PTR, .ty = TY_INT_ARRAY_ARRAY, .as_ty = TY_INT_ARRAY_ARRAY };
    int vptra = lir_new_val(fp, t_pa); fp->vals[vptra].non_null = 1;
    int vpr = lir_new_val(fp, t_pa); fp->vals[vpr].non_null = 1;
    int vpi = lir_new_val(fp, t_int);
    lir_emit(fp, bp, LIR_ARRAY_ALLOC, vptra, 0)->u.alloc.ty = TY_INT_ARRAY_ARRAY;
    LirInst *iprev = lir_emit(fp, bp, LIR_CALL_OP, vpr, 0);
    iprev->a = vptra; iprev->u.bop.row = &r_rev; iprev->u.bop.nil_msg = "reverse!";
    lir_emit(fp, bp, LIR_CONST_INT, vpi, 0)->u.i = 0;
    fp->blocks[bp].term.kind = LIR_TERM_RET;
    fp->blocks[bp].term.ret_val = vpi;
    if (!lir_verify(fp)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#31u accepted PtrArray in arr.reverse!)\n");
      fails++;
    }
    lir_func_free(fp);

    /* #32: LIR_POLY_CASE_INT verifier checks (valid + miss collision + non-boxed) */
    LirFunc *fpc = lir_func_new(NULL, v68abi, 0);
    int bpc = lir_new_block(fpc);
    int vpbx = lir_new_val(fpc, t_poly);
    int vpk = lir_new_val(fpc, t_int);
    lir_emit(fpc, bpc, LIR_CONST_NIL, vpbx, 0);
    LirInst *ipc = lir_emit(fpc, bpc, LIR_POLY_CASE_INT, vpk, 0);
    ipc->a = vpbx;
    ipc->u.poly_case.nkeys = 2;
    ipc->u.poly_case.keys = sp_xmalloc(sizeof(long long) * 2);
    ipc->u.poly_case.keys[0] = 0;
    ipc->u.poly_case.keys[1] = 2;
    ipc->u.poly_case.miss = 1;
    fpc->blocks[bpc].term.kind = LIR_TERM_RET;
    fpc->blocks[bpc].term.ret_val = vpk;
    if (lir_verify(fpc) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#32a valid poly_case_int rejected: %s)\n", lir_verify(fpc));
      fails++;
    }
    ipc->u.poly_case.miss = 2;
    if (!lir_verify(fpc)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#32b accepted poly_case_int miss colliding with key)\n");
      fails++;
    }
    ipc->u.poly_case.miss = 1;
    ipc->a = vpk;
    if (!lir_verify(fpc)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#32c accepted non-boxed poly_case_int operand)\n");
      fails++;
    }
    lir_func_free(fpc);

    /* #33: Bool &/|/^ binops and BP_RANGE_COVER_POLY verifier checks */
    LirFunc *fbr = lir_func_new(NULL, v68abi, 0);
    int bbr = lir_new_block(fbr);
    Repr t_rng = { .kind = RK_STRUCT, .ty = TY_RANGE, .as_ty = TY_RANGE };
    int vb1 = lir_new_val(fbr, t_bool);
    int vb2 = lir_new_val(fbr, t_bool);
    int vband = lir_new_val(fbr, t_bool);
    int vbi1 = lir_new_val(fbr, t_int);
    int vbi2 = lir_new_val(fbr, t_int);
    int vbrng = lir_new_val(fbr, t_rng);
    int vbbx = lir_new_val(fbr, t_poly);
    int vbcov = lir_new_val(fbr, t_bool);
    int vbret = lir_new_val(fbr, t_int);
    lir_emit(fbr, bbr, LIR_CONST_BOOL, vb1, 0)->u.i = 1;
    lir_emit(fbr, bbr, LIR_CONST_BOOL, vb2, 0)->u.i = 0;
    LirInst *ibb = lir_emit(fbr, bbr, LIR_BINOP, vband, 0);
    ibb->u.binop = LBIN_BAND; ibb->a = vb1; ibb->b = vb2;
    lir_emit(fbr, bbr, LIR_CONST_INT, vbi1, 0)->u.i = 0;
    lir_emit(fbr, bbr, LIR_CONST_INT, vbi2, 0)->u.i = 10;
    LirInst *irn2 = lir_emit(fbr, bbr, LIR_RANGE_NEW, vbrng, 0);
    irn2->a = vbi1; irn2->b = vbi2; irn2->u.i = 0;
    lir_emit(fbr, bbr, LIR_CONST_NIL, vbbx, 0);
    BuiltinOp r_rcov = { TY_RANGE, "===", 1, 1, BF_ANY, TY_BOOL, BOPE_NONE, NULL, BOP_K(TY_POLY), 0, 0, .prim = BP_RANGE_COVER_POLY, .eff_flags = BOP_EFF_PROTECT_ARG0 };
    LirInst *irc = lir_emit(fbr, bbr, LIR_CALL_OP, vbcov, 0);
    irc->u.bop.row = &r_rcov; irc->a = vbrng; irc->b = vbbx;
    lir_emit(fbr, bbr, LIR_CONST_INT, vbret, 0)->u.i = 0;
    fbr->blocks[bbr].term.kind = LIR_TERM_RET;
    fbr->blocks[bbr].term.ret_val = vbret;
    if (lir_verify(fbr) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#33a valid bool bitop + range.cover_poly rejected: %s)\n", lir_verify(fbr));
      fails++;
    }
    ibb->u.binop = LBIN_SHL;
    if (!lir_verify(fbr)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#33b accepted bool << bool)\n");
      fails++;
    }
    ibb->u.binop = LBIN_BAND;
    irc->b = vbi1;
    if (!lir_verify(fbr)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#33c accepted non-boxed arg in BP_RANGE_COVER_POLY)\n");
      fails++;
    }
    lir_func_free(fbr);

    /* #34: LIR_UNBOX(arg_int_chk), LIR_ARRAY_SET(RK_BOXED idx), BP_POLY_TILDE */
    LirFunc *fv12 = lir_func_new(NULL, v68abi, 0);
    int bb12 = lir_new_block(fv12);
    Repr t_ia12 = { .kind = RK_PTR, .ty = TY_INT_ARRAY, .as_ty = TY_INT_ARRAY };
    int v12_bx = lir_new_val(fv12, t_poly);
    int v12_i  = lir_new_val(fv12, t_int);
    int v12_a  = lir_new_val(fv12, t_ia12);
    fv12->vals[v12_a].non_null = 1;
    int v12_t  = lir_new_val(fv12, t_poly);
    lir_emit(fv12, bb12, LIR_CONST_NIL, v12_bx, 0);
    LirInst *iu12 = lir_emit(fv12, bb12, LIR_UNBOX, v12_i, 0);
    iu12->a = v12_bx; iu12->u.unbox.ty = TY_INT; iu12->u.unbox.arg_int_chk = 1;
    LirInst *ia12 = lir_emit(fv12, bb12, LIR_ARRAY_ALLOC, v12_a, 0);
    ia12->u.alloc.ty = TY_INT_ARRAY; ia12->u.alloc.cap = 0;
    LirInst *is12 = lir_emit(fv12, bb12, LIR_ARRAY_SET, -1, 0);
    is12->a = v12_a; is12->b = v12_bx; is12->c_op = v12_i;
    BuiltinOp r_ptil = { TY_POLY, "~", 0, 0, BF_ANY, TY_UNKNOWN, BOPE_NONE, NULL, 0, 0, 0, .prim = BP_POLY_TILDE, .eff_flags = BOP_EFF_PROTECT_RECV };
    LirInst *it12 = lir_emit(fv12, bb12, LIR_CALL_OP, v12_t, 0);
    it12->u.bop.row = &r_ptil; it12->a = v12_bx;
    fv12->blocks[bb12].term.kind = LIR_TERM_RET;
    fv12->blocks[bb12].term.ret_val = v12_i;
    if (lir_verify(fv12) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#34a valid v6.12 ops rejected: %s)\n", lir_verify(fv12));
      fails++;
    }
    LirEffects ef12 = lir_inst_effects(fv12, iu12);
    if (!ef12.may_gc || !ef12.may_raise || !(ef12.protect_mask & LIR_PROT_A)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#34b arg_int_chk unbox effects incomplete)\n");
      fails++;
    }
    iu12->u.unbox.arg_int_chk = 2;
    if (!lir_verify(fv12)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#34c accepted arg_int_chk=2)\n");
      fails++;
    }
    iu12->u.unbox.arg_int_chk = 1;
    r_ptil.eff_flags = BOP_EFF_NO_GC;
    if (!lir_verify(fv12)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#34d accepted BP_POLY_TILDE with NO_GC)\n");
      fails++;
    }
    r_ptil.eff_flags = BOP_EFF_PROTECT_RECV;
    it12->dst = v12_i;
    if (!lir_verify(fv12)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#34e accepted non-boxed dst in BP_POLY_TILDE)\n");
      fails++;
    }
    lir_func_free(fv12);

    /* #35: LIR_ARRAY_WIDEN, BP_ARR_MIN/MAX, BP_ARR_INCLUDE, BP_RANGE_INCLUDE */
    LirFunc *fv13 = lir_func_new(NULL, v68abi, 0);
    int bb13 = lir_new_block(fv13);
    Repr t_ia13 = { .kind = RK_PTR, .ty = TY_INT_ARRAY, .as_ty = TY_INT_ARRAY };
    Repr t_pa13 = { .kind = RK_PTR, .ty = TY_POLY_ARRAY, .as_ty = TY_POLY_ARRAY };
    Repr t_oi13 = { .kind = RK_OPT, .ty = TY_INT, .as_ty = TY_INT, .may_nil = 1 };
    Repr t_rn13 = { .kind = RK_STRUCT, .ty = TY_RANGE, .as_ty = TY_RANGE };
    int v13_ia = lir_new_val(fv13, t_ia13); fv13->vals[v13_ia].non_null = 1;
    int v13_pa = lir_new_val(fv13, t_pa13); fv13->vals[v13_pa].non_null = 1;
    int v13_mi = lir_new_val(fv13, t_oi13);
    int v13_i  = lir_new_val(fv13, t_int);
    int v13_b1 = lir_new_val(fv13, t_bool);
    int v13_rn = lir_new_val(fv13, t_rn13);
    int v13_b2 = lir_new_val(fv13, t_bool);
    LirInst *ia13 = lir_emit(fv13, bb13, LIR_ARRAY_ALLOC, v13_ia, 0);
    ia13->u.alloc.ty = TY_INT_ARRAY; ia13->u.alloc.cap = 0;
    LirInst *iw13 = lir_emit(fv13, bb13, LIR_ARRAY_WIDEN, v13_pa, 0);
    iw13->a = v13_ia;
    BuiltinOp r_amin = { BOP_ANY_ARRAY, "min", 0, 127, BF_ANY, BOPR_ELEM, BOPE_NONE, NULL, 0, 0, BOPF_MAY_NIL, .prim = BP_ARR_MIN, .eff_flags = BOP_EFF_PROTECT_RECV };
    LirInst *im13 = lir_emit(fv13, bb13, LIR_CALL_OP, v13_mi, 0);
    im13->u.bop.row = &r_amin; im13->u.bop.nil_msg = "min"; im13->u.bop.lit = 1; im13->a = v13_ia;
    lir_emit(fv13, bb13, LIR_CONST_INT, v13_i, 0)->u.i = 1;
    BuiltinOp r_ainc = { BOP_ANY_ARRAY, "include?", 0, 127, BF_ANY, TY_BOOL, BOPE_NONE, NULL, 0, 0, 0, .prim = BP_ARR_INCLUDE, .eff_flags = BOP_EFF_PROTECT_RECV | BOP_EFF_PROTECT_ARG0 };
    LirInst *ii13 = lir_emit(fv13, bb13, LIR_CALL_OP, v13_b1, 0);
    ii13->u.bop.row = &r_ainc; ii13->u.bop.nil_msg = "include?"; ii13->a = v13_ia; ii13->b = v13_i;
    LirInst *irn13 = lir_emit(fv13, bb13, LIR_RANGE_NEW, v13_rn, 0);
    irn13->a = v13_i; irn13->b = v13_i; irn13->u.i = 0;
    BuiltinOp r_rinc = { TY_RANGE, "include?", 1, 1, BF_ANY, TY_BOOL, BOPE_NONE, NULL, 0, 0, 0, .prim = BP_RANGE_INCLUDE, .eff_flags = BOP_EFF_PROTECT_ARG0 };
    LirInst *iri13 = lir_emit(fv13, bb13, LIR_CALL_OP, v13_b2, 0);
    iri13->u.bop.row = &r_rinc; iri13->a = v13_rn; iri13->b = v13_i;
    fv13->blocks[bb13].term.kind = LIR_TERM_RET;
    fv13->blocks[bb13].term.ret_val = v13_i;
    if (lir_verify(fv13) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#35a valid v6.13 ops rejected: %s)\n", lir_verify(fv13));
      fails++;
    }
    LirEffects efw = lir_inst_effects(fv13, iw13);
    if (!efw.may_gc || efw.may_raise || !(efw.protect_mask & LIR_PROT_A)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#35b array_widen effects wrong)\n");
      fails++;
    }
    fv13->vals[v13_ia].non_null = 0;
    if (!lir_verify(fv13)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#35c array_widen fabricated non_null)\n");
      fails++;
    }
    fv13->vals[v13_ia].non_null = 1;
    im13->u.bop.lit = 2;
    if (!lir_verify(fv13)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#35d arr.min accepted lit=2)\n");
      fails++;
    }
    im13->u.bop.lit = 1;
    ii13->b = v13_rn;
    if (!lir_verify(fv13)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#35e arr.include? accepted Range arg)\n");
      fails++;
    }
    ii13->b = v13_i;
    iri13->b = v13_pa;
    if (!lir_verify(fv13)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#35f range.include? accepted PolyArray ptr arg)\n");
      fails++;
    }
    lir_func_free(fv13);

    /* #36: LIR_RT_CALL (poly_index_poly, poly_aset_int/poly, poly_set_poly), LIR_POLY_SLICE2, LIR_PTR_EQ(RK_BOXED), LIR_UNBOX(slot_ck) */
    LirFunc *fv14 = lir_func_new(NULL, v68abi, 0);
    int bb14 = lir_new_block(fv14);
    int v14_r  = lir_new_val(fv14, t_poly);
    int v14_k  = lir_new_val(fv14, t_poly);
    int v14_i  = lir_new_val(fv14, t_int);
    int v14_g  = lir_new_val(fv14, t_poly);
    int v14_s1 = lir_new_val(fv14, t_poly);
    int v14_s3 = lir_new_val(fv14, t_poly);
    int v14_eq = lir_new_val(fv14, t_bool);
    int v14_uc = lir_new_val(fv14, t_oint);
    lir_emit(fv14, bb14, LIR_CONST_NIL, v14_r, 0);
    lir_emit(fv14, bb14, LIR_CONST_NIL, v14_k, 0);
    lir_emit(fv14, bb14, LIR_CONST_INT, v14_i, 0)->u.i = 0;
    LirInst *ig14 = lir_emit(fv14, bb14, LIR_RT_CALL, v14_g, 0);
    ig14->u.rt_op = LIR_RT_POLY_IDX_POLY; ig14->a = v14_r; ig14->b = v14_k;
    int v14_s2p = lir_new_val(fv14, t_poly);
    LirInst *ig14s = lir_emit(fv14, bb14, LIR_POLY_SLICE2, v14_s2p, 0);
    ig14s->a = v14_r; ig14s->b = v14_k; ig14s->c_op = v14_g; ig14s->u.i = 1;
    LirInst *is14a = lir_emit(fv14, bb14, LIR_RT_CALL, v14_s1, 0);
    is14a->u.rt_op = LIR_RT_POLY_ASET_INT; is14a->a = v14_r; is14a->b = v14_i; is14a->c_op = v14_k;
    LirInst *is14b = lir_emit(fv14, bb14, LIR_RT_CALL, -1, 0);
    is14b->u.rt_op = LIR_RT_POLY_SET_POLY; is14b->a = v14_r; is14b->b = v14_k; is14b->c_op = v14_g;
    LirInst *is14c = lir_emit(fv14, bb14, LIR_RT_CALL, v14_s3, 0);
    is14c->u.rt_op = LIR_RT_POLY_ASET_POLY; is14c->a = v14_r; is14c->b = v14_k; is14c->c_op = v14_g;
    LirInst *ie14 = lir_emit(fv14, bb14, LIR_PTR_EQ, v14_eq, 0);
    ie14->a = v14_r; ie14->b = v14_s1; ie14->u.i = 0;
    LirInst *iu14 = lir_emit(fv14, bb14, LIR_UNBOX, v14_uc, 0);
    iu14->a = v14_g; iu14->u.unbox.ty = TY_INT; iu14->u.unbox.slot_ck = 1; iu14->u.unbox.slot_name = "@x";
    fv14->blocks[bb14].term.kind = LIR_TERM_RET;
    fv14->blocks[bb14].term.ret_val = v14_i;
    if (lir_verify(fv14) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#36a valid v6.15 ops rejected: %s)\n", lir_verify(fv14));
      fails++;
    }
    LirEffects efp = lir_inst_effects(fv14, is14c);
    if (!efp.may_gc || !efp.may_raise ||
        (efp.protect_mask & (LIR_PROT_A | LIR_PROT_B | LIR_PROT_C)) != (LIR_PROT_A | LIR_PROT_B | LIR_PROT_C)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#36b poly_aset_poly effects wrong)\n");
      fails++;
    }
    LirEffects efeq = lir_inst_effects(fv14, ie14);
    if (!efeq.may_gc || (efeq.protect_mask & (LIR_PROT_A | LIR_PROT_B)) != (LIR_PROT_A | LIR_PROT_B)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#36b2 ptr_eq boxed effects wrong)\n");
      fails++;
    }
    is14a->b = v14_k;
    if (!lir_verify(fv14)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#36c poly_aset_int accepted boxed key)\n");
      fails++;
    }
    is14a->b = v14_i;
    is14a->dst = -1;
    if (!lir_verify(fv14)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#36c2 non-void rt_call accepted missing dst)\n");
      fails++;
    }
    is14a->dst = v14_s1;
    is14b->u.rt_op = LIR_RT_PUTS_POLY; is14b->dst = v14_s3;
    if (!lir_verify(fv14)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#36c3 void rt_call accepted dst)\n");
      fails++;
    }
    is14b->u.rt_op = LIR_RT_POLY_SET_POLY; is14b->dst = -1;
    iu14->u.unbox.slot_name = NULL;
    if (!lir_verify(fv14)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#36d slot_ck unbox accepted NULL slot_name)\n");
      fails++;
    }
    iu14->u.unbox.slot_name = "@x";
    ie14->b = v14_i;
    if (!lir_verify(fv14)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#36e ptr_eq accepted boxed + int mismatch)\n");
      fails++;
    }
    ie14->b = v14_s1;
    ie14->store_skip_frozen = 1;
    if (!lir_verify(fv14)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#36f store_skip_frozen accepted on non-store)\n");
      fails++;
    }
    ie14->store_skip_frozen = 0;
    ig14s->c_op = v14_i;
    if (!lir_verify(fv14)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#36g slice2_poly accepted scalar int arg)\n");
      fails++;
    }
    ig14s->c_op = v14_g;
    ig14s->u.i = 2;
    if (!lir_verify(fv14)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#36h slice2 accepted invalid mode 2)\n");
      fails++;
    }
    lir_func_free(fv14);
  }
  return fails;
}

static int lir_self_test_part4(void) {
  int fails = 0;
  /* 37. v6.17 LIR_PROC_CALL and has_blk_param LIR_CALL_DIRECT verifier + effects. */
  {
    Repr r_int  = { .ty = TY_INT,   .as_ty = TY_INT,   .kind = RK_SCALAR };
    Repr r_box  = { .ty = TY_POLY,  .as_ty = TY_POLY,  .kind = RK_BOXED, .may_nil = 1 };
    Repr r_proc = { .ty = TY_PROC,  .as_ty = TY_PROC,  .kind = RK_PTR,   .may_nil = 1 };
    Repr r_rng  = { .ty = TY_RANGE, .as_ty = TY_RANGE, .kind = RK_STRUCT };
    ScopeAbi abi;
    memset(&abi, 0, sizeof abi);
    abi.ret = r_box;
    abi.has_blk_param = 1;
    LirFunc *f = lir_func_new(NULL, abi, 1);
    int b0 = lir_new_block(f);
    int vp = lir_new_val(f, r_proc);
    lir_emit(f, b0, LIR_CONST_NIL, vp, 0);
    int vi = lir_new_val(f, r_int);
    lir_emit(f, b0, LIR_CONST_INT, vi, 0)->u.i = 7;
    int vr = lir_new_val(f, r_rng);
    LirInst *ir = lir_emit(f, b0, LIR_RANGE_NEW, vr, 0);
    ir->a = vi; ir->b = vi; ir->u.i = 0;
    int vy = lir_new_val(f, r_box);
    LirInst *iy = lir_emit(f, b0, LIR_PROC_CALL, vy, 0);
    iy->a = vp;
    iy->u.proc_call.is_yield = 1;
    iy->u.proc_call.nil_msg = NULL;
    int yargs[2] = { vi, vp };
    lir_inst_set_args(iy, yargs, 2);

    LirInst *ic = lir_emit(f, b0, LIR_PROC_CALL, -1, 0);
    ic->a = vp;
    ic->u.proc_call.is_yield = 0;
    ic->u.proc_call.nil_msg = "call";

    LirCalleeDesc cd;
    memset(&cd, 0, sizeof cd);
    cd.mi = 1;
    cd.self_cls_id = -1;
    cd.c_name = "sp_blk_helper";
    cd.abi.ret_void = 1;
    cd.abi.has_blk_param = 1;
    cd.nparams = 2;
    Repr cprs[2] = { r_int, r_proc };
    cd.param_reprs = cprs;
    int cid = lir_add_callee(f, &cd);
    LirInst *id_call = lir_emit(f, b0, LIR_CALL_DIRECT, -1, 0);
    id_call->u.call.callee_id = cid;
    id_call->u.call.name = "blk_helper";
    int cargs[2] = { vi, vp };
    lir_inst_set_args(id_call, cargs, 2);

    f->blocks[b0].term.kind = LIR_TERM_RET;
    f->blocks[b0].term.ret_val = vy;
    if (lir_verify(f) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#37a valid proc_call/blk_param rejected: %s)\n", lir_verify(f));
      fails++;
    }
    LirEffects ef = lir_inst_effects(f, iy);
    if (!ef.may_gc || !ef.may_raise ||
        (ef.protect_mask & (LIR_PROT_A | LIR_PROT_ARGS)) != (LIR_PROT_A | LIR_PROT_ARGS)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#37b proc_call effects wrong)\n");
      fails++;
    }
    /* Negative 1: non-TY_PROC receiver */
    iy->a = vi;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#37c proc_call accepted int receiver)\n");
      fails++;
    }
    iy->a = vp;
    /* Negative 2: RK_STRUCT arg */
    iy->args[0] = vr;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#37d proc_call accepted struct arg)\n");
      fails++;
    }
    iy->args[0] = vi;
    /* Negative 3: non-RK_BOXED dst */
    iy->dst = vi;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#37e proc_call accepted scalar dst)\n");
      fails++;
    }
    iy->dst = vy;
    /* Negative 4: non-yield with NULL nil_msg */
    ic->u.proc_call.nil_msg = NULL;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#37f non-yield proc_call accepted NULL nil_msg)\n");
      fails++;
    }
    ic->u.proc_call.nil_msg = "call";
    /* Negative 5: yield with non-NULL nil_msg */
    iy->u.proc_call.nil_msg = "yield";
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#37g yield proc_call accepted nil_msg)\n");
      fails++;
    }
    iy->u.proc_call.nil_msg = NULL;
    /* Negative 6: has_blk_param callee with non-TY_PROC trailing param */
    f->callees[cid].param_reprs[1] = r_int;
    id_call->args[1] = vi;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#37h has_blk_param callee accepted int trailing param)\n");
      fails++;
    }
    lir_func_free(f);
  }
  /* #38: LIR_RT_EXC_RESULT contract (non-GC, non-raising, boxed -> boxed). */
  {
    Repr r_int  = { .ty = TY_INT,  .as_ty = TY_INT,  .kind = RK_SCALAR };
    Repr r_poly = { .ty = TY_POLY, .as_ty = TY_POLY, .kind = RK_BOXED, .may_nil = 1 };
    ScopeAbi abi;
    memset(&abi, 0, sizeof abi);
    abi.ret = r_poly;
    LirFunc *f = lir_func_new(NULL, abi, 0);
    int b0 = lir_new_block(f);
    int vp = lir_new_val(f, r_poly);
    int vi = lir_new_val(f, r_int);
    int vr = lir_new_val(f, r_poly);
    lir_emit(f, b0, LIR_CONST_NIL, vp, 0);
    LirInst *ci = lir_emit(f, b0, LIR_CONST_INT, vi, 0);
    ci->u.i = 7;
    LirInst *er = lir_emit(f, b0, LIR_RT_CALL, vr, 0);
    er->u.rt_op = LIR_RT_EXC_RESULT;
    er->a = vp;
    f->blocks[b0].term.kind = LIR_TERM_RET;
    f->blocks[b0].term.ret_val = vr;
    if (lir_verify(f) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#38a valid LIR_RT_EXC_RESULT rejected: %s)\n", lir_verify(f));
      fails++;
    }
    LirEffects ef = lir_inst_effects(f, er);
    if (ef.may_gc || ef.may_raise || ef.protect_mask != 0) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#38b LIR_RT_EXC_RESULT effects wrong)\n");
      fails++;
    }
    er->a = vi;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#38c LIR_RT_EXC_RESULT accepted scalar int arg)\n");
      fails++;
    }
    er->a = vp;
    er->dst = vi;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#38d LIR_RT_EXC_RESULT accepted scalar int dst)\n");
      fails++;
    }
    er->dst = vr;
    /* Also verify LIR_ARRAY_SET accepting RK_BOXED element for TY_INT_ARRAY
       (and rejecting RK_BOXED element for TY_FLOAT_ARRAY). */
    Repr r_ia = { .ty = TY_INT_ARRAY, .as_ty = TY_INT_ARRAY, .kind = RK_PTR };
    Repr r_fa = { .ty = TY_FLOAT_ARRAY, .as_ty = TY_FLOAT_ARRAY, .kind = RK_PTR };
    int via = lir_new_val(f, r_ia);
    LirInst *aia = lir_emit(f, b0, LIR_ARRAY_ALLOC, via, 0);
    aia->u.alloc.ty = TY_INT_ARRAY; aia->u.alloc.cap = 0;
    int vfa = lir_new_val(f, r_fa);
    LirInst *afa = lir_emit(f, b0, LIR_ARRAY_ALLOC, vfa, 0);
    afa->u.alloc.ty = TY_FLOAT_ARRAY; afa->u.alloc.cap = 0;
    LirInst *as = lir_emit(f, b0, LIR_ARRAY_SET, -1, 0);
    as->a = via; as->b = vi; as->c_op = vp;
    if (lir_verify(f) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#38e valid IntArray boxed elem LIR_ARRAY_SET rejected: %s)\n", lir_verify(f));
      fails++;
    }
    LirEffects aef = lir_inst_effects(f, as);
    if (!aef.may_gc || !aef.may_raise || aef.protect_mask != (LIR_PROT_A | LIR_PROT_B | LIR_PROT_C)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#38f LIR_ARRAY_SET effects wrong)\n");
      fails++;
    }
    as->a = vfa;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#38g FloatArray LIR_ARRAY_SET accepted boxed elem)\n");
      fails++;
    }
    lir_func_free(f);
  }
  /* #39: v6.20 LIR_RT_IS_CLASS_VAL, LIR_RT_CLASS_VAL_ID, LIR_RT_BUILTIN_HASH_AREF1 contracts. */
  {
    Repr r_int  = { .ty = TY_INT,  .as_ty = TY_INT,  .kind = RK_SCALAR };
    Repr r_bool = { .ty = TY_BOOL, .as_ty = TY_BOOL, .kind = RK_SCALAR };
    Repr r_poly = { .ty = TY_POLY, .as_ty = TY_POLY, .kind = RK_BOXED, .may_nil = 1 };
    ScopeAbi abi;
    memset(&abi, 0, sizeof abi);
    abi.ret = r_poly;
    LirFunc *f = lir_func_new(NULL, abi, 0);
    int b0 = lir_new_block(f);
    int vp = lir_new_val(f, r_poly);
    int vi = lir_new_val(f, r_int);
    int vb = lir_new_val(f, r_bool);
    int vc = lir_new_val(f, r_int);
    int vh = lir_new_val(f, r_poly);
    lir_emit(f, b0, LIR_CONST_NIL, vp, 0);
    lir_emit(f, b0, LIR_CONST_INT, vi, 0)->u.i = 1;
    LirInst *ic = lir_emit(f, b0, LIR_RT_CALL, vb, 0);
    ic->u.rt_op = LIR_RT_IS_CLASS_VAL; ic->a = vp;
    LirInst *id_i = lir_emit(f, b0, LIR_RT_CALL, vc, 0);
    id_i->u.rt_op = LIR_RT_CLASS_VAL_ID; id_i->a = vp;
    LirInst *ih = lir_emit(f, b0, LIR_RT_CALL, vh, 0);
    ih->u.rt_op = LIR_RT_BUILTIN_HASH_AREF1; ih->a = vp;
    f->blocks[b0].term.kind = LIR_TERM_RET;
    f->blocks[b0].term.ret_val = vh;
    if (lir_verify(f) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#39a valid v6.20 RT_CALLs rejected: %s)\n", lir_verify(f));
      fails++;
    }
    LirEffects efc = lir_inst_effects(f, ic);
    LirEffects efi = lir_inst_effects(f, id_i);
    LirEffects efh = lir_inst_effects(f, ih);
    if (efc.may_gc || efc.may_raise || efc.protect_mask != 0 ||
        !efi.may_gc || efi.may_raise || efi.protect_mask != LIR_PROT_A ||
        !efh.may_gc || !efh.may_raise || efh.protect_mask != LIR_PROT_A) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#39b v6.20 RT_CALL effects wrong)\n");
      fails++;
    }
    /* Negative 1: LIR_RT_IS_CLASS_VAL with scalar int dst */
    ic->dst = vi;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#39c IS_CLASS_VAL accepted int dst)\n");
      fails++;
    }
    ic->dst = vb;
    /* Negative 2: LIR_RT_CLASS_VAL_ID with scalar int arg */
    id_i->a = vi;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#39d CLASS_VAL_ID accepted int arg)\n");
      fails++;
    }
    id_i->a = vp;
    /* Negative 3: LIR_RT_BUILTIN_HASH_AREF1 with scalar int arg */
    ih->a = vi;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#39e BUILTIN_HASH_AREF1 accepted int arg)\n");
      fails++;
    }
    lir_func_free(f);
  }

  /* #40: v6.21 LIR_TERM_RAISE_NOMETHOD(is_private) and BP_POLY_ABS */
  {
    Repr t_int  = { .ty = TY_INT,  .as_ty = TY_INT,  .kind = RK_SCALAR };
    Repr t_poly = { .ty = TY_POLY, .as_ty = TY_POLY, .kind = RK_BOXED, .may_nil = 1 };
    ScopeAbi abi = {0};
    abi.ret = t_poly;
    LirFunc *f = lir_func_new(NULL, abi, 0);
    int b0 = lir_new_block(f);
    int vp = lir_new_val(f, t_poly);
    int va = lir_new_val(f, t_poly);
    int vi = lir_new_val(f, t_int);
    lir_emit(f, b0, LIR_CONST_NIL, vp, 0);
    lir_emit(f, b0, LIR_CONST_INT, vi, 0)->u.i = 1;
    BuiltinOp r_pabs = { TY_POLY, "abs", 0, 0, BF_ANY, TY_UNKNOWN, BOPE_NONE, NULL, 0, 0, 0, .prim = BP_POLY_ABS, .eff_flags = BOP_EFF_PROTECT_RECV };
    LirInst *ia = lir_emit(f, b0, LIR_CALL_OP, va, 0);
    ia->u.bop.row = &r_pabs; ia->a = vp;
    f->blocks[b0].term.kind = LIR_TERM_RAISE_NOMETHOD;
    f->blocks[b0].term.ret_val = va;
    f->blocks[b0].term.exc_cls = "read_byte";
    f->blocks[b0].term.is_private = 1;
    if (lir_verify(f) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#40a valid v6.21 priv nomethod + BP_POLY_ABS rejected: %s)\n", lir_verify(f));
      fails++;
    }
    /* Negative 1: BP_POLY_ABS with NO_GC */
    r_pabs.eff_flags = BOP_EFF_NO_GC;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#40b BP_POLY_ABS accepted NO_GC)\n");
      fails++;
    }
    r_pabs.eff_flags = BOP_EFF_PROTECT_RECV;
    /* Negative 2: BP_POLY_ABS with non-boxed dst */
    ia->dst = vi;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#40c BP_POLY_ABS accepted int dst)\n");
      fails++;
    }
    ia->dst = va;
    /* Negative 3: is_private on LIR_TERM_RET */
    f->blocks[b0].term.kind = LIR_TERM_RET;
    f->blocks[b0].term.exc_cls = NULL;
    if (!lir_verify(f)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#40d is_private accepted on LIR_TERM_RET)\n");
      fails++;
    }
    lir_func_free(f);
  }

  /* #41: A4 verified array-cache & default-conservative LirEffects.mutates_array
     (pop / shift / reverse! / slot writes must reject array-header caching even
     if hypothetically marked BOP_EFF_NO_GC). */
  {
    Repr t_int = { .ty = TY_INT, .as_ty = TY_INT, .kind = RK_SCALAR };
    Repr t_arr = { .ty = TY_INT_ARRAY, .as_ty = TY_INT_ARRAY, .kind = RK_PTR, .may_nil = 1 };
    ScopeAbi abi = {0};
    abi.ret = t_int;
    LirFunc *f = lir_func_new(NULL, abi, 1);
    lir_set_local_cname(f, 0, "lv_a");
    LirSlotDesc sd; memset(&sd, 0, sizeof sd);
    sd.kind = HK_LOCAL; sd.cid = -1; sd.idx = 0;
    sd.ty = TY_INT_ARRAY; sd.repr = t_arr; sd.c_name = "lv_a";
    int sid = lir_add_slot(f, &sd);
    int b0 = lir_new_block(f);
    int b1 = lir_new_block(f);
    int va = lir_new_val(f, t_arr);
    int vi = lir_new_val(f, t_int);
    int ve = lir_new_val(f, t_int);
    lir_emit(f, b0, LIR_LOOP_POLL, -1, 0)->u.poll_flags = LIR_POLL_SIGNALS;
    lir_emit(f, b0, LIR_LOAD_SLOT, va, 0)->u.slot_id = sid;
    lir_emit(f, b0, LIR_CONST_INT, vi, 0)->u.i = 0;
    LirInst *ag = lir_emit(f, b0, LIR_ARRAY_GET, ve, 0);
    ag->a = va; ag->b = vi;
    f->blocks[b0].term.kind = LIR_TERM_JMP;
    f->blocks[b0].term.edge.target = b1;
    f->blocks[b1].term.kind = LIR_TERM_RET;
    f->blocks[b1].term.ret_val = ve;
    if (lir_verify(f) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#41a valid read-only array loop rejected: %s)\n", lir_verify(f));
      fails++;
    }
    lir_compute_gc_roots(f);
    LirFramePlan pl;
    lir_plan_frame(f, &pl);
    if (pl.nhc != 1 || pl.hc_slot[0] != sid || lir_verify_frame_plan(f, &pl) != NULL) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#41b array cache plan failed: nhc=%d err=%s)\n",
              pl.nhc, lir_verify_frame_plan(f, &pl));
      fails++;
    }
    /* Negative 1: BP_ARR_POP / BP_ARR_SHIFT / BP_ARR_REVERSE_BANG even with BOP_EFF_NO_GC
       must report mutates_array = 1 and reject forged pl.nhc = 1. */
    BopPrim mut_prims[3] = { BP_ARR_POP, BP_ARR_SHIFT, BP_ARR_REVERSE_BANG };
    for (int mp = 0; mp < 3; mp++) {
      BuiltinOp r_mut = { TY_INT_ARRAY, "pop", 0, 0, BF_ANY, TY_INT, BOPE_NONE, NULL, 0, 0, 0,
                          .prim = mut_prims[mp], .eff_flags = BOP_EFF_NO_GC };
      LirInst mut_in; memset(&mut_in, 0, sizeof mut_in);
      mut_in.op = LIR_CALL_OP; mut_in.dst = ve; mut_in.a = va; mut_in.b = -1; mut_in.c_op = -1;
      mut_in.u.bop.row = &r_mut;
      if (!lir_inst_effects(f, &mut_in).mutates_array) {
        fprintf(stderr, "lir-verify-self-test: FAIL (#41c mutating array prim %d had mutates_array=0)\n", (int)mut_prims[mp]);
        fails++;
      }
    }
    /* Negative 2: inserting BP_ARR_POP (marked NO_GC) invalidates forged nhc=1. */
    BuiltinOp r_pop = { TY_INT_ARRAY, "pop", 0, 0, BF_ANY, TY_INT, BOPE_NONE, NULL, 0, 0, 0,
                        .prim = BP_ARR_POP, .eff_flags = BOP_EFF_NO_GC };
    int vp = lir_new_val(f, t_int);
    LirInst *ipop = lir_emit(f, b1, LIR_CALL_OP, vp, 0);
    ipop->a = va; ipop->u.bop.row = &r_pop;
    LirFramePlan pl2;
    lir_plan_frame(f, &pl2);
    if (pl2.nhc != 0) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#41d planner enabled array cache with BP_ARR_POP)\n");
      fails++;
    }
    pl2.nhc = 1; pl2.hc_slot[0] = sid; pl2.hc_ty[0] = TY_INT_ARRAY;
    if (!lir_verify_frame_plan(f, &pl2)) {
      fprintf(stderr, "lir-verify-self-test: FAIL (#41e verifier accepted forged array cache with BP_ARR_POP)\n");
      fails++;
    }
    lir_frame_plan_free(&pl2);
    lir_frame_plan_free(&pl);
    lir_func_free(f);
  }
  return fails;
}

int lir_verify_self_test(void) {
  return lir_self_test_part1() + lir_self_test_part2() + lir_self_test_part3() + lir_self_test_part4();
}
