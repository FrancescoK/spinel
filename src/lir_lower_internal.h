/* lir_lower_internal.h -- Private shared state and helpers between
   lir_lower.c (slots, coercions, expressions, statements, entry drivers) and
   lir_lower_call.c (direct/switch calls, iterators, Array.new, super, BuiltinOp). */
#ifndef SPINEL_LIR_LOWER_INTERNAL_H
#define SPINEL_LIR_LOWER_INTERNAL_H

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
  int next_want_val;  /* 0: discard, 1: coerce to next_r (map/sum), 2: truthy -> bool (filter/pred) */
  unsigned char next_strict_int; /* 1 for IP_ARRAY_SUM: forbid RK_BOXED sp_poly_to_i coercion */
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
  int override_self_val;
  int in_default_expr;
  int class_body_id;  /* -1 at top-level/methods; >= 0 inside a pure class/module body */
  int cond_node_id;   /* AST node ID whose value is only tested for truthiness, or -1 */
  int blk_slot_id;    /* LirSlotDesc id for Scope.blk_param (TY_PROC), or -1 */
  Repr iter_hint;
  LirLoop loops[LIR_MAX_LOOP_DEPTH];
  int loop_depth;
} LirBuild;

/* Defined in lir_lower.c */
int lir_add_block(LirBuild *b);
int lir_fail(LirBuild *b, const char *reason);
int lir_fail_d(LirBuild *b, const char *reason, const char *detail);
int lir_terminated(const LirBuild *b);
void lir_set_jmp(LirBuild *b, int target, const int *args, int nargs, int node);
void lir_set_jmp1(LirBuild *b, int target, int arg, int node);
void lir_set_branch(LirBuild *b, int cond, int then_bb, int else_bb, int node);
void lir_set_raise_cls(LirBuild *b, int msg_v, const char *exc_cls, int node);
void lir_set_raise(LirBuild *b, int msg_v, int node);
void lir_set_raise_nomethod(LirBuild *b, int recv_v, const char *sel, int node);
void lir_set_unreachable(LirBuild *b, int node);
Repr lir_val_repr(Repr r);
Repr lir_opt_repr(const Compiler *c, TyKind t);
Repr lir_bop_result_repr(const Compiler *c, int id, TyKind ty, int opt, int may_nil);
int lir_implied_has_user(Compiler *c, int site, int op_node, TyKind t, const char *nm);
int lir_supported_repr(Compiler *c, Repr r);
int lir_new_val_ty(LirBuild *b, TyKind t);
void lir_set_try(LirBuild *b, int try_bb, int catch_bb, int node);
int lir_negate_bool(LirBuild *b, int cond, int node);
int lir_merge_param(LirBuild *b, int id, int want_val, int merge_bb, Repr *out_r);
void lir_jmp_merge(LirBuild *b, int merge_bb, int val, int want_val, Repr res_r, int node);
int lower_coerce(LirBuild *b, int vid, Repr want, int node);
static inline int lir_is_array_widened(const LirFunc *fn, int orig_v, int coerced_v) {
  return coerced_v != orig_v && orig_v >= 0 && coerced_v >= 0 &&
         fn->vals[coerced_v].repr.kind == RK_PTR &&
         fn->vals[coerced_v].repr.as_ty == TY_POLY_ARRAY &&
         ty_is_prim_array(fn->vals[orig_v].repr.as_ty);
}
int lower_truthy(LirBuild *b, int vid, int node);
int lower_is_nil(LirBuild *b, int vid, int node);
int lower_const_nil_as(LirBuild *b, Repr r, int node);
int lir_coerce_elem(LirBuild *b, int vid, TyKind et, int node);
void lir_array_push(LirBuild *b, int node, int array, int value, const char *selector);
int lir_hash_key_ok(const LirFunc *fn, int kv, TyKind kt);
int lower_val(LirBuild *b, int id);
int lower_stmts_from(LirBuild *b, int stmts_id, int want_val, Repr hint, int start);
int lir_snapshot_slot(LirBuild *b, int id, Repr *slot_repr);
int lir_snapshot_local_by_name(LirBuild *b, const char *name, Repr *slot_repr);
void lir_emit_loop_poll_ex(LirBuild *b, int pnode, int counted, int eager_sig);
int lir_snapshot_callee(LirBuild *b, int mi, int self_cls_id);
int lir_snapshot_ctor(LirBuild *b, int cid, int initm);
int lir_snapshot_field(LirBuild *b, const CplanAttrAccess *aa, Repr field_r);
int lir_self_repr(Compiler *c, const Scope *s, ScopeAbi abi, Repr *out, int *non_null_out);
int lir_lower_self(LirBuild *b, int id);
int lir_prim_to_binop(BopPrim p, LirBinOp *out);
int lower_opt_unwrap_recv(LirBuild *b, int vid, const char *op_nm, int node);
int lower_opt_unwrap_kind(LirBuild *b, int vid, unsigned char kind, const char *msg, int node);
int emit_lir_call_op(LirBuild *b, int id, const BuiltinOp *row, const char *nil_msg,
                     int rv, int arg0, Repr ret_r, unsigned char opt);
int lower_poly_binop(LirBuild *b, int id, const BuiltinOp *prow,
                     const char *written_nm, int lv, int rv);
int lir_opt_int_bitop_ok(LirBuild *b, int id, int rv, const char *op);
int lower_nullable_str_arg(LirBuild *b, int arg_node, const char *err_reason);
int lir_check_str_nil_bytesize(LirBuild *b, int id, int rv, const char *written_nm,
                               const char *err_reason);
int lower_scalar_binop(LirBuild *b, int id, LirBinOp bop, const char *nm,
                       const BuiltinOp *row, int lv, int rv);
int lower_array_literal(LirBuild *b, int id, TyKind hint_at);
int lower_expr(LirBuild *b, int id, int want_val);

/* Defined in lir_lower_call.c */
int lir_scope_callable_plain(Compiler *c, int mi, int allow_nil_self, int allow_self_cls);
int lower_empty_container_hint(LirBuild *b, int id, Repr hint);
int lower_val_hint(LirBuild *b, int id, Repr hint);
int lir_val_may_be_nil(const LirFunc *fn, int vid, int recv_non_nil);
int lir_iter_unwrap_range(const NodeTable *nt, int id);
int lower_iter_call(LirBuild *b, int id, int rv, int range_node,
                    const int *av, int ac, int want_val, int recv_non_nil);
int lower_super(LirBuild *b, int id, int want_val);
int lower_yield_expr(LirBuild *b, int id, int want_val);
int lower_call_core(LirBuild *b, int id, int rv, const char *nm,
                    const int *av, int ac, int want_val, int recv_non_nil);
int lower_poly_binop_switch(LirBuild *b, int id, const BuiltinOp *prow,
                            const char *written_nm, int lv, int rv);

#endif
