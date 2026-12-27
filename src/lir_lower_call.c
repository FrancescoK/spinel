/* lir_lower_call.c -- Call, iterator, Array.new, super, is_a?, and BuiltinOp
   lowering from Layer 1 contracts into strict-SSA LIR. */
#include "lir_lower_internal.h"

/* ---- Direct Calls, Nil Dispatch & Layer 1 BuiltinOp Lowering ---- */

static int lir_scope_callable_plain_ex(Compiler *c, int mi, int allow_nil_self,
                                       int allow_self_cls, int allow_kw, int allow_blk) {
  if (mi < 0 || mi >= c->nscopes || !scope_is_emitted(c, mi)) return 0;
  Scope *cal = &c->scopes[mi];
  ScopeAbi cabi = repr_scope_abi(c, mi);
  int params_ok = cabi.params.plain_positional || cabi.params.positional_opt ||
                  (allow_kw && cabi.params.positional_kw);
  if (cal->yields ||
      (!allow_blk && (cal->is_proc_form || cal->is_lowered_yield || cabi.has_blk_param || cabi.params.has_block_node)) ||
      ((cal->is_proc_form || cal->is_lowered_yield) && !cabi.has_blk_param) ||
      cal->is_ext_entry || cal->entry != ENTRY_NONE || cal->ret_rbs_cont ||
      cal->env_host || !params_ok ||
      (cabi.takes_self_cls && !allow_self_cls) || scope_reads_callee(c, mi))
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

int lir_scope_callable_plain(Compiler *c, int mi, int allow_nil_self, int allow_self_cls) {
  return lir_scope_callable_plain_ex(c, mi, allow_nil_self, allow_self_cls, 0, 0);
}


int lower_empty_container_hint(LirBuild *b, int id, Repr hint) {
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

int lower_val_hint(LirBuild *b, int id, Repr hint) {
  int v = lower_empty_container_hint(b, id, hint);
  if (v >= 0) return v;
  Repr saved_hint = b->iter_hint;
  if (nt_kind(b->nt, id) == NK_CallNode &&
      hint.kind == RK_PTR && ty_is_array(hint.as_ty) && !ty_is_ptr_array(hint.as_ty) &&
      (nt_ref(b->nt, id, "block") < 0 || hint.as_ty == TY_POLY_ARRAY))
    b->iter_hint = hint;
  else
    memset(&b->iter_hint, 0, sizeof b->iter_hint);
  v = lower_val(b, id);
  b->iter_hint = saved_hint;
  return v;
}

static int lower_blk_arg_expr(LirBuild *b, int blk_arg_node) {
  int bv = lower_val(b, blk_arg_node);
  if (b->failed || lir_terminated(b)) return -1;
  Repr br = b->fn->vals[bv].repr;
  if (br.as_ty == TY_NIL)
    return lower_const_nil_as(b, repr_storage(b->c, TY_PROC), blk_arg_node);
  if (br.kind == RK_PTR && br.as_ty == TY_PROC)
    return bv;
  return lir_fail(b, "call-block-arg");
}

static int lower_plain_call_args_ex(LirBuild *b, Scope *cal, ScopeAbi cabi, int rv,
                                    int call_id, const char *written_nm,
                                    const int *av, int ac,
                                    int blk_arg_node, int *blk_val_out,
                                    int is_setter, int *orig_rhs, int **out_args) {
  *out_args = NULL;
  if (blk_val_out) *blk_val_out = -1;
  int total = cal->nparams;
  int kwh = (ac > 0 && nt_kind(b->nt, av[ac - 1]) == NK_KeywordHashNode) ? av[ac - 1] : -1;
  int pos_argc = kwh >= 0 ? ac - 1 : ac;
  if (total <= 0) {
    if (pos_argc != 0 || kwh >= 0) { lir_fail(b, "callee-abi"); return 0; }
    if (blk_arg_node >= 0) {
      int bv = lower_blk_arg_expr(b, blk_arg_node);
      if (b->failed || lir_terminated(b)) return 0;
      if (blk_val_out) *blk_val_out = bv;
    }
    return 1;
  }
  int kw_base = cabi.params.nreq + cabi.params.nopt;
  int nkw_params = cabi.params.nkw;
  if (kwh >= 0 && (!cabi.params.positional_kw || nkw_params <= 0 ||
                   cabi.takes_self_cls || cabi.has_synth_self || cal->def_node < 0)) {
    lir_fail(b, "call-arg-shape");
    return 0;
  }
  int nopt_nodes = 0, nkw_nodes = 0;
  const int *opt_nodes = NULL, *kw_nodes = NULL;
  if (pos_argc < kw_base || nkw_params > 0) {
    if (!cabi.params.positional_kw || pos_argc < cabi.params.nreq || pos_argc > kw_base ||
        cabi.takes_self_cls || cabi.has_synth_self || cal->def_node < 0) {
      lir_fail(b, "callee-abi");
      return 0;
    }
    int ps = nt_ref(b->nt, cal->def_node, "parameters");
    opt_nodes = ps >= 0 ? nt_arr(b->nt, ps, "optionals", &nopt_nodes) : NULL;
    kw_nodes = ps >= 0 ? nt_arr(b->nt, ps, "keywords", &nkw_nodes) : NULL;
    if (nopt_nodes != cabi.params.nopt || nkw_nodes != nkw_params ||
        cabi.params.nreq + nopt_nodes + nkw_nodes != total) {
      lir_fail(b, "callee-abi");
      return 0;
    }
  }
  else if (pos_argc != total) {
    lir_fail(b, "callee-abi");
    return 0;
  }

  /* Validate keyword hash elements and map source order -> callee param index. */
  int kwh_n = 0;
  const int *kwh_elems = kwh >= 0 ? nt_arr(b->nt, kwh, "elements", &kwh_n) : NULL;
  int *kw_order = kwh_n > 0 ? sp_xmalloc(sizeof(int) * (size_t)kwh_n) : NULL;
  int *kw_val_node = nkw_params > 0 ? sp_xmalloc(sizeof(int) * (size_t)nkw_params) : NULL;
  for (int ki = 0; ki < nkw_params; ki++) kw_val_node[ki] = -1;
  for (int e = 0; e < kwh_n; e++) {
    if (nt_kind(b->nt, kwh_elems[e]) != NK_AssocNode) {
      free(kw_order); free(kw_val_node);
      lir_fail(b, "call-arg-shape");
      return 0;
    }
    int kn_id = nt_ref(b->nt, kwh_elems[e], "key");
    int vn_id = nt_ref(b->nt, kwh_elems[e], "value");
    if (kn_id < 0 || vn_id < 0 || nt_kind(b->nt, kn_id) != NK_SymbolNode) {
      free(kw_order); free(kw_val_node);
      lir_fail(b, "call-arg-shape");
      return 0;
    }
    const char *ks = nt_str(b->nt, kn_id, "value");
    int kl = nt_str_len(b->nt, kn_id, "value");
    int match = -1;
    if (ks) {
      for (int ki = 0; ki < nkw_params; ki++) {
        const char *pn = cal->pnames[kw_base + ki];
        if (pn && (int)strlen(pn) == kl && memcmp(pn, ks, (size_t)kl) == 0) {
          match = ki;
          break;
        }
      }
    }
    if (match < 0 || kw_val_node[match] >= 0) {
      free(kw_order); free(kw_val_node);
      lir_fail(b, "call-arg-shape");
      return 0;
    }
    kw_val_node[match] = vn_id;
    kw_order[e] = kw_base + match;
  }
  int need_any_default = (pos_argc < kw_base);
  for (int ki = 0; ki < nkw_params; ki++) {
    if (kw_val_node[ki] < 0) {
      if (nt_kind(b->nt, kw_nodes[ki]) != NK_OptionalKeywordParameterNode) {
        free(kw_order); free(kw_val_node);
        lir_fail(b, "callee-abi");
        return 0;
      }
      need_any_default = 1;
    }
  }

  int *arg_vals = sp_xmalloc(sizeof(int) * (size_t)total);
  int *arg_nodes = sp_xmalloc(sizeof(int) * (size_t)total);
  Repr *param_reprs = sp_xmalloc(sizeof(Repr) * (size_t)total);
  int *param_strict_kd = sp_xmalloc(sizeof(int) * (size_t)total);
  for (int i = 0; i < total; i++) {
    arg_vals[i] = -1;
    arg_nodes[i] = -1;
    LocalVar *plv = cal->pnames[i] ? scope_local(cal, cal->pnames[i]) : NULL;
    if (!plv) {
      free(kw_order); free(kw_val_node); free(param_strict_kd);
      free(arg_nodes); free(param_reprs); free(arg_vals);
      lir_fail(b, "param-slot");
      return 0;
    }
    Repr pr = lir_val_repr(repr_of_slot(b->c, plv));
    if (!lir_supported_repr(b->c, pr)) {
      free(kw_order); free(kw_val_node); free(param_strict_kd);
      free(arg_nodes); free(param_reprs); free(arg_vals);
      lir_fail(b, "param-repr");
      return 0;
    }
    param_reprs[i] = pr;
    param_strict_kd[i] = param_strict(b->c, cal->idx, i, NULL, NULL);
  }

  /* 1. Evaluate all caller-supplied positional args left-to-right. */
  for (int i = 0; i < pos_argc; i++) {
    arg_nodes[i] = av[i];
    int v = param_strict_kd[i] ? lower_val(b, av[i]) : lower_val_hint(b, av[i], param_reprs[i]);
    if (b->failed || lir_terminated(b)) {
      free(kw_order); free(kw_val_node); free(param_strict_kd);
      free(arg_nodes); free(param_reprs); free(arg_vals);
      return 0;
    }
    if (is_setter && i == 0 && orig_rhs) *orig_rhs = v;
    arg_vals[i] = v;
  }

  /* 2. Evaluate all caller-supplied keyword args in exact source order. */
  for (int e = 0; e < kwh_n; e++) {
    int pi = kw_order[e];
    int vn = kw_val_node[pi - kw_base];
    arg_nodes[pi] = vn;
    int v = param_strict_kd[pi] ? lower_val(b, vn) : lower_val_hint(b, vn, param_reprs[pi]);
    if (b->failed || lir_terminated(b)) {
      free(kw_order); free(kw_val_node); free(param_strict_kd);
      free(arg_nodes); free(param_reprs); free(arg_vals);
      return 0;
    }
    arg_vals[pi] = v;
  }

  /* 2b. Evaluate caller `&blk_arg` AFTER positional/keyword args and BEFORE
         receiver nil-check and callee default parameter expressions (CRuby order). */
  if (blk_arg_node >= 0) {
    int bv = lower_blk_arg_expr(b, blk_arg_node);
    if (b->failed || lir_terminated(b)) {
      free(kw_order); free(kw_val_node); free(param_strict_kd);
      free(arg_nodes); free(param_reprs); free(arg_vals);
      return 0;
    }
    if (blk_val_out) *blk_val_out = bv;
  }

  /* 3. If any callee default must run on a nullable receiver, nil-check receiver
        once AFTER all caller-supplied arguments and BEFORE any default expression. */
  if (need_any_default && cabi.takes_self && cabi.self_kind == SA_SELF_PTR) {
    if (rv < 0 || (!b->fn->vals[rv].non_null && (!written_nm || call_id < 0))) {
      free(kw_order); free(kw_val_node); free(param_strict_kd);
      free(arg_nodes); free(param_reprs); free(arg_vals);
      lir_fail(b, "opt-default-nil-recv");
      return 0;
    }
    if (!b->fn->vals[rv].non_null) {
      int is_nil = lower_is_nil(b, rv, call_id);
      if (b->failed) {
        free(kw_order); free(kw_val_node); free(param_strict_kd);
        free(arg_nodes); free(param_reprs); free(arg_vals);
        return 0;
      }
      int nil_bb = lir_add_block(b);
      int ok_bb = lir_add_block(b);
      lir_set_branch(b, is_nil, nil_bb, ok_bb, call_id);
      b->cur_bb = nil_bb;
      int nval = lower_const_nil_as(b, repr_storage(b->c, TY_POLY), call_id);
      LirTerm *nt = &b->fn->blocks[b->cur_bb].term;
      nt->kind = LIR_TERM_RAISE_NOMETHOD;
      nt->ret_val = nval;
      nt->exc_cls = written_nm;
      nt->node = call_id;
      b->cur_bb = ok_bb;
    }
  }

  /* 4. Evaluate omitted optional positional and optional keyword defaults in
        exact callee parameter declaration order. */
  for (int i = 0; i < total; i++) {
    if (arg_vals[i] >= 0) continue;
    int def_n = (i < kw_base)
      ? nt_ref(b->nt, opt_nodes[i - cabi.params.nreq], "value")
      : nt_ref(b->nt, kw_nodes[i - kw_base], "value");
    if (def_n < 0) {
      free(kw_order); free(kw_val_node); free(param_strict_kd);
      free(arg_nodes); free(param_reprs); free(arg_vals);
      lir_fail(b, "opt-default");
      return 0;
    }
    arg_nodes[i] = def_n;
    Scope *sv_scope = b->scope;
    int sv_self = b->override_self_val;
    int sv_def = b->in_default_expr;
    int sv_cbi = b->class_body_id;
    int sv_blk = b->blk_slot_id;
    b->scope = cal;
    b->override_self_val = cabi.takes_self ? rv : -1;
    b->in_default_expr = 1;
    b->class_body_id = -1;
    b->blk_slot_id = -1;
    int v = param_strict_kd[i] ? lower_val(b, def_n) : lower_val_hint(b, def_n, param_reprs[i]);
    b->scope = sv_scope;
    b->override_self_val = sv_self;
    b->in_default_expr = sv_def;
    b->class_body_id = sv_cbi;
    b->blk_slot_id = sv_blk;
    if (b->failed || lir_terminated(b)) {
      free(kw_order); free(kw_val_node); free(param_strict_kd);
      free(arg_nodes); free(param_reprs); free(arg_vals);
      return 0;
    }
    arg_vals[i] = v;
  }

  free(kw_order);
  free(kw_val_node);

  int sj[16], sn = 0;
  for (int i = 0; i < total; i++) {
    Repr vr = b->fn->vals[arg_vals[i]].repr;
    if (param_strict_kd[i] && (vr.kind == RK_OPT || vr.kind == RK_BOXED || vr.as_ty == TY_NIL)) {
      if (sn >= 16) {
        free(param_strict_kd); free(arg_nodes); free(param_reprs); free(arg_vals);
        lir_fail(b, "strict-arity");
        return 0;
      }
      sj[sn++] = i;
    }
  }
  free(param_strict_kd);
  /* Unwrap strict parameters AFTER all arguments have evaluated in source order,
     and in the callee's first-use order (param_strict's ord). */
  for (int a = 1; a < sn; a++) {
    for (int j = a; j > 0; j--) {
      int oa = 0, ob = 0;
      param_strict(b->c, cal->idx, sj[j - 1], NULL, &oa);
      param_strict(b->c, cal->idx, sj[j], NULL, &ob);
      if (oa > ob) { int t = sj[j]; sj[j] = sj[j - 1]; sj[j - 1] = t; }
    }
  }
  for (int q = 0; q < sn; q++) {
    int idx = sj[q];
    const char *what = NULL;
    int kd = param_strict(b->c, cal->idx, idx, &what, NULL);
    Repr pr = param_reprs[idx];
    if (!oint_kind(pr.as_ty)) { free(arg_nodes); free(param_reprs); free(arg_vals); lir_fail(b, "strict-type"); return 0; }
    int ov = lower_coerce(b, arg_vals[idx], lir_opt_repr(b->c, pr.as_ty), arg_nodes[idx]);
    if (b->failed || ov < 0) { free(arg_nodes); free(param_reprs); free(arg_vals); return 0; }
    if (kd == 1)
      arg_vals[idx] = lower_opt_unwrap_recv(b, ov, what ? what : "", arg_nodes[idx]);
    else
      arg_vals[idx] = lower_opt_unwrap_kind(b, ov, 6,
                                            what ? what : core_class_name(pr.as_ty == TY_FLOAT ? CORE_FLOAT : CORE_INTEGER),
                                            arg_nodes[idx]);
    if (b->failed || arg_vals[idx] < 0) { free(arg_nodes); free(param_reprs); free(arg_vals); return 0; }
  }
  /* Coerce all arguments to each parameter's exact slot Repr (including RK_OPT
     slots on param_strict callees whose body later reassigns the param to nil). */
  for (int i = 0; i < total; i++) {
    arg_vals[i] = lower_coerce(b, arg_vals[i], param_reprs[i], arg_nodes[i]);
    if (b->failed) { free(arg_nodes); free(param_reprs); free(arg_vals); return 0; }
  }
  free(arg_nodes);
  free(param_reprs);
  *out_args = arg_vals;
  return 1;
}

static int lower_plain_call_args(LirBuild *b, Scope *cal, const int *av, int ac,
                                 int is_setter, int *orig_rhs, int **out_args) {
  return lower_plain_call_args_ex(b, cal, repr_scope_abi(b->c, cal->idx), -1, -1, NULL, av, ac, -1, NULL, is_setter, orig_rhs, out_args);
}

static int lower_rt_call(LirBuild *b, LirRtOp op, int dst, int a, int b_op, int c_op, int node) {
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_RT_CALL, dst, node);
  in->u.rt_op = op;
  in->a = a;
  in->b = b_op;
  in->c_op = c_op;
  return dst;
}

static int lower_poly_index_inst(LirBuild *b, int id, int rv, const int *av,
                                 int iv, CplanPolyIndexKind pk) {
  Repr ir = b->fn->vals[iv].repr;
  Repr poly_r = repr_storage(b->c, TY_POLY);
  if (pk == CPI_SYM) {
    if (ir.as_ty != TY_SYMBOL || ir.kind != RK_SCALAR || !b->fn->vals[iv].non_null)
      return lir_fail(b, "poly-idx");
    return lower_rt_call(b, LIR_RT_POLY_GET_SYM, lir_new_val(b->fn, poly_r), rv, iv, -1, id);
  }
  if (pk == CPI_POLY_KEY) {
    if (ir.as_ty == TY_RANGE && ir.kind == RK_STRUCT) {
      iv = lower_coerce(b, iv, poly_r, av[0]);
      if (b->failed) return -1;
    }
    else if (ir.kind != RK_BOXED) {
      return lir_fail(b, "poly-idx");
    }
    return lower_rt_call(b, LIR_RT_POLY_IDX_POLY, lir_new_val(b->fn, poly_r), rv, iv, -1, id);
  }
  if (ir.as_ty != TY_INT || (ir.kind != RK_SCALAR && ir.kind != RK_OPT))
    return lir_fail(b, "poly-idx");
  int i2v = -1;
  if (pk == CPI_SLICE2) {
    if (ir.kind != RK_SCALAR) return lir_fail(b, "poly-idx");
    i2v = lower_val(b, av[1]);
    if (b->failed || lir_terminated(b)) return -1;
    Repr i2r = b->fn->vals[i2v].repr;
    if (i2r.as_ty != TY_INT || i2r.kind != RK_SCALAR) return lir_fail(b, "poly-idx");
    int d = lir_new_val(b->fn, poly_r);
    LirInst *pi = lir_emit(b->fn, b->cur_bb, LIR_POLY_SLICE2, d, id);
    pi->a = rv; pi->b = iv; pi->c_op = i2v; pi->u.i = 0;
    return d;
  }
  if (pk == CPI_SLICE2_POLY) {
    i2v = lower_val(b, av[1]);
    if (b->failed || lir_terminated(b)) return -1;
    Repr i2r = b->fn->vals[i2v].repr;
    if (i2r.as_ty != TY_INT || (i2r.kind != RK_SCALAR && i2r.kind != RK_OPT))
      return lir_fail(b, "poly-idx");
    iv = lower_coerce(b, iv, poly_r, av[0]);
    if (b->failed) return -1;
    i2v = lower_coerce(b, i2v, poly_r, av[1]);
    if (b->failed) return -1;
    int d = lir_new_val(b->fn, poly_r);
    LirInst *pi = lir_emit(b->fn, b->cur_bb, LIR_POLY_SLICE2, d, id);
    pi->a = rv; pi->b = iv; pi->c_op = i2v; pi->u.i = 1;
    return d;
  }
  if (pk == CPI_ARR_AON_OPT || pk == CPI_ARR_HASH_OPT) {
    LirRtOp rop = (pk == CPI_ARR_AON_OPT) ? LIR_RT_POLY_ARR_GET_AON : LIR_RT_POLY_ARR_GET_HASH;
    if (ir.kind == RK_SCALAR)
      return lower_rt_call(b, rop, lir_new_val(b->fn, poly_r), rv, iv, -1, id);
    int is_n = lir_new_val_ty(b, TY_BOOL);
    lir_emit(b->fn, b->cur_bb, LIR_IS_NIL, is_n, id)->a = iv;
    int nil_bb = lir_add_block(b), ok_bb = lir_add_block(b), join_bb = lir_add_block(b);
    int res = lir_block_add_param(b->fn, join_bb, poly_r);
    lir_set_branch(b, is_n, nil_bb, ok_bb, id);
    b->cur_bb = nil_bb;
    int nil_v = lower_const_nil_as(b, poly_r, id);
    int r0 = lower_rt_call(b, LIR_RT_POLY_IDX_POLY, lir_new_val(b->fn, poly_r), rv, nil_v, -1, id);
    lir_set_jmp(b, join_bb, &r0, 1, id);
    b->cur_bb = ok_bb;
    int ki = lower_opt_unwrap_kind(b, iv, 3, NULL, av[0]);
    int r1 = lower_rt_call(b, rop, lir_new_val(b->fn, poly_r), rv, ki, -1, id);
    lir_set_jmp(b, join_bb, &r1, 1, id);
    b->cur_bb = join_bb;
    return res;
  }
  if (ir.kind == RK_OPT) {
    if (pk != CPI_INT && pk != CPI_OINT) return lir_fail(b, "poly-idx");
    iv = lower_opt_unwrap_kind(b, iv, 3, NULL, av[0]);
    if (b->failed) return -1;
  }
  Repr res_r = (pk == CPI_INT) ? repr_storage(b->c, TY_INT)
             : (pk == CPI_OINT) ? lir_opt_repr(b->c, TY_INT)
             : poly_r;
  LirRtOp rop = (pk == CPI_INT) ? LIR_RT_POLY_IDX_INT
              : (pk == CPI_OINT) ? LIR_RT_POLY_IDX_OINT
              : (pk == CPI_ARR_AON) ? LIR_RT_POLY_ARR_GET_AON : LIR_RT_POLY_ARR_GET_HASH;
  return lower_rt_call(b, rop, lir_new_val(b->fn, res_r), rv, iv, -1, id);
}

static int lower_poly_index_call(LirBuild *b, int id, int rv, const int *av,
                                 CplanPolyIndexKind pk, const CplanPolyIndexClass *cls) {
  /* Validate all user class-method arms before lowering any operands. */
  if (cls && cls->active) {
    for (int i = 0; i < cls->n; i++) {
      Scope *cal = &b->c->scopes[cls->arms[i].mi];
      ScopeAbi cabi = repr_scope_abi(b->c, cls->arms[i].mi);
      if (!cabi.ret_void && !lir_supported_repr(b->c, lir_val_repr(cabi.ret)))
        return lir_fail(b, "poly-idx-cls-ret");
      LocalVar *plv = cal->pnames[0] ? scope_local(cal, cal->pnames[0]) : NULL;
      if (!plv || !lir_supported_repr(b->c, lir_val_repr(repr_of_slot(b->c, plv))))
        return lir_fail(b, "poly-idx-cls-param");
    }
  }
  int iv = lower_val(b, av[0]);
  if (b->failed || lir_terminated(b)) return -1;
  if (!cls || !cls->active)
    return lower_poly_index_inst(b, id, rv, av, iv, pk);

  Repr poly_r = repr_storage(b->c, TY_POLY);
  int is_cls = lower_rt_call(b, LIR_RT_IS_CLASS_VAL, lir_new_val_ty(b, TY_BOOL), rv, -1, -1, id);
  int cls_bb = lir_add_block(b);
  int inst_bb = lir_add_block(b);
  int join_bb = lir_add_block(b);
  int join_res = lir_block_add_param(b->fn, join_bb, poly_r);
  lir_set_branch(b, is_cls, cls_bb, inst_bb, id);

  /* Hot non-Class path: direct existing sp_poly_* helper. */
  b->cur_bb = inst_bb;
  int inst_v = lower_poly_index_inst(b, id, rv, av, iv, pk);
  if (b->failed) return -1;
  if (!lir_terminated(b)) {
    inst_v = lower_coerce(b, inst_v, poly_r, id);
    if (b->failed) return -1;
    lir_set_jmp(b, join_bb, &inst_v, 1, id);
  }

  /* Cold SP_TAG_CLASS path: switch on resolved class id over Array, Hash,
     user def self.[], and default NoMethodError("[]", rv, [boxed_arg]). */
  b->cur_bb = cls_bb;
  int boxed_arg = lower_coerce(b, iv, poly_r, av[0]);
  if (b->failed) return -1;
  int cid_v = lower_rt_call(b, LIR_RT_CLASS_VAL_ID, lir_new_val_ty(b, TY_INT), rv, -1, -1, id);

  int arr_bb = lir_add_block(b);
  int hash_bb = lir_add_block(b);
  int def_bb = lir_add_block(b);
  int ncases = 2 + (cls->array_bcls != 0) + (cls->hash_bcls != 0) + cls->n;
  LirSwitchCase *cases = sp_xcalloc((size_t)ncases, sizeof(LirSwitchCase));
  int ci = 0;
  cases[ci++].key = cls->array_cid; cases[ci - 1].edge.target = arr_bb;
  if (cls->array_bcls != 0) {
    cases[ci++].key = cls->array_bcls; cases[ci - 1].edge.target = arr_bb;
  }
  cases[ci++].key = cls->hash_cid; cases[ci - 1].edge.target = hash_bb;
  if (cls->hash_bcls != 0) {
    cases[ci++].key = cls->hash_bcls; cases[ci - 1].edge.target = hash_bb;
  }
  int *arm_bbs = cls->n > 0 ? sp_xmalloc(sizeof(int) * (size_t)cls->n) : NULL;
  for (int i = 0; i < cls->n; i++) {
    arm_bbs[i] = lir_add_block(b);
    cases[ci].key = cls->arms[i].cid;
    cases[ci].edge.target = arm_bbs[i];
    ci++;
  }
  LirTerm *st = &b->fn->blocks[cls_bb].term;
  st->kind = LIR_TERM_SWITCH;
  st->cond = cid_v;
  st->edge.target = def_bb;
  st->cases = cases;
  st->ncases = ci;
  st->node = id;

  /* Array.[](arg) -> [arg] */
  b->cur_bb = arr_bb;
  Repr pa_r = repr_storage(b->c, TY_POLY_ARRAY);
  int pa = lir_new_val(b->fn, pa_r);
  b->fn->vals[pa].non_null = 1;
  LirInst *al = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_ALLOC, pa, id);
  al->u.alloc.ty = TY_POLY_ARRAY; al->u.alloc.cap = 1;
  LirInst *ps = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_PUSH, -1, id);
  ps->a = pa; ps->b = boxed_arg; ps->u.nil_msg = NULL;
  int arr_res = lower_coerce(b, pa, poly_r, id);
  if (b->failed) { free(arm_bbs); return -1; }
  lir_set_jmp(b, join_bb, &arr_res, 1, id);

  /* Hash.[](arg) -> sp_builtin_class_aref('H', 1, (sp_RbVal[]){arg}) */
  b->cur_bb = hash_bb;
  int hash_res = lower_rt_call(b, LIR_RT_BUILTIN_HASH_AREF1, lir_new_val(b->fn, poly_r),
                               boxed_arg, -1, -1, id);
  lir_set_jmp(b, join_bb, &hash_res, 1, id);

  /* User def self.[] arms (e.g. Set.[] / plain 1-arg def self.[]) */
  for (int i = 0; i < cls->n; i++) {
    b->cur_bb = arm_bbs[i];
    int mi = cls->arms[i].mi;
    Scope *cal = &b->c->scopes[mi];
    ScopeAbi cabi = repr_scope_abi(b->c, mi);
    int call_arg;
    if (cls->arms[i].is_rest) {
      int ra = lir_new_val(b->fn, pa_r);
      b->fn->vals[ra].non_null = 1;
      LirInst *ral = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_ALLOC, ra, id);
      ral->u.alloc.ty = TY_POLY_ARRAY; ral->u.alloc.cap = 1;
      LirInst *rps = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_PUSH, -1, id);
      rps->a = ra; rps->b = boxed_arg; rps->u.nil_msg = NULL;
      call_arg = ra;
    }
    else {
      LocalVar *plv = scope_local(cal, cal->pnames[0]);
      Repr pr = lir_val_repr(repr_of_slot(b->c, plv));
      call_arg = lower_coerce(b, iv, pr, av[0]);
      if (b->failed) { free(arm_bbs); return -1; }
    }
    int cdest = cabi.ret_void ? -1 : lir_new_val(b->fn, lir_val_repr(cabi.ret));
    LirInst *ci_in = lir_emit(b->fn, b->cur_bb, LIR_CALL_DIRECT, cdest, id);
    ci_in->u.call.callee_id = lir_snapshot_callee(b, mi, cls->arms[i].cid);
    ci_in->nargs = 1;
    ci_in->args = sp_xmalloc(sizeof(int));
    ci_in->args[0] = call_arg;
    int arm_v = cabi.ret_void ? lower_const_nil_as(b, poly_r, id)
                              : lower_coerce(b, cdest, poly_r, id);
    if (b->failed) { free(arm_bbs); return -1; }
    lir_set_jmp(b, join_bb, &arm_v, 1, id);
  }
  free(arm_bbs);

  /* Default: NoMethodError("[]", rv, [boxed_arg]) */
  b->cur_bb = def_bb;
  LirTerm *nt = &b->fn->blocks[def_bb].term;
  nt->kind = LIR_TERM_RAISE_NOMETHOD;
  nt->ret_val = rv;
  nt->exc_cls = "[]";
  nt->args = sp_xmalloc(sizeof(int));
  nt->args[0] = boxed_arg;
  nt->nargs = 1;
  nt->node = id;

  b->cur_bb = join_bb;
  return join_res;
}

static int lower_poly_aset_call(LirBuild *b, int id, int rv, const int *av,
                                const CplanPolyAset *pa, int want_val) {
  int kv = lower_val(b, av[0]);
  if (b->failed || lir_terminated(b)) return -1;
  int vv = lower_val(b, av[1]);
  if (b->failed || lir_terminated(b)) return -1;
  Repr kr = b->fn->vals[kv].repr;
  Repr poly_r = repr_storage(b->c, TY_POLY);
  int is_opt_key = 0;
  LirRtOp rop = LIR_RT_NONE;
  if (pa->kind == CPAS_ARR_INT) {
    if (kr.as_ty != TY_INT || kr.kind != RK_SCALAR) return lir_fail(b, "poly-aset");
    rop = LIR_RT_POLY_ASET_INT;
  }
  else if (pa->kind == CPAS_ARR_OPT) {
    if (kr.as_ty != TY_INT || (kr.kind != RK_OPT && kr.kind != RK_SCALAR))
      return lir_fail(b, "poly-aset");
    rop = LIR_RT_POLY_ASET_INT;
    is_opt_key = (kr.kind == RK_OPT);
  }
  else if (pa->kind == CPAS_POLY_KEY) {
    if (kr.kind != RK_BOXED) return lir_fail(b, "poly-aset");
    rop = LIR_RT_POLY_ASET_POLY;
  }
  else {
    return lir_fail(b, "poly-aset");
  }
  int vb = lower_coerce(b, vv, poly_r, av[1]);
  if (b->failed) return -1;
  int updated;
  if (is_opt_key) {
    int is_n = lir_new_val_ty(b, TY_BOOL);
    lir_emit(b->fn, b->cur_bb, LIR_IS_NIL, is_n, id)->a = kv;
    int nil_bb = lir_add_block(b), ok_bb = lir_add_block(b), join_bb = lir_add_block(b);
    updated = lir_block_add_param(b->fn, join_bb, poly_r);
    lir_set_branch(b, is_n, nil_bb, ok_bb, id);
    b->cur_bb = nil_bb;
    int nil_v = lower_const_nil_as(b, poly_r, id);
    lower_rt_call(b, LIR_RT_POLY_SET_POLY, -1, rv, nil_v, vb, id);
    lir_set_jmp(b, join_bb, &rv, 1, id);
    b->cur_bb = ok_bb;
    int ki = lower_opt_unwrap_kind(b, kv, 3, NULL, av[0]);
    int u1 = lower_rt_call(b, LIR_RT_POLY_ASET_INT, lir_new_val(b->fn, poly_r), rv, ki, vb, id);
    lir_set_jmp(b, join_bb, &u1, 1, id);
    b->cur_bb = join_bb;
  }
  else {
    updated = lower_rt_call(b, rop, lir_new_val(b->fn, poly_r), rv, kv, vb, id);
  }

  if (pa->writeback) {
    int recv_n = nt_ref(b->nt, id, "receiver");
    Repr wsr;
    int sid = (recv_n >= 0) ? lir_snapshot_slot(b, recv_n, &wsr) : -1;
    if (sid < 0 || sid >= b->fn->nslots || b->fn->slots[sid].repr.kind != RK_BOXED)
      return lir_fail(b, "poly-aset-wb");
    int changed = lir_new_val_ty(b, TY_BOOL);
    LirInst *neq = lir_emit(b->fn, b->cur_bb, LIR_PTR_EQ, changed, id);
    neq->a = updated;
    neq->b = rv;
    neq->u.i = 1;
    int chk_bb = lir_add_block(b);
    int wb_bb = lir_add_block(b);
    int done_bb = lir_add_block(b);
    lir_set_branch(b, changed, chk_bb, done_bb, id);
    b->cur_bb = chk_bb;
    int cur = lir_new_val(b->fn, b->fn->slots[sid].repr);
    lir_emit(b->fn, b->cur_bb, LIR_LOAD_SLOT, cur, id)->u.slot_id = sid;
    int same = lir_new_val_ty(b, TY_BOOL);
    LirInst *eq = lir_emit(b->fn, b->cur_bb, LIR_PTR_EQ, same, id);
    eq->a = cur;
    eq->b = rv;
    eq->u.i = 0;
    lir_set_branch(b, same, wb_bb, done_bb, id);
    b->cur_bb = wb_bb;
    LirInst *st = lir_emit(b->fn, b->cur_bb, LIR_STORE_SLOT, -1, id);
    st->a = updated;
    st->u.slot_id = sid;
    st->store_skip_frozen = 1;
    lir_set_jmp(b, done_bb, NULL, 0, id);
    b->cur_bb = done_bb;
  }
  return want_val ? vv : -1;
}

int lower_call_core(LirBuild *b, int id, int rv, const char *nm,
                           const int *av, int ac, int want_val, int recv_non_nil);

/* Consume Layer 1 Repr.may_nil directly (with LirVal.non_null strictly
   narrowing proved non-NULL allocations/self/guarded paths). */
int lir_val_may_be_nil(const LirFunc *fn, int vid, int recv_non_nil) {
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

int lir_iter_unwrap_range(const NodeTable *nt, int id) {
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

static int lower_map_elem_repr(LirBuild *b, TyKind out_ty, int body_n,
                               const char *err_reason, Repr *out_r) {
  TyKind oet = ty_array_elem(out_ty);
  Repr er;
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
    er = need_opt ? lir_opt_repr(b->c, oet) : repr_storage(b->c, oet);
  }
  else {
    er = lir_val_repr(repr_storage(b->c, oet));
  }
  if (!lir_supported_repr(b->c, er)) return lir_fail(b, err_reason);
  *out_r = er;
  return 0;
}

static int lower_iter_rebind_prefix(LirBuild *b, int body_n, int *head_out) {
  int head = cplan_block_param_rebind_len(b->nt, body_n);
  *head_out = head;
  if (head <= 0) return 0;
  int count = 0;
  const int *stmts = nt_arr(b->nt, body_n, "body", &count);
  if (head >= count) return lir_fail(b, "iter-rebind-only");
  for (int ri = 0; ri < head; ri++) {
    lower_expr(b, stmts[ri], 0);
    if (b->failed || lir_terminated(b)) return -1;
  }
  return 0;
}

/* Lower Kernel#loop { ... } into an explicit exception-protected SSA CFG
   (LIR_TRY -> iter_bb -> body_bb(redo) -> iter_bb; break -> brk_bb(EXC_POP) ->
   exit_bb; unwind -> catch_bb(EXC_LAND + StopIteration match) -> stop_bb /
   reraise_bb) using zero new LIR opcodes. */
static int lower_kernel_loop(LirBuild *b, int id, int blk, int body_n, int want_val) {
  const char *pnames[2];
  int nreq = 0;
  if (!lir_iter_block_params(b, blk, 0, pnames, &nreq))
    return lir_fail(b, "iter-blk-params");

  int frame = loop_may_stop(b->c, id);
  int sv_unwind = b->cur_unwind_bb;
  int exit_bb = lir_add_block(b);
  Repr res_r;
  int exit_v = lir_merge_param(b, id, want_val, exit_bb, &res_r);
  if (b->failed) return -1;
  if (frame && want_val && res_r.kind != RK_BOXED)
    return lir_fail(b, "loop-stop-repr");

  int catch_bb = -1, stop_bb = -1, reraise_bb = -1, brk_bb = exit_bb;
  int brk_v = exit_v;
  int iter_bb, body_bb;
  if (frame) {
    catch_bb   = lir_add_block(b);
    stop_bb    = lir_add_block(b);
    reraise_bb = lir_add_block(b);
    b->cur_unwind_bb = catch_bb;
    int try_bb = lir_add_block(b);
    iter_bb    = lir_add_block(b);
    body_bb    = lir_add_block(b);
    brk_bb     = lir_add_block(b);
    brk_v      = want_val ? lir_block_add_param(b->fn, brk_bb, res_r) : -1;
    lir_set_try(b, try_bb, catch_bb, id);
    b->cur_bb = try_bb;
    lir_set_jmp(b, iter_bb, NULL, 0, id);
    b->exc_depth++;
  }
  else {
    iter_bb = lir_add_block(b);
    body_bb = lir_add_block(b);
    lir_set_jmp(b, iter_bb, NULL, 0, id);
  }

  b->cur_bb = iter_bb;
  if (lower_block_locals_reset(b, blk) < 0) {
    if (frame) { b->exc_depth--; b->cur_unwind_bb = sv_unwind; }
    return -1;
  }
  int head = 0;
  if (lower_iter_rebind_prefix(b, body_n, &head) < 0) {
    if (frame) { b->exc_depth--; b->cur_unwind_bb = sv_unwind; }
    return -1;
  }
  lir_set_jmp(b, body_bb, NULL, 0, id);

  b->loops[b->loop_depth++] = (LirLoop){
    .header_bb = iter_bb,
    .redo_bb = body_bb,
    .exit_bb = brk_bb,
    .want_val = want_val,
    .res_r = res_r,
    .next_want_val = 0,
    .exc_depth = b->exc_depth,
    .rescue_depth = b->rescue_depth,
    .ensure_active = b->ensure_active
  };

  b->cur_bb = body_bb;
  lir_emit_loop_poll_ex(b, body_n >= 0 ? body_n : id, 1, 0);
  Repr no_hint = { .ty = TY_UNKNOWN, .as_ty = TY_UNKNOWN, .kind = RK_NONE };
  lower_stmts_from(b, body_n, 0, no_hint, head);
  b->loop_depth--;
  if (!b->failed && !lir_terminated(b))
    lir_set_jmp(b, iter_bb, NULL, 0, id);

  if (frame) {
    b->cur_bb = brk_bb;
    if (!b->failed) {
      lir_emit(b->fn, b->cur_bb, LIR_EXC_POP, -1, id);
      if (want_val) lir_set_jmp1(b, exit_bb, brk_v, id);
      else lir_set_jmp(b, exit_bb, NULL, 0, id);
    }
    b->exc_depth--;
    b->cur_unwind_bb = sv_unwind;
    if (b->failed) return -1;

    b->cur_bb = catch_bb;
    lir_emit(b->fn, b->cur_bb, LIR_EXC_LAND, -1, id);
    int m = lir_new_val_ty(b, TY_BOOL);
    LirInst *mi = lir_emit(b->fn, b->cur_bb, LIR_EXC_MATCH_STD, m, id);
    mi->u.exc_cls = lir_intern_owned_str(b->fn, "StopIteration", 13);
    lir_set_branch(b, m, stop_bb, reraise_bb, id);

    b->cur_bb = reraise_bb;
    b->fn->blocks[b->cur_bb].term.kind = LIR_TERM_RERAISE;
    b->fn->blocks[b->cur_bb].term.node = id;

    b->cur_bb = stop_bb;
    if (want_val) {
      int ev = lir_new_val_ty(b, TY_POLY);
      lir_emit(b->fn, b->cur_bb, LIR_EXC_SAVE, ev, id);
      int resv = lir_new_val_ty(b, TY_POLY);
      LirInst *rc = lir_emit(b->fn, b->cur_bb, LIR_RT_CALL, resv, id);
      rc->u.rt_op = LIR_RT_EXC_RESULT;
      rc->a = ev;
      lir_jmp_merge(b, exit_bb, resv, 1, res_r, id);
      if (b->failed) return -1;
    }
    else {
      lir_set_jmp(b, exit_bb, NULL, 0, id);
    }
  }
  else if (b->failed) {
    return -1;
  }

  b->cur_bb = exit_bb;
  return exit_v;
}

/* Lower an inline builtin iterator planned by Layer 1 cplan_iter() into a
   4-block SSA CFG (hdr_bb -> load_bb -> body_bb(redo) -> step_bb(next) -> hdr_bb,
   plus norm_bb -> exit_bb) using zero new LIR opcodes. */
int lower_iter_call(LirBuild *b, int id, int rv, int range_node,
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
  int blk = nt_ref(b->nt, id, "block");
  int body_n = nt_ref(b->nt, blk, "body");
  if (ip.kind == IP_KERNEL_LOOP) {
    memset(&b->iter_hint, 0, sizeof b->iter_hint);
    return lower_kernel_loop(b, id, blk, body_n, want_val);
  }
  if (ip.synth_recv_node >= 0) {
    rv = lower_val(b, ip.synth_recv_node);
    if (b->failed || lir_terminated(b)) return -1;
    recv_ty = b->fn->vals[rv].repr.as_ty;
    if (!ty_is_array(recv_ty)) return lir_fail(b, "iter-synth-recv");
  }

  int is_range = (ip.kind >= IP_RANGE_EACH && ip.kind <= IP_RANGE_REDUCE);
  int is_array = (ip.kind >= IP_ARRAY_EACH && ip.kind <= IP_ARRAY_REDUCE);
  int is_reduce = (ip.kind == IP_ARRAY_REDUCE || ip.kind == IP_RANGE_REDUCE);
  int max_p = (ip.kind == IP_ARRAY_EWI || is_reduce) ? 2 : 1;
  const char *pnames[2];
  int nreq = 0;
  if (!lir_iter_block_params(b, blk, max_p, pnames, &nreq))
    return lir_fail(b, "iter-blk-params");

  int is_map = (ip.kind == IP_ARRAY_MAP || ip.kind == IP_RANGE_MAP);
  int is_select = (ip.kind == IP_ARRAY_SELECT || ip.kind == IP_RANGE_SELECT);
  int is_reject = (ip.kind == IP_ARRAY_REJECT || ip.kind == IP_RANGE_REJECT);
  int is_filter = (is_select || is_reject);
  int is_any = (ip.kind == IP_ARRAY_ANY || ip.kind == IP_RANGE_ANY);
  int is_all = (ip.kind == IP_ARRAY_ALL || ip.kind == IP_RANGE_ALL);
  int is_none = (ip.kind == IP_ARRAY_NONE || ip.kind == IP_RANGE_NONE);
  int is_pred = (is_any || is_all || is_none);
  int is_sum = (ip.kind == IP_ARRAY_SUM);

  /* Evaluate bounds / args and handle nil receiver BEFORE allocating any output. */
  int lo_v = -1, hi_v = -1, arr_v = -1, init_v = -1;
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
    if (is_reduce) {
      init_v = lower_val(b, ip.init_node);
      if (b->failed || lir_terminated(b)) return -1;
    }
  }
  else if (ip.kind == IP_TIMES || ip.kind == IP_UPTO || ip.kind == IP_DOWNTO || ip.kind == IP_STEP) {
    if (rv < 0) return lir_fail(b, "iter-no-recv");
    if (ip.kind == IP_UPTO || ip.kind == IP_DOWNTO || ip.kind == IP_STEP) {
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
    if (is_reduce) {
      init_v = lower_val(b, ip.init_node);
      if (b->failed || lir_terminated(b)) return -1;
    }
    int nil_handled = 0;
    int nil_res = lower_nil_dispatch_guard(b, id, rv, ip.written_name, av, ac, want_val, recv_non_nil, 0, &nil_handled);
    if (b->failed || nil_handled) return nil_res;
    size_row = bop_find(BOP_ANY_ARRAY, "size", 0, 0);
    if (!size_row || size_row->prim != BP_ARR_LEN) return lir_fail(b, "iter-arr-size");
    arr_v = rv;
    /* Check nil receiver before allocating output array or coercing reduce init. */
    if ((is_map || is_filter || is_reduce) && !b->fn->vals[arr_v].non_null) {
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
      if (lower_map_elem_repr(b, out_ty, body_n, "iter-map-elem", &elem_out_r) < 0) return -1;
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
  Repr acc_r;
  memset(&acc_r, 0, sizeof acc_r);
  int acc_param = -1;
  int init_c = -1;
  int norm_acc = -1;
  if (is_sum) {
    acc_r = repr_storage(b->c, TY_INT);
    acc_param = lir_block_add_param(b->fn, hdr_bb, acc_r);
  }
  else if (is_reduce) {
    LocalVar *alv = pnames[0] ? scope_local(b->scope, pnames[0]) : NULL;
    if (alv && alv->type != TY_UNKNOWN && !ty_is_nil_or_void(alv->type))
      acc_r = lir_val_repr(repr_of_slot(b->c, alv));
    else if (want_val)
      acc_r = res_r;
    else
      acc_r = b->fn->vals[init_v].repr;
    if (!lir_supported_repr(b->c, acc_r)) return lir_fail(b, "iter-reduce-acc");
    acc_param = lir_block_add_param(b->fn, hdr_bb, acc_r);
    init_c = lower_coerce(b, init_v, acc_r, id);
    if (b->failed) return -1;
    if (is_range) norm_acc = lir_block_add_param(b->fn, norm_bb, acc_r);
  }

  /* Entry -> hdr_bb / norm_bb */
  if (ip.kind == IP_TIMES || is_array) {
    int zero = lir_new_val_ty(b, TY_INT);
    LirInst *cz = lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, zero, id);
    cz->u.i = 0;
    if (is_sum || is_reduce) {
      int args2[2] = { zero, is_sum ? zero : init_c };
      lir_set_jmp(b, hdr_bb, args2, 2, id);
    }
    else {
      lir_set_jmp1(b, hdr_bb, zero, id);
    }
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
    if (is_reduce) {
      int empty_bb = lir_add_block(b);
      lir_set_branch(b, cond0, start_bb, empty_bb, id);
      b->cur_bb = empty_bb;
      lir_set_jmp1(b, norm_bb, init_c, id);
      b->cur_bb = start_bb;
      int args2[2] = { lo_v, init_c };
      lir_set_jmp(b, hdr_bb, args2, 2, id);
    }
    else {
      lir_set_branch(b, cond0, start_bb, norm_bb, id);
      b->cur_bb = start_bb;
      lir_set_jmp1(b, hdr_bb, lo_v, id);
    }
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
  const char *elem_pname = is_reduce ? pnames[1] : pnames[0];
  if (is_array && ip.kind != IP_ARRAY_EACH_INDEX) {
    TyKind et = ty_array_elem(recv_ty);
    int is_opt_arr = (recv_ty == TY_INT_ARRAY || recv_ty == TY_FLOAT_ARRAY);
    int p0_wants_opt = 0;
    if (elem_pname) {
      LocalVar *plv = scope_local(b->scope, elem_pname);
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
    if (elem_pname || (is_filter && out_v >= 0 && elem_push < 0)) {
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
  if (is_reduce) {
    if (pnames[0] && lower_iter_bind_param(b, pnames[0], acc_param, blk) < 0) return -1;
    if (pnames[1] && lower_iter_bind_param(b, pnames[1], elem_p0, blk) < 0) return -1;
  }
  else {
    if (pnames[0] && lower_iter_bind_param(b, pnames[0], elem_p0, blk) < 0) return -1;
    if (ip.kind == IP_ARRAY_EWI && pnames[1] && lower_iter_bind_param(b, pnames[1], i_param, blk) < 0) return -1;
  }

  /* The desugarer's parameter copies (`bp_rebind`) are part of binding, once
     per yield, before body_bb (the `redo` target). */
  int head = 0;
  if (lower_iter_rebind_prefix(b, body_n, &head) < 0) return -1;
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
  else if (is_sum || is_reduce) {
    next_want = 1;
    next_r = acc_r;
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
    .next_strict_int = (unsigned char)is_sum,
    .next_r = next_r,
    .exc_depth = b->exc_depth,
    .rescue_depth = b->rescue_depth,
    .ensure_active = b->ensure_active
  };

  /* body_bb: poll, lower remaining block body (after bp_rebind), fallthrough -> step_bb */
  b->cur_bb = body_bb;
  lir_emit_loop_poll_ex(b, body_n >= 0 ? body_n : id, 1, 0);
  Repr hint = next_want == 1 ? next_r :
    (Repr){ .ty = TY_UNKNOWN, .as_ty = TY_UNKNOWN, .kind = RK_NONE };
  int bval = lower_stmts_from(b, body_n, next_want != 0, hint, head);
  b->loop_depth--;
  if (b->failed) return -1;

  if (!lir_terminated(b)) {
    if (next_want == 1) {
      if (is_sum) {
        if (bval < 0) return lir_fail(b, "sum-elem-type");
        Repr br = b->fn->vals[bval].repr;
        if (br.as_ty != TY_INT || (br.kind != RK_SCALAR && br.kind != RK_OPT))
          return lir_fail(b, "sum-elem-type");
      }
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

  /* step_bb: consume block result (map push / filter push / predicate short-circuit / sum)
     then advance counter -> hdr_bb (or norm_bb on upto/downto/range end). */
  b->cur_bb = step_bb;
  int inc_bb = step_bb;
  int acc_next = -1;
  if (is_map && out_v >= 0) {
    lir_array_push(b, id, out_v, step_v, NULL);
    if (b->failed) return -1;
  }
  else if (is_sum) {
    acc_next = lir_new_val(b->fn, acc_r);
    LirInst *sa = lir_emit(b->fn, b->cur_bb, LIR_BINOP, acc_next, id);
    sa->u.binop = LBIN_ADD;
    sa->a = acc_param;
    sa->b = step_v;
  }
  else if (is_reduce) {
    acc_next = step_v;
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
    if (is_sum || is_reduce) {
      int bargs[2] = { i_next, acc_next };
      lir_set_jmp(b, hdr_bb, bargs, 2, id);
    }
    else {
      lir_set_jmp1(b, hdr_bb, i_next, id);
    }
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
    if (is_reduce) {
      int done_bb = lir_add_block(b);
      lir_set_branch(b, more, back_bb, done_bb, id);
      b->cur_bb = done_bb;
      lir_set_jmp1(b, norm_bb, acc_next, id);
      b->cur_bb = back_bb;
      int bargs[2] = { i_next, acc_next };
      lir_set_jmp(b, hdr_bb, bargs, 2, id);
    }
    else {
      lir_set_branch(b, more, back_bb, norm_bb, id);
      b->cur_bb = back_bb;
      lir_set_jmp1(b, hdr_bb, i_next, id);
    }
  }
  else if (ip.kind == IP_STEP) {
    long long sv = ip.step_val;
    int max_ok = lir_new_val_ty(b, TY_INT);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, max_ok, id)->u.i = LLONG_MAX - sv;
    int can_add = lir_new_val_ty(b, TY_BOOL);
    LirInst *cg = lir_emit(b->fn, b->cur_bb, LIR_BINOP, can_add, id);
    cg->u.binop = LBIN_LE; cg->a = i_param; cg->b = max_ok;
    int adv_bb = lir_add_block(b);
    lir_set_branch(b, can_add, adv_bb, norm_bb, id);
    b->cur_bb = adv_bb;
    int sv_v = lir_new_val_ty(b, TY_INT);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, sv_v, id)->u.i = sv;
    int i_next = lir_new_val_ty(b, TY_INT);
    LirInst *ad = lir_emit(b->fn, b->cur_bb, LIR_BINOP, i_next, id);
    ad->u.binop = LBIN_ADD; ad->a = i_param; ad->b = sv_v;
    int more = lir_new_val_ty(b, TY_BOOL);
    LirInst *cm = lir_emit(b->fn, b->cur_bb, LIR_BINOP, more, id);
    cm->u.binop = LBIN_LE; cm->a = i_next; cm->b = hi_v;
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
    if (is_reduce) {
      int done_bb = lir_add_block(b);
      lir_set_branch(b, done, done_bb, adv_bb, id);
      b->cur_bb = done_bb;
      lir_set_jmp1(b, norm_bb, acc_next, id);
    }
    else {
      lir_set_branch(b, done, norm_bb, adv_bb, id);
    }
    b->cur_bb = adv_bb;
    int one = lir_new_val_ty(b, TY_INT);
    LirInst *c1 = lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, one, id);
    c1->u.i = 1;
    int i_next = lir_new_val_ty(b, TY_INT);
    LirInst *ad = lir_emit(b->fn, b->cur_bb, LIR_BINOP, i_next, id);
    ad->u.binop = (ip.kind == IP_DOWNTO) ? LBIN_SUB : LBIN_ADD;
    ad->a = i_param; ad->b = one;
    if (is_reduce) {
      int bargs[2] = { i_next, acc_next };
      lir_set_jmp(b, hdr_bb, bargs, 2, id);
    }
    else {
      lir_set_jmp1(b, hdr_bb, i_next, id);
    }
  }

  /* norm_bb: normal completion return value -> exit_bb */
  b->cur_bb = norm_bb;
  int norm_val = -1;
  if (want_val) {
    if (is_map || is_filter) norm_val = out_v;
    else if (is_sum) norm_val = acc_param;
    else if (is_reduce) norm_val = is_range ? norm_acc : acc_param;
    else if (is_pred) {
      norm_val = lir_new_val_ty(b, TY_BOOL);
      LirInst *cb = lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, norm_val, id);
      cb->u.i = is_any ? 0 : 1;
    }
    else if (is_array) norm_val = arr_v;
    else if (ip.kind == IP_RANGE_EACH) {
      norm_val = lir_new_val_ty(b, TY_RANGE);
      LirInst *rn = lir_emit(b->fn, b->cur_bb, LIR_RANGE_NEW, norm_val, id);
      rn->a = lo_v;
      rn->b = hi_v;
      rn->u.i = ip.range_excl ? 1 : 0;
    }
    else norm_val = lo_v;
  }
  lir_jmp_merge(b, exit_bb, norm_val, want_val, res_r, id);
  if (b->failed) return -1;

  b->cur_bb = exit_bb;
  return exit_v;
}

/* ---- Array.new (empty / size / fill / block) via Layer 1 cplan_array_new ---- */

static int lower_array_new(LirBuild *b, int id, const ArrayNewPlan *anp, int want_val) {
  (void)want_val;
  Repr hint_r = b->iter_hint;
  memset(&b->iter_hint, 0, sizeof b->iter_hint);
  if (anp->kind == ANP_EMPTY) {
    TyKind at = (hint_r.kind == RK_PTR && ty_is_array(hint_r.as_ty) &&
                 !ty_is_ptr_array(hint_r.as_ty))
                  ? hint_r.as_ty : anp->arr_ty;
    int d = lir_new_val_ty(b, at);
    b->fn->vals[d].non_null = 1;
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_ALLOC, d, id);
    in->u.alloc.ty = at;
    in->u.alloc.cap = 0;
    return d;
  }
  int len_v = lower_val(b, anp->size_node);
  if (b->failed || lir_terminated(b)) return -1;
  if (b->fn->vals[len_v].repr.kind != RK_SCALAR || b->fn->vals[len_v].repr.as_ty != TY_INT)
    return lir_fail(b, "arr-new-size");
  int fv = -1;
  if (anp->kind == ANP_SIZE_FILL) {
    TyKind et = ty_array_elem(anp->arr_ty);
    Repr hint = lir_val_repr(repr_storage(b->c, et));
    fv = lower_val_hint(b, anp->fill_node, hint);
    if (b->failed || lir_terminated(b)) return -1;
    fv = lir_coerce_elem(b, fv, et, anp->fill_node);
    if (b->failed) return -1;
  }
  int d = lir_new_val_ty(b, anp->arr_ty);
  b->fn->vals[d].non_null = 1;
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_FILL, d, id);
  in->u.ty = anp->arr_ty;
  in->a = len_v;
  in->b = fv;
  return d;
}

static int lower_array_new_block(LirBuild *b, int id, const ArrayNewPlan *anp, int want_val) {
  Repr hint_r = b->iter_hint;
  memset(&b->iter_hint, 0, sizeof b->iter_hint);
  if (b->loop_depth >= LIR_MAX_LOOP_DEPTH) return lir_fail(b, "loop-depth");
  if (nt_str(b->nt, id, "vis_enforce") || nt_str(b->nt, id, "send_blind") ||
      nt_int(b->nt, id, "dyn_arm", 0) || dedit_site_pending(b->c, id) ||
      cplan_refuse(b->c, id).dispatch == CP_REFUSE)
    return lir_fail(b, "call-context");
  CplanVisRefusal vis;
  cplan_call_vis(b->c, id, 0, &vis);
  if (vis.kind != CVR_NONE || vis.protected_guard >= 0 || vis.vis_guarded)
    return lir_fail(b, "visibility");

  int blk = anp->block_node;
  int body_n = nt_ref(b->nt, blk, "body");
  const char *pnames[2] = { NULL, NULL };
  int nreq = 0;
  if (!lir_iter_block_params(b, blk, 1, pnames, &nreq))
    return lir_fail(b, "arr-new-blk-params");

  int len_v = lower_val(b, anp->size_node);
  if (b->failed || lir_terminated(b)) return -1;
  if (b->fn->vals[len_v].repr.kind != RK_SCALAR || b->fn->vals[len_v].repr.as_ty != TY_INT)
    return lir_fail(b, "arr-new-size");

  /* Check negative or > SP_ARY_MAX_SIZE BEFORE allocating output array or entering the block. */
  int zero0 = lir_new_val_ty(b, TY_INT);
  lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, zero0, id)->u.i = 0;
  int is_neg = lir_new_val_ty(b, TY_BOOL);
  LirInst *nc = lir_emit(b->fn, b->cur_bb, LIR_BINOP, is_neg, id);
  nc->u.binop = LBIN_LT;
  nc->a = len_v;
  nc->b = zero0;
  int neg_bb = lir_add_block(b);
  int chk_max_bb = lir_add_block(b);
  int ok_bb  = lir_add_block(b);
  lir_set_branch(b, is_neg, neg_bb, chk_max_bb, id);

  b->cur_bb = chk_max_bb;
  int max_v = lir_new_val_ty(b, TY_INT);
  lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, max_v, id)->u.i = (long long)(INTPTR_MAX / (intptr_t)sizeof(void *));
  int is_big = lir_new_val_ty(b, TY_BOOL);
  LirInst *bc = lir_emit(b->fn, b->cur_bb, LIR_BINOP, is_big, id);
  bc->u.binop = LBIN_GT;
  bc->a = len_v;
  bc->b = max_v;
  lir_set_branch(b, is_big, neg_bb, ok_bb, id);

  b->cur_bb = ok_bb;
  TyKind out_ty = anp->arr_ty;
  int use_hint_arr = 0;
  if (want_val && hint_r.kind == RK_PTR && hint_r.as_ty == TY_POLY_ARRAY &&
      out_ty != TY_POLY_ARRAY &&
      (body_n < 0 || !nt_subtree_has_kind(b->nt, body_n, NK_BreakNode))) {
    out_ty = TY_POLY_ARRAY;
    use_hint_arr = 1;
  }
  Repr elem_out_r;
  memset(&elem_out_r, 0, sizeof elem_out_r);
  int out_v = -1;
  if (want_val) {
    if (lower_map_elem_repr(b, out_ty, body_n, "arr-new-blk-elem", &elem_out_r) < 0) return -1;
    out_v = lir_new_val_ty(b, out_ty);
    b->fn->vals[out_v].non_null = 1;
    LirInst *al = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_ALLOC, out_v, id);
    al->u.alloc.ty = out_ty;
    al->u.alloc.cap = 0;
  }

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
  lir_set_jmp1(b, hdr_bb, zero0, id);

  b->cur_bb = neg_bb;
  int neg_d = lir_new_val_ty(b, out_ty);
  b->fn->vals[neg_d].non_null = 1;
  LirInst *nf = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_FILL, neg_d, id);
  nf->u.ty = out_ty;
  nf->a = len_v;
  nf->b = -1;
  lir_jmp_merge(b, exit_bb, neg_d, want_val, res_r, id);
  if (b->failed) return -1;

  b->cur_bb = hdr_bb;
  int cond = lir_new_val_ty(b, TY_BOOL);
  LirInst *cm = lir_emit(b->fn, b->cur_bb, LIR_BINOP, cond, id);
  cm->u.binop = LBIN_LT;
  cm->a = i_param;
  cm->b = len_v;
  lir_set_branch(b, cond, load_bb, norm_bb, id);

  b->cur_bb = load_bb;
  if (lower_block_locals_reset(b, blk) < 0) return -1;
  if (pnames[0] && lower_iter_bind_param(b, pnames[0], i_param, blk) < 0) return -1;
  int head = 0;
  if (lower_iter_rebind_prefix(b, body_n, &head) < 0) return -1;
  lir_set_jmp(b, body_bb, NULL, 0, id);

  int step_v = (want_val && out_v >= 0) ? lir_block_add_param(b->fn, step_bb, elem_out_r) : -1;
  b->loops[b->loop_depth++] = (LirLoop){
    .header_bb = step_bb,
    .redo_bb = body_bb,
    .exit_bb = exit_bb,
    .want_val = want_val,
    .res_r = res_r,
    .next_want_val = (want_val && out_v >= 0) ? 1 : 0,
    .next_r = elem_out_r,
    .exc_depth = b->exc_depth,
    .rescue_depth = b->rescue_depth,
    .ensure_active = b->ensure_active
  };

  b->cur_bb = body_bb;
  lir_emit_loop_poll_ex(b, body_n >= 0 ? body_n : id, 1, 0);
  Repr bhint = (want_val && out_v >= 0) ? elem_out_r :
    (Repr){ .ty = TY_UNKNOWN, .as_ty = TY_UNKNOWN, .kind = RK_NONE };
  int bval = lower_stmts_from(b, body_n, want_val && out_v >= 0, bhint, head);
  b->loop_depth--;
  if (b->failed) return -1;

  if (!lir_terminated(b)) {
    if (want_val && out_v >= 0) {
      int cv = bval >= 0 ? lower_coerce(b, bval, elem_out_r, id) : lower_const_nil_as(b, elem_out_r, id);
      if (b->failed) return -1;
      lir_set_jmp1(b, step_bb, cv, id);
    }
    else {
      lir_set_jmp(b, step_bb, NULL, 0, id);
    }
  }

  b->cur_bb = step_bb;
  if (want_val && out_v >= 0) {
    lir_array_push(b, id, out_v, step_v, NULL);
    if (b->failed) return -1;
  }
  int one = lir_new_val_ty(b, TY_INT);
  lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, one, id)->u.i = 1;
  int i_next = lir_new_val_ty(b, TY_INT);
  LirInst *ad = lir_emit(b->fn, b->cur_bb, LIR_BINOP, i_next, id);
  ad->u.binop = LBIN_ADD;
  ad->a = i_param;
  ad->b = one;
  lir_set_jmp1(b, hdr_bb, i_next, id);

  b->cur_bb = norm_bb;
  lir_jmp_merge(b, exit_bb, out_v, want_val, res_r, id);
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

  /* Verify every target scope (default if present + all descendant arms) has a plain positional ABI
     matching ac and a supported return Repr before emitting any IR. */
  int n_all = sw.n + (sw.default_mi >= 0 ? 1 : 0);
  for (int i = 0; i < n_all; i++) {
    int mi = (sw.default_mi >= 0 && i == 0) ? sw.default_mi
           : sw.arms[sw.default_mi >= 0 ? i - 1 : i].mi;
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
    int first_mi = sw.default_mi >= 0 ? sw.default_mi : sw.arms[0].mi;
    Scope *dcal = &b->c->scopes[first_mi];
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
    b->cur_bb = uniq_bb[u];
    if (mi < 0) {
      int bv = lower_coerce(b, rv, repr_storage(b->c, TY_POLY), id);
      if (b->failed) {
        free(arm_args); free(uniq_mi); free(uniq_bb); free(raw_args); free(sw.arms);
        return -1;
      }
      LirTerm *rt = &b->fn->blocks[b->cur_bb].term;
      rt->kind = LIR_TERM_RAISE_NOMETHOD;
      rt->ret_val = bv;
      rt->exc_cls = call_nm;
      rt->node = id;
      continue;
    }
    Scope *cal = &b->c->scopes[mi];
    ScopeAbi cabi = repr_scope_abi(b->c, mi);
    int arm_rv = lower_obj_cast(b, rv, cal->class_id, id);
    for (int k = 0; k < ac; k++) {
      LocalVar *plv = scope_local(cal, cal->pnames[k]);
      if (param_strict(b->c, mi, k, NULL, NULL) &&
          (b->fn->vals[raw_args[k]].repr.kind == RK_OPT ||
           b->fn->vals[raw_args[k]].repr.kind == RK_BOXED ||
           b->fn->vals[raw_args[k]].repr.as_ty == TY_NIL)) {
        free(arm_args); free(uniq_mi); free(uniq_bb); free(raw_args); free(sw.arms);
        return lir_fail(b, "switch-strict-param");
      }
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

static int lir_poly_switch_arms_ok(LirBuild *b, const CplanPolySwitch *sw, int ac, int need_bool_ret) {
  for (int i = 0; i < sw->n; i++) {
    if (sw->arms[i].is_private) continue;
    int mi = sw->arms[i].mi;
    Scope *cal = &b->c->scopes[mi];
    ScopeAbi cabi = repr_scope_abi(b->c, mi);
    if (!cabi.takes_self || cabi.self_kind != SA_SELF_PTR ||
        !lir_scope_callable_plain(b->c, mi, 0, 0) || cal->nparams != ac)
      return 0;
    if (need_bool_ret && (cabi.ret_void || cabi.ret.kind != RK_SCALAR || cabi.ret.as_ty != TY_BOOL))
      return 0;
    if (!cabi.ret_void && !lir_supported_repr(b->c, lir_val_repr(cabi.ret)))
      return 0;
    for (int k = 0; k < ac; k++) {
      LocalVar *plv = cal->pnames[k] ? scope_local(cal, cal->pnames[k]) : NULL;
      if (!plv || !lir_supported_repr(b->c, lir_val_repr(repr_of_slot(b->c, plv))))
        return 0;
    }
  }
  return 1;
}

static int lower_poly_switch_emit(LirBuild *b, int id, const CplanPolySwitch *sw,
                                  int rv, const char *written_nm, const char *call_nm,
                                  const int *raw_args, int ac, int want_val,
                                  int is_setter, int has_fixed_res, Repr fixed_res_r) {
  Repr poly_r = repr_storage(b->c, TY_POLY);
  rv = lower_coerce(b, rv, poly_r, id);
  if (b->failed) return -1;

  int cid_v = lir_new_val_ty(b, TY_INT);
  LirInst *ci = lir_emit(b->fn, b->cur_bb, LIR_OBJ_CLS_ID, cid_v, id);
  ci->a = rv;
  ci->u.nil_msg = NULL;

  int *uniq_mi = sp_xmalloc(sizeof(int) * (size_t)(sw->n + 1));
  int *uniq_bb = sp_xmalloc(sizeof(int) * (size_t)(sw->n + 1));
  int n_uniq = 0;
  int def_bb = lir_add_block(b);
  LirSwitchCase *cases = sp_xcalloc((size_t)sw->n, sizeof(LirSwitchCase));
  for (int i = 0; i < sw->n; i++) {
    int target_bb = -1;
    for (int u = 0; u < n_uniq; u++) {
      if (uniq_mi[u] == sw->arms[i].mi) { target_bb = uniq_bb[u]; break; }
    }
    if (target_bb < 0) {
      target_bb = lir_add_block(b);
      uniq_mi[n_uniq] = sw->arms[i].mi;
      uniq_bb[n_uniq++] = target_bb;
    }
    cases[i].key = sw->arms[i].cls;
    lir_edge_set(&cases[i].edge, target_bb, NULL, 0);
  }

  int merge_bb = lir_add_block(b);
  int merge_want = (!is_setter && want_val);
  Repr res_r = fixed_res_r;
  int merge_v = -1;
  if (merge_want) {
    if (has_fixed_res) merge_v = lir_block_add_param(b->fn, merge_bb, res_r);
    else merge_v = lir_merge_param(b, id, 1, merge_bb, &res_r);
  }
  if (b->failed) {
    for (int i = 0; i < sw->n; i++) free(cases[i].edge.args);
    free(cases); free(uniq_mi); free(uniq_bb);
    return -1;
  }

  LirTerm *st = &b->fn->blocks[b->cur_bb].term;
  st->kind = LIR_TERM_SWITCH;
  st->cond = cid_v;
  st->node = id;
  lir_edge_set(&st->edge, def_bb, NULL, 0);
  st->cases = cases;
  st->ncases = sw->n;

  /* Default block: either NoMethodError or BOP_POLY_BINOP. */
  b->cur_bb = def_bb;
  if (sw->def_kind == CPS_DEF_RAISE) {
    int *nm_args = ac > 0 ? sp_xmalloc(sizeof(int) * (size_t)ac) : NULL;
    for (int k = 0; k < ac; k++) {
      nm_args[k] = lower_coerce(b, raw_args[k], poly_r, id);
      if (b->failed) { free(nm_args); free(uniq_mi); free(uniq_bb); return -1; }
    }
    LirTerm *rt = &b->fn->blocks[b->cur_bb].term;
    rt->kind = LIR_TERM_RAISE_NOMETHOD;
    rt->ret_val = rv;
    rt->exc_cls = call_nm;
    rt->node = id;
    if (ac > 0) lir_term_set_args(rt, nm_args, ac);
    free(nm_args);
  }
  else {
    int rhs_b = lower_coerce(b, raw_args[0], poly_r, id);
    if (b->failed) { free(uniq_mi); free(uniq_bb); return -1; }
    int bv = emit_lir_call_op(b, id, sw->prow, written_nm, rv, rhs_b, res_r, 0);
    lir_jmp_merge(b, merge_bb, bv, merge_want, res_r, id);
    if (b->failed) { free(uniq_mi); free(uniq_bb); return -1; }
  }

  /* User-class arm blocks: unbox receiver, coerce evaluated args, CALL_DIRECT,
     or raise private NoMethodError for private-visibility arms (`mi == -1`). */
  int any_reaches_merge = (sw->def_kind != CPS_DEF_RAISE);
  int *arm_args = ac > 0 ? sp_xmalloc(sizeof(int) * (size_t)ac) : NULL;
  for (int u = 0; u < n_uniq; u++) {
    int mi = uniq_mi[u];
    b->cur_bb = uniq_bb[u];
    if (mi < 0) {
      int *nm_args = ac > 0 ? sp_xmalloc(sizeof(int) * (size_t)ac) : NULL;
      for (int k = 0; k < ac; k++) {
        nm_args[k] = lower_coerce(b, raw_args[k], poly_r, id);
        if (b->failed) { free(nm_args); free(arm_args); free(uniq_mi); free(uniq_bb); return -1; }
      }
      LirTerm *rt = &b->fn->blocks[b->cur_bb].term;
      rt->kind = LIR_TERM_RAISE_NOMETHOD;
      rt->ret_val = rv;
      rt->exc_cls = call_nm;
      rt->is_private = 1;
      rt->node = id;
      if (ac > 0) lir_term_set_args(rt, nm_args, ac);
      free(nm_args);
      continue;
    }
    Scope *cal = &b->c->scopes[mi];
    ScopeAbi cabi = repr_scope_abi(b->c, mi);
    int arm_rv = lower_coerce(b, rv, repr_storage(b->c, ty_object(cal->class_id)), id);
    if (b->failed) { free(arm_args); free(uniq_mi); free(uniq_bb); return -1; }
    for (int k = 0; k < ac; k++) {
      LocalVar *plv = scope_local(cal, cal->pnames[k]);
      if (param_strict(b->c, mi, k, NULL, NULL) &&
          (b->fn->vals[raw_args[k]].repr.kind == RK_OPT ||
           b->fn->vals[raw_args[k]].repr.kind == RK_BOXED ||
           b->fn->vals[raw_args[k]].repr.as_ty == TY_NIL)) {
        free(arm_args); free(uniq_mi); free(uniq_bb);
        return lir_fail(b, "switch-strict-param");
      }
      arm_args[k] = lower_coerce(b, raw_args[k], lir_val_repr(repr_of_slot(b->c, plv)), id);
      if (b->failed) { free(arm_args); free(uniq_mi); free(uniq_bb); return -1; }
    }
    int d = (merge_want && !cabi.ret_void) ? lir_new_val(b->fn, lir_val_repr(cabi.ret)) : -1;
    LirInst *call_in = lir_emit(b->fn, b->cur_bb, LIR_CALL_DIRECT, d, id);
    call_in->u.call.callee_id = lir_snapshot_callee(b, mi, -1);
    call_in->u.call.name = written_nm;
    call_in->a = arm_rv;
    if (ac > 0) lir_inst_set_args(call_in, arm_args, ac);
    if (merge_want && cabi.ret_void) d = lower_const_nil_as(b, res_r, id);
    lir_jmp_merge(b, merge_bb, d, merge_want, res_r, id);
    if (b->failed) { free(arm_args); free(uniq_mi); free(uniq_bb); return -1; }
    any_reaches_merge = 1;
  }

  int setter_ret = (is_setter && want_val) ? raw_args[0] : -1;
  free(arm_args); free(uniq_mi); free(uniq_bb);
  b->cur_bb = merge_bb;
  if (!any_reaches_merge) lir_set_unreachable(b, id);
  return is_setter ? setter_ret : merge_v;
}

static int lower_poly_binop_switch_plan(LirBuild *b, int id, const CplanPolySwitch *sw,
                                        const BuiltinOp *prow, const char *written_nm,
                                        int lv, int rv) {
  int is_bool = (prow->prim == BP_LT || prow->prim == BP_LE ||
                 prow->prim == BP_GT || prow->prim == BP_GE);
  if (!lir_poly_switch_arms_ok(b, sw, 1, is_bool))
    return lir_fail(b, "poly-binop");
  Repr res_r = is_bool ? repr_storage(b->c, TY_BOOL) : repr_storage(b->c, TY_POLY);
  int raw_args[1] = { rv };
  return lower_poly_switch_emit(b, id, sw, lv, written_nm, prow->name,
                                raw_args, 1, 1, 0, 1, res_r);
}

int lower_poly_binop_switch(LirBuild *b, int id, const BuiltinOp *prow,
                            const char *written_nm, int lv, int rv) {
  CplanPolySwitch sw;
  if (!prow || !cplan_poly_user_switch(b->c, id, prow->name, 1, CPS_DEF_BINOP,
                                       id == b->cond_node_id, &sw))
    return lir_fail(b, "poly-binop");
  int res = lower_poly_binop_switch_plan(b, id, &sw, prow, written_nm, lv, rv);
  free(sw.arms);
  return res;
}

static int lower_call_poly_switch(LirBuild *b, int id, int rv, const char *written_nm,
                                  const char *nm, const int *av, int ac, int want_val) {
  const char *call_nm = nt_str(b->nt, id, "name");
  if (!call_nm) call_nm = nm;
  CplanPolySwitch sw;
  if (!cplan_poly_user_switch(b->c, id, call_nm, ac, CPS_DEF_RAISE, 0, &sw))
    return lir_fail(b, "user-dispatch");
  if (!lir_poly_switch_arms_ok(b, &sw, ac, 0)) {
    free(sw.arms);
    return lir_fail(b, "switch-callee-abi");
  }
  int is_setter = (ac == 1 && call_is_setter_assign(b->nt, id));
  int first_pub = -1;
  for (int i = 0; i < sw.n; i++) {
    if (!sw.arms[i].is_private) { first_pub = i; break; }
  }
  int *raw_args = ac > 0 ? sp_xmalloc(sizeof(int) * (size_t)ac) : NULL;
  for (int k = 0; k < ac; k++) {
    Scope *dcal = first_pub >= 0 ? &b->c->scopes[sw.arms[first_pub].mi] : NULL;
    LocalVar *dplv = (dcal && dcal->pnames[k]) ? scope_local(dcal, dcal->pnames[k]) : NULL;
    Repr hint_r = dplv ? lir_val_repr(repr_of_slot(b->c, dplv)) : repr_storage(b->c, TY_POLY);
    int all_same = (dplv != NULL);
    for (int i = first_pub + 1; all_same && i < sw.n; i++) {
      if (sw.arms[i].is_private) continue;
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
  int res = lower_poly_switch_emit(b, id, &sw, rv, written_nm, call_nm,
                                   raw_args, ac, want_val, is_setter, 0, (Repr){0});
  free(raw_args);
  free(sw.arms);
  return res;
}

int lower_super(LirBuild *b, int id, int want_val) {
  if (b->in_default_expr) return lir_fail(b, "opt-default-super");
  if (nt_ref(b->nt, id, "block") >= 0) return lir_fail(b, "super-block");
  if (nt_int(b->nt, id, "upl_id", 0) > 0) return lir_fail(b, "warn-uplevel");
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
  if (cal->is_cmethod || !cabi.plain_positional || !lir_scope_callable_plain(b->c, cp.mi, 0, 0))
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

static int lower_is_a(LirBuild *b, int id, int rv, const CplanIsA *isa, int recv_non_nil) {
  Repr rr = b->fn->vals[rv].repr;
  if (isa->kind == CISA_USER_CIDS) {
    if (rr.kind == RK_BOXED || (rr.kind == RK_PTR && ty_is_object(rr.as_ty))) {
      int cid_v = lir_new_val_ty(b, TY_INT);
      LirInst *ci = lir_emit(b->fn, b->cur_bb, LIR_OBJ_CLS_ID, cid_v, id);
      ci->a = rv;
      ci->u.nil_msg = NULL;
      if (isa->ncids == 1) {
        int kv = lir_new_val_ty(b, TY_INT);
        lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, kv, id)->u.i = isa->cids[0];
        int d = lir_new_val_ty(b, TY_BOOL);
        LirInst *eq = lir_emit(b->fn, b->cur_bb, LIR_BINOP, d, id);
        eq->u.binop = LBIN_EQ;
        eq->a = cid_v;
        eq->b = kv;
        return d;
      }
      int hit_bb = lir_add_block(b);
      int miss_bb = lir_add_block(b);
      int merge_bb = lir_add_block(b);
      int res_v = lir_block_add_param(b->fn, merge_bb, repr_storage(b->c, TY_BOOL));
      LirSwitchCase *cases = sp_xcalloc((size_t)isa->ncids, sizeof(LirSwitchCase));
      for (int i = 0; i < isa->ncids; i++) {
        cases[i].key = isa->cids[i];
        lir_edge_set(&cases[i].edge, hit_bb, NULL, 0);
      }
      LirTerm *st = &b->fn->blocks[b->cur_bb].term;
      st->kind = LIR_TERM_SWITCH;
      st->cond = cid_v;
      st->node = id;
      lir_edge_set(&st->edge, miss_bb, NULL, 0);
      st->cases = cases;
      st->ncases = isa->ncids;
      b->cur_bb = hit_bb;
      int tv = lir_new_val_ty(b, TY_BOOL);
      lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, tv, id)->u.i = 1;
      lir_set_jmp1(b, merge_bb, tv, id);
      b->cur_bb = miss_bb;
      int fv = lir_new_val_ty(b, TY_BOOL);
      lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, fv, id)->u.i = 0;
      lir_set_jmp1(b, merge_bb, fv, id);
      b->cur_bb = merge_bb;
      return res_v;
    }
    int d = lir_new_val_ty(b, TY_BOOL);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, d, id)->u.i = 0;
    return d;
  }

  LirCoreCls lc;
  switch (isa->core) {
    case CORE_INTEGER:      lc = LIR_CORE_INT; break;
    case CORE_FLOAT:        lc = LIR_CORE_FLOAT; break;
    case CORE_NUMERIC:      lc = LIR_CORE_NUMERIC; break;
    case CORE_STRING:       lc = LIR_CORE_STRING; break;
    case CORE_SYMBOL:       lc = LIR_CORE_SYMBOL; break;
    case CORE_ARRAY:        lc = LIR_CORE_ARRAY; break;
    case CORE_HASH:         lc = LIR_CORE_HASH; break;
    case CORE_TRUECLASS:    lc = LIR_CORE_TRUE; break;
    case CORE_FALSECLASS:   lc = LIR_CORE_FALSE; break;
    case CORE_NILCLASS:     lc = LIR_CORE_NIL; break;
    case CORE_OBJECT:
    case CORE_BASIC_OBJECT: lc = LIR_CORE_OBJECT; break;
    default:                return lir_fail(b, "is-a-core");
  }
  if (rr.kind == RK_BOXED) {
    int d = lir_new_val_ty(b, TY_BOOL);
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_IS_A_CORE, d, id);
    in->a = rv;
    in->u.core_cls = lc;
    return d;
  }
  if (lc == LIR_CORE_OBJECT) {
    int d = lir_new_val_ty(b, TY_BOOL);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, d, id)->u.i = 1;
    return d;
  }
  if (lc == LIR_CORE_NIL) return lower_is_nil(b, rv, id);
  if (lc == LIR_CORE_TRUE) {
    if (rr.kind == RK_SCALAR && rr.as_ty == TY_BOOL) return rv;
    int d = lir_new_val_ty(b, TY_BOOL);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, d, id)->u.i = 0;
    return d;
  }
  if (lc == LIR_CORE_FALSE) {
    if (rr.kind == RK_SCALAR && rr.as_ty == TY_BOOL) return lir_negate_bool(b, rv, id);
    int d = lir_new_val_ty(b, TY_BOOL);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, d, id)->u.i = 0;
    return d;
  }
  int match_non_nil = 0;
  switch (lc) {
    case LIR_CORE_INT:     match_non_nil = (rr.as_ty == TY_INT); break;
    case LIR_CORE_FLOAT:   match_non_nil = (rr.as_ty == TY_FLOAT); break;
    case LIR_CORE_NUMERIC: match_non_nil = (rr.as_ty == TY_INT || rr.as_ty == TY_FLOAT); break;
    case LIR_CORE_STRING:  match_non_nil = (rr.as_ty == TY_STRING); break;
    case LIR_CORE_SYMBOL:  match_non_nil = (rr.as_ty == TY_SYMBOL); break;
    case LIR_CORE_ARRAY:   match_non_nil = (ty_is_array(rr.as_ty) || ty_is_obj_array(rr.as_ty)); break;
    case LIR_CORE_HASH:    match_non_nil = ty_is_hash(rr.as_ty); break;
    default:               match_non_nil = 0; break;
  }
  if (!match_non_nil) {
    int d = lir_new_val_ty(b, TY_BOOL);
    lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, d, id)->u.i = 0;
    return d;
  }
  if (lir_val_may_be_nil(b->fn, rv, recv_non_nil))
    return lir_negate_bool(b, lower_is_nil(b, rv, id), id);
  int d = lir_new_val_ty(b, TY_BOOL);
  lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, d, id)->u.i = 1;
  return d;
}

static int lir_proc_poly_arg_needs_kinds(Compiler *c, int src_mi, int k) {
  if (src_mi < 0) return 0;
  DynParams dp;
  dyn_blk_params(c, src_mi, k, &dp);
  if (dp.unknown) return 0;
  for (int t = 0; t < dp.n; t++) {
    TyKind pt = dp.ty[t];
    if (ty_is_string(pt) || proc_slot_is_ptr(pt)) return 1;
  }
  return 0;
}

/* Lower a proc invocation (`yield` or `blk.call`/`()`/`[]`) into LIR_PROC_CALL.
   Evaluates args left-to-right, pre-boxes RK_STRUCT args so publishing into
   _sp_proc_poly_args[] never allocates, and refuses RK_BOXED args when
   dyn_blk_params requires sp_poly_slot_kinds pointer forwarding. */
static int lower_proc_call_op(LirBuild *b, int id, int proc_v, const int *av, int ac,
                              int is_yield, const char *nil_msg, int src_mi, int want_val) {
  if (ac > LIR_MAX_PROC_ARGS) return lir_fail(b, "proc-call-arity");
  for (int i = 0; i < ac; i++) {
    NodeKind ak = nt_kind(b->nt, av[i]);
    if (ak == NK_SplatNode || ak == NK_KeywordHashNode ||
        ak == NK_BlockArgumentNode || ak == NK_ForwardingArgumentsNode)
      return lir_fail(b, "proc-arg-shape");
  }
  int *pargs = ac > 0 ? sp_xmalloc(sizeof(int) * (size_t)ac) : NULL;
  Repr poly_r = repr_storage(b->c, TY_POLY);
  for (int i = 0; i < ac; i++) {
    int v = lower_val(b, av[i]);
    if (b->failed || lir_terminated(b)) { free(pargs); return -1; }
    if (b->fn->vals[v].repr.kind == RK_STRUCT) {
      v = lower_coerce(b, v, poly_r, av[i]);
      if (b->failed) { free(pargs); return -1; }
    }
    if (b->fn->vals[v].repr.kind == RK_BOXED &&
        lir_proc_poly_arg_needs_kinds(b->c, src_mi, i)) {
      free(pargs);
      return lir_fail(b, "yield-poly-ptr-slot");
    }
    pargs[i] = v;
  }
  int d = want_val ? lir_new_val(b->fn, poly_r) : -1;
  LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_PROC_CALL, d, id);
  in->a = proc_v;
  in->u.proc_call.is_yield = (unsigned char)(is_yield ? 1 : 0);
  in->u.proc_call.nil_msg = is_yield ? NULL : nil_msg;
  if (ac > 0) lir_inst_set_args(in, pargs, ac);
  free(pargs);
  return d;
}

int lower_yield_expr(LirBuild *b, int id, int want_val) {
  if (b->in_default_expr) return lir_fail(b, "opt-default-blk");
  if (b->blk_slot_id < 0 || !b->scope || b->scope->yields)
    return lir_fail(b, "yield-no-blk");
  if (b->scope->name && strncmp(b->scope->name, "__enum_", 7) == 0)
    return lir_fail(b, "yield-enum-synth");
  int ac = 0;
  const int *av = nt_call_args(b->nt, id, &ac);
  Repr proc_r = repr_storage(b->c, TY_PROC);
  int pv = lir_new_val(b->fn, proc_r);
  LirInst *ld = lir_emit(b->fn, b->cur_bb, LIR_LOAD_SLOT, pv, id);
  ld->u.slot_id = b->blk_slot_id;
  return lower_proc_call_op(b, id, pv, av, ac, 1, NULL, b->scope->idx, want_val);
}

static int lower_call_builtin_op(LirBuild *b, int id, int rv, Repr rr, const char *written_nm,
                                 const BuiltinOp *row, const int *av, int ac, int want_val,
                                 int recv_n, int recv_non_nil);

int lower_call_core(LirBuild *b, int id, int rv, const char *nm,
                    const int *av, int ac, int want_val, int recv_non_nil) {
  Repr call_hint = b->iter_hint;
  memset(&b->iter_hint, 0, sizeof b->iter_hint);
  if (nt_int(b->nt, id, "upl_id", 0) > 0) return lir_fail(b, "warn-uplevel");
  if (b->class_body_id >= 0 && nt_ref(b->nt, id, "receiver") < 0)
    return lir_fail(b, "class-body-call");
  int blk = nt_ref(b->nt, id, "block");
  int blk_arg_node = -1;
  if (blk >= 0) {
    if (nt_kind(b->nt, blk) == NK_BlockArgumentNode) {
      blk_arg_node = nt_ref(b->nt, blk, "expression");
      const char *bcn = NULL;
      if (blk_arg_node < 0 || cplan_block_arg(b->c, id, &bcn) == CB_RAISE ||
          !cplan_block_arg_builtin_binds(b->c, id))
        return lir_fail(b, "call-block-arg");
    }
    else {
      b->iter_hint = call_hint;
      ArrayNewPlan anp;
      if (rv < 0 && cplan_array_new(b->c, id, &anp) && anp.kind == ANP_SIZE_BLOCK)
        return lower_array_new_block(b, id, &anp, want_val);
      return lower_iter_call(b, id, rv, -1, av, ac, want_val, recv_non_nil);
    }
  }
  if (nt_str(b->nt, id, "vis_enforce") || nt_str(b->nt, id, "send_blind") ||
      nt_int(b->nt, id, "dyn_arm", 0) || dedit_site_pending(b->c, id) ||
      cplan_refuse(b->c, id).dispatch == CP_REFUSE)
    return lir_fail(b, "call-context");
  int has_kwh = 0;
  for (int i = 0; i < ac; i++) {
    NodeKind ak = nt_kind(b->nt, av[i]);
    if (ak == NK_KeywordHashNode && i == ac - 1) {
      has_kwh = 1;
      continue;
    }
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

  /* Respect bare `undef` on enclosing class chain before top-level/Kernel dispatch
     (covers both Kernel builtins via cplan_kernel_undef_at and user top-level defs
     via cplan_undefined). */
  int call_recv_n = nt_ref(b->nt, id, "receiver");
  if (call_recv_n < 0 &&
      (cplan_kernel_undef_at(b->c, id, -1, -1) ||
       (b->scope && b->scope->class_id >= 0 &&
        cplan_undefined(b->c, b->scope->class_id, b->scope->is_cmethod ? CT_CMETHOD : 0, written_nm))))
    return lir_fail(b, "bare-undef");

  /* Respect Layer 1 cplan_missing() and receiver `undef` before user/builtin dispatch. */
  if (cplan_program_missing(b->c)) {
    char mself[160];
    if (cplan_missing(b->c, id, mself, sizeof mself, NULL) != CM_NONE)
      return lir_fail(b, "missing-call");
  }
  if (rv >= 0 && b->fn->vals[rv].repr.kind == RK_PTR && ty_is_object(b->fn->vals[rv].repr.as_ty)) {
    int ucid = ty_object_class(b->fn->vals[rv].repr.as_ty);
    if (ucid >= 0 && ucid < b->c->nclasses) {
      int und = cplan_undef_at(b->c, id, ucid, written_nm);
      if (und > 0 || (und < 0 && cplan_undef_stops(b->c, id, ucid, written_nm)))
        return lir_fail(b, "recv-undef");
      if (repr_dyn_cls(b->c, ty_object(ucid))) {
        for (int dk = 0; dk < b->c->nclasses; dk++) {
          if (dk == ucid || !is_descendant(b->c, dk, ucid)) continue;
          if (b->c->classes[dk].unreferenced || b->c->classes[dk].no_instance ||
              comp_class_is_module(b->c, &b->c->classes[dk])) continue;
          int dund = cplan_undef_at(b->c, id, dk, written_nm);
          if (dund > 0 || (dund < 0 && cplan_undef_stops(b->c, id, dk, written_nm)))
            return lir_fail(b, "recv-undef");
        }
      }
    }
  }

  /* 1. Direct user method call via Layer 1 CallPlan (CP_DIRECT) + ScopeAbi. */
  CallPlan cp = cplan_user(b->c, id);
  /* A bare call owned by the enclosing class's chain (e.g. attr_reader) shadows
     any top-level def on Object; let class-member resolution below handle it. */
  if (call_recv_n < 0 && cp.dispatch == CP_DIRECT && cp.via == UC_TOP &&
      cplan_kernel_owned(b->c, id, -1, -1))
    cp.dispatch = CP_NONE;
  /* K.allocate / K.new: consult Layer 1 cplan_own_allocate / cplan_ctor before
     UC_CMETH so a `def self.allocate` or `def self.new` defined later in source
     does not hijack an earlier Class#allocate / Class#new call. */
  if (cp.dispatch == CP_DIRECT && cp.via == UC_CMETH) {
    int cci = call_recv_n >= 0 ? const_node_class_index(b->c, call_recv_n)
                               : (b->scope && b->scope->is_cmethod ? b->scope->class_id : -1);
    if (is_allocate_name(written_nm)) {
      if (cci < 0 || !cplan_own_allocate(b->c, id, cci))
        return lir_fail(b, "allocate-ctor");
    }
    else if (is_new_name(written_nm) && cci >= 0) {
      CtorPlan ctp = cplan_ctor(b->c, id, cci, 0);
      if (ctp.kind != CK_NONE && (ctp.kind != CK_USER_NEW || ctp.user_new != cp.mi))
        cp.dispatch = CP_NONE;
    }
  }
  /* An attr_reader/attr_writer redeclared on a closer subclass/module shadows
     an inherited `def` on a superclass (e.g. DMid < DParent; attr_writer :z),
     both on a statically-known subclass receiver and on a polymorphic
     superclass-typed receiver (explicit or implicit self). */
  if (cp.dispatch == CP_DIRECT && cp.mi >= 0 && cp.mi < b->c->nscopes &&
      cp.via != UC_CMETH && cp.via != UC_TOP) {
    int rcid = -1;
    if (rv >= 0) {
      if (b->fn->vals[rv].repr.kind == RK_PTR && ty_is_object(b->fn->vals[rv].repr.as_ty))
        rcid = ty_object_class(b->fn->vals[rv].repr.as_ty);
    }
    else if (call_recv_n < 0 && b->scope && !b->scope->is_cmethod && b->scope->class_id >= 0) {
      rcid = b->scope->class_id;
    }
    if (rcid >= 0 && rcid < b->c->nclasses) {
      int def_cid = b->c->scopes[cp.mi].class_id;
      if (rcid != def_cid && cplan_attr_shadows_def(b->c, id, rcid, written_nm, def_cid)) {
        cp.dispatch = CP_NONE;
      }
      else if (repr_dyn_cls(b->c, ty_object(rcid))) {
        for (int dk = 0; dk < b->c->nclasses; dk++) {
          if (dk == rcid || !is_descendant(b->c, dk, rcid)) continue;
          if (b->c->classes[dk].unreferenced || b->c->classes[dk].no_instance ||
              comp_class_is_module(b->c, &b->c->classes[dk])) continue;
          if (cplan_attr_shadows_def(b->c, id, dk, written_nm, def_cid))
            return lir_fail(b, "attr-sub-shadow");
        }
      }
    }
  }
  if (cp.dispatch == CP_DIRECT && cp.mi >= 0 && cp.mi < b->c->nscopes) {
    if (!cplan_is_plain_direct(&cp)) return lir_fail(b, "guarded-target");
    if (cp.via == UC_CMETH && rv >= 0) return lir_fail(b, "cmeth-expr-recv");
    Scope *cal = &b->c->scopes[cp.mi];
    ScopeAbi cabi = repr_scope_abi(b->c, cp.mi);
    if (cabi.has_synth_self && ac > 0) {
      Repr sr0 = repr_of(b->c, av[0]);
      if (repr_has_opt(b->c, av[0]) || sr0.kind == RK_BOXED || sr0.as_ty == TY_NIL ||
          (sr0.kind == RK_PTR && sr0.may_nil))
        return lir_fail(b, "synth-self-nil");
    }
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
    int pos_ac = has_kwh ? ac - 1 : ac;
    int arity_ok = (!has_kwh && cabi.params.nkw == 0 && cal->nparams == ac) ||
                   (cabi.params.positional_kw &&
                    pos_ac >= cabi.params.nreq && pos_ac <= cabi.params.nreq + cabi.params.nopt &&
                    (!has_kwh || cabi.params.nkw > 0) &&
                    !cabi.takes_self_cls && !cabi.has_synth_self);
    if (!lir_scope_callable_plain_ex(b->c, cp.mi, 0, call_cls_id >= 0, 1, 1) || !arity_ok)
      return lir_fail(b, "callee-abi");
    int rvis = SP_VIS_PUBLIC;
    if (cplan_root_closed(b->c, id, &rvis) >= 0) return lir_fail(b, "root-closed");
    if (blk_arg_node >= 0 && rv >= 0 && lir_val_may_be_nil(b->fn, rv, recv_non_nil))
      return lir_fail(b, "call-block-arg");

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

    int is_setter = (ac == 1 && !has_kwh && blk_arg_node < 0 && call_is_setter_assign(b->nt, id));
    int orig_rhs = -1;
    int blk_v = -1;
    int *arg_vals = NULL;
    if (!lower_plain_call_args_ex(b, cal, cabi, rv, id, written_nm, av, ac, blk_arg_node, &blk_v, is_setter, &orig_rhs, &arg_vals)) return -1;
    if (cabi.has_synth_self && cal->nparams > 0 && lir_val_may_be_nil(b->fn, arg_vals[0], 0)) {
      free(arg_vals);
      return lir_fail(b, "synth-self-nil");
    }
    if (blk_arg_node < 0 && cabi.has_blk_param) {
      blk_v = lower_const_nil_as(b, repr_storage(b->c, TY_PROC), id);
    }
    int total_args = cal->nparams + (cabi.has_blk_param ? 1 : 0);
    if (cabi.has_blk_param) {
      arg_vals = sp_xrealloc(arg_vals, sizeof(int) * (size_t)total_args);
      arg_vals[cal->nparams] = blk_v;
    }

    Repr cret = cabi.ret_void ? repr_storage(b->c, TY_POLY) : lir_val_repr(cabi.ret);
    if (!is_setter && !cabi.ret_void && !lir_supported_repr(b->c, cret)) {
      free(arg_vals);
      return lir_fail(b, "callee-ret");
    }
    int d = (!is_setter && want_val) ? lir_new_val(b->fn, cret) : -1;
    if (d >= 0 && !cabi.ret_void && cret.kind == RK_PTR && !cret.may_nil && !repr_of(b->c, id).may_nil)
      b->fn->vals[d].non_null = 1;
    LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_DIRECT, d, id);
    in->u.call.callee_id = lir_snapshot_callee(b, cp.mi, call_cls_id);
    in->u.call.name = written_nm;
    in->a = cabi.takes_self ? rv : -1;
    if (total_args > 0) lir_inst_set_args(in, arg_vals, total_args);
    free(arg_vals);
    if (is_setter) return want_val ? orig_rhs : -1;
    return d;
  }
  if (blk_arg_node >= 0) return lir_fail(b, "call-block-arg");
  if (has_kwh) return lir_fail(b, "call-arg-shape");
  if (cp.dispatch == CP_SWITCH || cp.dispatch == CP_PER_ARM) {
    /* Boxed binary operator where Layer 1 cplan_poly_binop_plain / cplan_poly_eq_plain
       proves every reachable plain user class arm is dispatched by sp_user_binop_dispatch. */
    if (cp.via == UC_POLY && rv >= 0 && b->fn->vals[rv].repr.kind == RK_BOXED &&
        ac == 1 && !nt_safe_nav(b->nt, id) && !nt_str(b->nt, id, "vis_enforce") &&
        !nt_str(b->nt, id, "send_blind")) {
      const BuiltinOp *prow = bop_find(BOP_POLY_BINOP, nm, 1, 0);
      if (!prow) prow = bop_find(TY_POLY, nm, 1, 0);
      if (prow && prow->prim != BP_NONE &&
          ((prow->prim == BP_EQ || prow->prim == BP_NE)
             ? cplan_poly_eq_plain(b->c, id, prow->prim == BP_NE)
             : cplan_poly_binop_plain(b->c, id, prow->name, id == b->cond_node_id))) {
        int av0 = lower_val(b, av[0]);
        if (b->failed || lir_terminated(b)) return -1;
        return lower_poly_binop(b, id, prow, written_nm, rv, av0);
      }
      if (prow && prow->prim != BP_NONE && prow->prim != BP_EQ && prow->prim != BP_NE) {
        CplanPolySwitch psw;
        if (cplan_poly_user_switch(b->c, id, prow->name, 1, CPS_DEF_BINOP,
                                   id == b->cond_node_id, &psw)) {
          int is_bool = (prow->prim == BP_LT || prow->prim == BP_LE ||
                         prow->prim == BP_GT || prow->prim == BP_GE);
          if (!lir_poly_switch_arms_ok(b, &psw, 1, is_bool)) {
            free(psw.arms);
            return lir_fail(b, "poly-binop");
          }
          int av0 = lower_val(b, av[0]);
          if (b->failed || lir_terminated(b)) { free(psw.arms); return -1; }
          int res = lower_poly_binop_switch_plan(b, id, &psw, prow, written_nm, rv, av0);
          free(psw.arms);
          return res;
        }
      }
      CplanPolyIndexKind pk = CPI_NONE;
      CplanPolyIndexClass pcls;
      if (cplan_poly_index(b->c, id, &pk, &pcls)) {
        int res = lower_poly_index_call(b, id, rv, av, pk, &pcls);
        free(pcls.arms);
        return res;
      }
    }
    if (cp.via == UC_POLY && rv >= 0 && b->fn->vals[rv].repr.kind == RK_BOXED &&
        ac == 2 && !nt_safe_nav(b->nt, id) && !nt_str(b->nt, id, "vis_enforce") &&
        !nt_str(b->nt, id, "send_blind")) {
      CplanPolyIndexKind pk = CPI_NONE;
      if (cplan_poly_index(b->c, id, &pk, NULL))
        return lower_poly_index_call(b, id, rv, av, pk, NULL);
      CplanPolyAset pa;
      if (cplan_poly_aset(b->c, id, &pa))
        return lower_poly_aset_call(b, id, rv, av, &pa, want_val);
    }
    if (cp.via == UC_POLY && rv >= 0 && b->fn->vals[rv].repr.kind == RK_BOXED)
      return lower_call_poly_switch(b, id, rv, written_nm, nm, av, ac, want_val);
    return lower_call_inst_switch(b, id, rv, written_nm, nm, av, ac, want_val, recv_non_nil);
  }
  if (cp.dispatch != CP_NONE) return lir_fail(b, "user-dispatch");

  /* 2. Array.new / Cls.new(args...) via Layer 1 cplan_array_new / CtorPlan.direct_new. */
  int recv_n = nt_ref(b->nt, id, "receiver");
  if (is_new_name(nm) && rv < 0) {
    ArrayNewPlan anp;
    if (cplan_array_new(b->c, id, &anp) && anp.kind != ANP_SIZE_BLOCK) {
      b->iter_hint = call_hint;
      return lower_array_new(b, id, &anp, want_val);
    }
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

  /* 2b. Math.<fn>(x[, y]) and Fiber.yield([x]) module calls via Layer 1 plans. */
  if (rv < 0 && recv_n >= 0) {
    if (cplan_fiber_yield(b->c, id, ac)) {
      Repr poly_r = repr_storage(b->c, TY_POLY);
      int a0;
      if (ac == 1) {
        a0 = lower_val(b, av[0]);
        if (b->failed || lir_terminated(b)) return -1;
        a0 = lower_coerce(b, a0, poly_r, av[0]);
        if (b->failed) return -1;
      }
      else {
        a0 = lower_const_nil_as(b, poly_r, id);
      }
      int d = want_val ? lir_new_val(b->fn, poly_r) : -1;
      LirInst *fy = lir_emit(b->fn, b->cur_bb, LIR_RT_CALL, d, id);
      fy->u.rt_op = LIR_RT_FIBER_YIELD;
      fy->a = a0;
      return d;
    }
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
      if (mc.argc == 2) {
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
      in->u.math.may_raise = mc.may_raise;
      return d;
    }
  }

  /* 2b2. Bare Kernel#block_given? / Kernel#iterator? (0 new opcodes). */
  if (rv < 0 && recv_n < 0 && ac == 0 && is_block_given_name(written_nm)) {
    if (b->in_default_expr) return lir_fail(b, "opt-default-blk");
    if (cplan_kernel_block_given_plain(b->c, id, written_nm, b->scope ? b->scope->class_id : -1)) {
      int rvis = SP_VIS_PUBLIC;
      if (cplan_root_closed(b->c, id, &rvis) < 0) {
        if (b->blk_slot_id >= 0) {
          int bv = lir_new_val(b->fn, repr_storage(b->c, TY_PROC));
          lir_emit(b->fn, b->cur_bb, LIR_LOAD_SLOT, bv, id)->u.slot_id = b->blk_slot_id;
          return lir_negate_bool(b, lower_is_nil(b, bv, id), id);
        }
        if (!b->scope || (!b->scope->yields && !b->scope->is_proc_form && !b->scope->is_lowered_yield)) {
          int d = lir_new_val_ty(b, TY_BOOL);
          lir_emit(b->fn, b->cur_bb, LIR_CONST_BOOL, d, id)->u.i = 0;
          return d;
        }
      }
    }
  }

  /* 2b3. TY_PROC#call / () / [] / yield via LIR_PROC_CALL. */
  if (rv >= 0 && b->fn->vals[rv].repr.kind == RK_PTR && b->fn->vals[rv].repr.as_ty == TY_PROC &&
      is_call_or_yield(nm) && cplan_proc_call_builtin(b->c, id, nm, written_nm)) {
    const char *pmsg = is_aref_name(nm) ? "[]" : (written_nm ? written_nm : "call");
    if (lir_val_may_be_nil(b->fn, rv, recv_non_nil)) {
      if (cplan_has_method_missing(b->c, id, comp_core_class(b->c, CORE_NILCLASS), 0))
        return lir_fail(b, "proc-nil-override");
      CplanNilLookup nl = cplan_nil_lookup(b->c, id, pmsg);
      if (nl.mi >= 0)
        return lir_fail(b, "proc-nil-override");
    }
    int src_mi = (b->blk_slot_id >= 0 && b->scope) ? b->scope->idx : -1;
    return lower_proc_call_op(b, id, rv, av, ac, 0, pmsg, src_mi, want_val);
  }

  /* 2c. Bare Kernel#puts / Kernel#p via shared Layer 1 oracle + BuiltinOp.prim. */
  if (rv < 0 && recv_n < 0 && nm &&
      !emit_io_frozen(b->c) &&
      cplan_kernel_io_plain(b->c, id, nm, b->scope->class_id)) {
    const BuiltinOp *krow = bop_kernel_fn_named(nm);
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
        int nl = lir_new_val_ty(b, TY_INT);
        lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, nl, id)->u.i = '\n';
        lower_rt_call(b, LIR_RT_PUTCHAR, -1, nl, -1, -1, id);
      }
      else {
        for (int i = 0; i < ac; i++)
          lower_rt_call(b, LIR_RT_PUTS_POLY, -1, bvals[i], -1, -1, id);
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
      for (int i = 0; i < ac; i++)
        lower_rt_call(b, (i == ac - 1) ? LIR_RT_P_POLY_FLUSH : LIR_RT_P_POLY, -1, bvals[i], -1, -1, id);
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
    if (krow && krow->prim == BP_KERNEL_PRINT && ac >= 1 && !g_cgp.uses_ors) {
      int *bvals = sp_xmalloc(sizeof(int) * (size_t)ac);
      Repr poly_r = repr_storage(b->c, TY_POLY);
      for (int i = 0; i < ac; i++) {
        int v = lower_val_hint(b, av[i], poly_r);
        if (b->failed || lir_terminated(b)) { free(bvals); return -1; }
        bvals[i] = lower_coerce(b, v, poly_r, av[i]);
        if (b->failed) { free(bvals); return -1; }
      }
      for (int i = 0; i < ac; i++)
        lower_rt_call(b, LIR_RT_PRINT_POLY, -1, bvals[i], -1, -1, id);
      free(bvals);
      return want_val ? lower_const_nil_as(b, poly_r, id) : -1;
    }
  }

  /* 2e. Bare Kernel#Integer(x) / Kernel#Float(x) via Layer 1 cplan_kernel_conv_plain. */
  if (rv < 0 && recv_n < 0 && nm && ac == 1) {
    int kckind = 0;
    if (cplan_kernel_conv_plain(b->c, id, nm, b->scope->class_id, ac, &kckind)) {
      int xv = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr xr = b->fn->vals[xv].repr;
      const char *tn = (kckind == 1) ? "Integer" : "Float";
      if (xr.kind == RK_OPT && (xr.as_ty == TY_INT || xr.as_ty == TY_FLOAT)) {
        int is_n = lir_new_val_ty(b, TY_BOOL);
        lir_emit(b->fn, b->cur_bb, LIR_IS_NIL, is_n, id)->a = xv;
        int nil_bb = lir_add_block(b), ok_bb = lir_add_block(b);
        lir_set_branch(b, is_n, nil_bb, ok_bb, id);
        b->cur_bb = nil_bb;
        char mbuf[48];
        snprintf(mbuf, sizeof mbuf, "can't convert nil into %s", tn);
        Repr sr = repr_storage(b->c, TY_STRING);
        sr.handle = 1; sr.may_nil = 0;
        int mv = lir_new_val(b->fn, sr);
        b->fn->vals[mv].non_null = 1;
        LirInst *ms = lir_emit(b->fn, b->cur_bb, LIR_CONST_STR, mv, id);
        ms->u.str.bytes = lir_intern_owned_str(b->fn, mbuf, strlen(mbuf));
        ms->u.str.len = (int)strlen(mbuf);
        ms->u.str.frozen = 0;
        lir_set_raise_cls(b, mv, "TypeError", id);
        b->cur_bb = ok_bb;
        xv = lower_opt_unwrap_kind(b, xv, 0, NULL, id);
        xr = b->fn->vals[xv].repr;
      }
      if (kckind == 1) {
        if (xr.kind == RK_SCALAR && xr.as_ty == TY_INT) return xv;
        if (xr.kind == RK_SCALAR && xr.as_ty == TY_FLOAT) {
          lower_rt_call(b, LIR_RT_FLO_DOMAIN_CK, -1, xv, -1, -1, id);
          return lower_rt_call(b, LIR_RT_FLOAT_FIT_I, lir_new_val_ty(b, TY_INT), xv, -1, -1, id);
        }
        if (xr.kind == RK_PTR && xr.as_ty == TY_STRING && xr.handle)
          return lower_rt_call(b, LIR_RT_STR_TO_I_STRICT, lir_new_val_ty(b, TY_INT), xv, -1, -1, id);
        if (xr.kind == RK_BOXED)
          return lower_rt_call(b, LIR_RT_POLY_INTEGER, lir_new_val_ty(b, TY_INT), xv, -1, -1, id);
      }
      else {
        if (xr.kind == RK_SCALAR && xr.as_ty == TY_FLOAT) return xv;
        if (xr.kind == RK_SCALAR && xr.as_ty == TY_INT) {
          int d = lir_new_val_ty(b, TY_FLOAT);
          lir_emit(b->fn, b->cur_bb, LIR_INT_TO_FLOAT, d, id)->a = xv;
          return d;
        }
        if (xr.kind == RK_PTR && xr.as_ty == TY_STRING && xr.handle)
          return lower_rt_call(b, LIR_RT_STR_TO_F_STRICT, lir_new_val_ty(b, TY_FLOAT), xv, -1, -1, id);
        if (xr.kind == RK_BOXED)
          return lower_rt_call(b, LIR_RT_POLY_FLOAT, lir_new_val_ty(b, TY_FLOAT), xv, -1, -1, id);
      }
      return lir_fail(b, "kconv-arg");
    }
  }

  /* 2d. Bare Kernel#raise (0-arg or 1-arg String) via Layer 1 cplan_kernel_raise_plain. */
  if (rv < 0 && recv_n < 0 && nm && !g_debug &&
      cplan_kernel_raise_plain(b->c, id, nm, b->scope->class_id)) {
    const BuiltinOp *krow = bop_kernel_fn_named(nm);
    if (krow && krow->prim == BP_KERNEL_ABORT) {
      if (ac == 0) {
        LirTerm *t = &b->fn->blocks[b->cur_bb].term;
        t->kind = LIR_TERM_ABORT;
        t->ret_val = -1;
        t->node = id;
        return -1;
      }
      if (ac == 1 && repr_of(b->c, av[0]).as_ty == TY_STRING) {
        int mv = lower_val(b, av[0]);
        if (b->failed || lir_terminated(b)) return -1;
        Repr mr = b->fn->vals[mv].repr;
        if (mr.kind != RK_PTR || mr.as_ty != TY_STRING || !mr.handle) return lir_fail(b, "abort-msg");
        LirTerm *t = &b->fn->blocks[b->cur_bb].term;
        t->kind = LIR_TERM_ABORT;
        t->ret_val = mv;
        t->node = id;
        return -1;
      }
    }
    if (krow && krow->prim == BP_KERNEL_RAISE) {
      if (ac == 0) {
        lir_set_raise(b, -1, id);
        return -1;
      }
      if (ac == 1 && repr_of(b->c, av[0]).as_ty == TY_STRING) {
        int mv = lower_val(b, av[0]);
        if (b->failed || lir_terminated(b)) return -1;
        Repr mr = b->fn->vals[mv].repr;
        if (mr.kind != RK_PTR || mr.as_ty != TY_STRING) return lir_fail(b, "raise-msg");
        lir_set_raise(b, mv, id);
        return -1;
      }
      if (ac == 2 && repr_of(b->c, av[1]).as_ty == TY_STRING) {
        const char *exc_cls = NULL;
        if (cplan_kernel_raise_cls(b->c, id, nm, b->scope->class_id, av[0], &exc_cls)) {
          int mv = lower_val(b, av[1]);
          if (b->failed || lir_terminated(b)) return -1;
          Repr mr = b->fn->vals[mv].repr;
          if (mr.kind != RK_PTR || mr.as_ty != TY_STRING) return lir_fail(b, "raise-msg");
          lir_set_raise_cls(b, mv, exc_cls, id);
          return -1;
        }
      }
    }
  }

  if (rv < 0 && recv_n < 0 && nm) {
    if (b->in_default_expr) {
      if (b->override_self_val >= 0) rv = b->override_self_val;
      else return lir_fail(b, "opt-default-self");
    }
    else if (b->fn->abi.takes_self) {
      Repr sr; int nn = 0;
      if (b->fn->abi.self_kind == SA_SELF_NIL || lir_self_repr(b->c, b->scope, b->fn->abi, &sr, &nn)) {
        rv = lir_lower_self(b, id);
        if (b->failed) return -1;
      }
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
  const BuiltinOp *any_row = (ac == 0 || ac == 1) ? bop_find(BOP_ANY_RECV, written_nm, ac, 0) : NULL;
  if (any_row && any_row->prim == BP_IS_A && ac == 1) {
    CplanIsA isa;
    if (!cplan_is_a(b->c, id, av[0], &isa)) return lir_fail(b, "is-a-plan");
    return lower_is_a(b, id, rv, &isa, recv_non_nil);
  }
  int is_any_pred = any_row && (any_row->prim == BP_NIL_Q || any_row->prim == BP_NOT);
  int is_any_cls = any_row && any_row->prim == BP_CLASS && ac == 0;
  if (is_any_pred && any_row->prim == BP_NIL_Q) {
    if (ty_is_object(rr.as_ty) &&
        class_is_blank_slate(b->c, ty_object_class(rr.as_ty)) &&
        cplan_class_kernel(b->c, ty_object_class(rr.as_ty)) != KERN_HAS)
      return lir_fail(b, "blank-slate");
    if (rr.kind == RK_BOXED && program_has_blank_slate(b->c))
      return lir_fail(b, "blank-slate");
  }
  if (is_any_cls) {
    if (ty_is_object(rr.as_ty) &&
        class_is_blank_slate(b->c, ty_object_class(rr.as_ty)) &&
        cplan_class_kernel(b->c, ty_object_class(rr.as_ty)) != KERN_HAS)
      return lir_fail(b, "blank-slate");
    if (rr.kind == RK_BOXED && program_has_blank_slate(b->c))
      return lir_fail(b, "blank-slate");
  }
  {
    int nil_handled = 0;
    int nil_bi_str = 0;
    if (ac == 0 && rr.kind == RK_PTR && rr.as_ty == TY_STRING) {
      int r0_ac = 0;
      const BuiltinOp *r0 = cplan_builtin_op_row(b->c, id, TY_STRING, written_nm, 0, &r0_ac);
      if (r0 && r0_ac == 0 && (r0->prim == BP_STR_TO_I || r0->prim == BP_TO_S))
        nil_bi_str = 1;
    }
    int nil_bi_arr = 0;
    if (ac == 0 && rr.kind == RK_PTR && ty_is_array(rr.as_ty)) {
      int r0_ac = 0;
      const BuiltinOp *r0 = cplan_builtin_op_row(b->c, id, rr.as_ty, written_nm, 0, &r0_ac);
      if (r0 && r0_ac == 0 && r0->prim == BP_ARR_DUP)
        nil_bi_arr = 1;
    }
    int nil_bi_poly = 0;
    if (rr.kind == RK_BOXED) {
      if (ac == 0) {
        const BuiltinOp *fr = bop_find(BOP_BOXED_FALLBACK, written_nm, 0, 0);
        if (!fr || fr->prim == BP_NONE) fr = bop_find(BOP_POLY_BINOP, written_nm, 0, 0);
        if (fr && (fr->prim == BP_TO_S || fr->prim == BP_POLY_TO_I || fr->prim == BP_POLY_TO_F))
          nil_bi_poly = 1;
      }
      else if (ac == 1) {
        const BuiltinOp *pr = bop_find(BOP_POLY_BINOP, written_nm, 1, 0);
        if (pr && (pr->prim == BP_BAND || pr->prim == BP_BOR || pr->prim == BP_BXOR))
          nil_bi_poly = 1;
      }
    }
    int nil_bi_opt_bit = (ac == 1 && lir_opt_int_bitop_ok(b, id, rv, written_nm));
    int allow_nil_bi = is_any_pred || is_any_cls || is_eq_or_ne(written_nm) || nil_bi_str || nil_bi_arr || nil_bi_poly || nil_bi_opt_bit;
    int nil_res = lower_nil_dispatch_guard(b, id, rv, written_nm, av, ac, want_val, recv_non_nil, allow_nil_bi, &nil_handled);
    if (b->failed || nil_handled) return nil_res;
  }

  /* 4. Universal predicates (`nil?`, `!`, `class`) via BOP_ANY_RECV BuiltinOp rows.
        cplan_user() at step 1 and cplan_nil_lookup() at step 3 already handled
        all user/Object/Kernel/BasicObject/NilClass overrides. */
  if (is_any_pred) {
    if (any_row->prim == BP_NIL_Q) return lower_is_nil(b, rv, id);
    return lir_negate_bool(b, lower_truthy(b, rv, id), id);
  }
  if (is_any_cls) {
    if (comp_reopens_cv_builtin(b->c)) return lir_fail(b, "class-reopen-cv");
    if (rr.kind == RK_PTR && ty_is_object(rr.as_ty)) {
      int cid = ty_object_class(rr.as_ty);
      if (comp_class_is_plain_heap_obj(b->c, cid) && !class_is_builtin_reopen(b->c, cid)) {
        int d = lir_new_val_ty(b, TY_CLASS);
        b->fn->vals[d].non_null = 1;
        LirInst *ci = lir_emit(b->fn, b->cur_bb, LIR_CLASS_OF, d, id);
        ci->a = rv;
        cplan_nil_class_val(b->c, &ci->u.cls_of.nil_cls_id, &ci->u.cls_of.nil_cls_name);
        return d;
      }
    }
    else if (rr.kind == RK_BOXED) {
      int d = lir_new_val_ty(b, TY_CLASS);
      b->fn->vals[d].non_null = 1;
      LirInst *ci = lir_emit(b->fn, b->cur_bb, LIR_CLASS_OF, d, id);
      ci->a = rv;
      return d;
    }
    return lir_fail(b, "class-recv");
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
        if (!aa.has_nilbit && (fr.kind == RK_PTR || fr.as_ty == TY_SYMBOL))
          fr.may_nil = repr_of_ivar(b->c, aa.owner_cid, aa.ivar_idx).may_nil;
        int fid = lir_snapshot_field(b, &aa, fr);
        if (fid < 0) return lir_fail(b, "attr-field");
        if (ac == 0) {
          int d = lir_new_val(b->fn, fr);
          if (fr.kind == RK_PTR && !fr.may_nil && !repr_of(b->c, id).may_nil)
            b->fn->vals[d].non_null = 1;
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
        return want_val ? (lir_is_array_widened(b->fn, rhs, store_v) ? store_v : rhs) : -1;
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

  /* 4c. Boxed TY_POLY 0-arg attr_reader dispatch via Layer 1 cplan_poly_attr_dispatch. */
  if (rr.kind == RK_BOXED && ac == 0) {
    CplanPolyAttr pa;
    if (cplan_poly_attr_dispatch(b->c, id, written_nm, &pa)) {
      Repr arm_fr[32];
      int arm_fid[32];
      for (int i = 0; i < pa.n; i++) {
        CplanAttrAccess *aa = &pa.arms[i].aa;
        Repr fr = aa->has_nilbit ? lir_opt_repr(b->c, aa->slot_ty)
                                 : lir_val_repr(repr_storage(b->c, aa->slot_ty));
        if (!lir_supported_repr(b->c, fr)) return lir_fail(b, "poly-attr-repr");
        if (!aa->has_nilbit && (fr.kind == RK_PTR || fr.as_ty == TY_SYMBOL)) fr.may_nil = 1;
        int fid = lir_snapshot_field(b, aa, fr);
        if (fid < 0) return lir_fail(b, "poly-attr-field");
        arm_fr[i] = fr;
        arm_fid[i] = fid;
      }
      int cid_v = lir_new_val_ty(b, TY_INT);
      LirInst *ci = lir_emit(b->fn, b->cur_bb, LIR_OBJ_CLS_ID, cid_v, id);
      ci->a = rv;
      ci->u.nil_msg = NULL;

      int miss_bb = lir_add_block(b);
      int merge_bb = lir_add_block(b);
      Repr res_r;
      int merge_v = lir_merge_param(b, id, want_val, merge_bb, &res_r);
      if (b->failed) return -1;

      int arm_bb[32];
      LirSwitchCase *cases = sp_xcalloc((size_t)pa.n, sizeof(LirSwitchCase));
      for (int i = 0; i < pa.n; i++) {
        arm_bb[i] = lir_add_block(b);
        cases[i].key = pa.arms[i].cid;
        lir_edge_set(&cases[i].edge, arm_bb[i], NULL, 0);
      }
      LirTerm *st = &b->fn->blocks[b->cur_bb].term;
      st->kind = LIR_TERM_SWITCH;
      st->cond = cid_v;
      st->node = id;
      lir_edge_set(&st->edge, miss_bb, NULL, 0);
      st->cases = cases;
      st->ncases = pa.n;

      for (int i = 0; i < pa.n; i++) {
        b->cur_bb = arm_bb[i];
        Repr orr = lir_val_repr(repr_storage(b->c, ty_object(pa.arms[i].cid)));
        int uv = lir_new_val(b->fn, orr);
        LirInst *un = lir_emit(b->fn, b->cur_bb, LIR_UNBOX, uv, id);
        un->a = rv;
        un->u.unbox.ty = orr.as_ty;
        un->u.unbox.arg_int_chk = 0;
        int fv = lir_new_val(b->fn, arm_fr[i]);
        LirInst *fg = lir_emit(b->fn, b->cur_bb, LIR_OBJ_FIELD_GET, fv, id);
        fg->a = uv;
        fg->u.field.field_id = arm_fid[i];
        fg->u.field.nil_msg = written_nm;
        lir_jmp_merge(b, merge_bb, fv, want_val, res_r, id);
        if (b->failed) return -1;
      }
      b->cur_bb = miss_bb;
      lir_set_raise_nomethod(b, rv, written_nm, id);
      b->cur_bb = merge_bb;
      return merge_v;
    }
  }

  /* 5. Single Layer 1 BuiltinOp row dispatch by written selector (zero name
        chains, zero second table, zero was_at hack, zero << shift-vs-append).
        Desugared Array#first / Array#last rewrite 0-arg calls into 1-arg `[]`
        on Arrays, so retry the desugared selector only on Arrays. */
  int row_ac = 0;
  /* 4d. Boxed TY_POLY 1-arg or 2-arg index read / 2-arg index write via Layer 1. */
  if (rr.kind == RK_BOXED && (ac == 1 || ac == 2)) {
    CplanPolyIndexKind pk = CPI_NONE;
    CplanPolyIndexClass pcls;
    if (cplan_poly_index(b->c, id, &pk, ac == 1 ? &pcls : NULL)) {
      int res = lower_poly_index_call(b, id, rv, av, pk, ac == 1 ? &pcls : NULL);
      if (ac == 1) free(pcls.arms);
      return res;
    }
    CplanPolyAset pa;
    if (ac == 2 && cplan_poly_aset(b->c, id, &pa))
      return lower_poly_aset_call(b, id, rv, av, &pa, want_val);
  }

  TyKind bop_rt = ty_is_obj_array(rr.as_ty) ? BOP_ANY_ARRAY : rr.as_ty;
  const BuiltinOp *row = cplan_builtin_op_row(b->c, id, bop_rt, written_nm, 0, &row_ac);
  if ((!row || row->prim == BP_NONE || row_ac != ac) && rr.kind == RK_BOXED && (ac == 0 || ac == 1)) {
    const BuiltinOp *frow = bop_find(ac == 0 ? BOP_BOXED_FALLBACK : BOP_POLY_BINOP, written_nm, ac, 0);
    if (ac == 0 && (!frow || frow->prim == BP_NONE)) frow = bop_find(BOP_POLY_BINOP, written_nm, 0, 0);
    if (ac == 1 && (!frow || frow->prim == BP_NONE)) frow = bop_find(TY_POLY, written_nm, 1, 0);
    if (frow && frow->prim != BP_NONE) { row = frow; row_ac = ac; }
  }
  if ((!row || row->prim == BP_NONE || row_ac != ac) && ac == 1 &&
      (rr.kind == RK_SCALAR || rr.kind == RK_OPT) &&
      repr_of(b->c, av[0]).kind == RK_BOXED) {
    const BuiltinOp *frow = bop_find(BOP_POLY_BINOP, written_nm, 1, 0);
    if (!frow || frow->prim == BP_NONE) frow = bop_find(TY_POLY, written_nm, 1, 0);
    if (frow && frow->prim != BP_NONE) { row = frow; row_ac = 1; }
  }
  if ((!row || row->prim == BP_NONE || row_ac != ac) && written_nm != nm &&
      (ty_is_array(rr.as_ty) || ty_is_obj_array(rr.as_ty)))
    row = cplan_builtin_op_row(b->c, id, bop_rt, nm, 0, &row_ac);
  if (!row || row->prim == BP_NONE || row_ac != ac) {
    if (rr.kind == RK_BOXED && cplan_poly_call_nomethod(b->c, id, written_nm)) {
      Repr poly_r = repr_storage(b->c, TY_POLY);
      int *bargs = ac > 0 ? sp_xmalloc(sizeof(int) * (size_t)ac) : NULL;
      for (int k = 0; k < ac; k++) {
        int kv = lower_val_hint(b, av[k], poly_r);
        if (b->failed || lir_terminated(b)) { free(bargs); return -1; }
        kv = lower_coerce(b, kv, poly_r, av[k]);
        if (b->failed || lir_terminated(b)) { free(bargs); return -1; }
        bargs[k] = kv;
      }
      LirTerm *nt = &b->fn->blocks[b->cur_bb].term;
      nt->kind = LIR_TERM_RAISE_NOMETHOD;
      nt->ret_val = rv;
      nt->exc_cls = written_nm;
      nt->node = id;
      if (ac > 0) lir_term_set_args(nt, bargs, ac);
      free(bargs);
      return -1;
    }
    char db[96];
    snprintf(db, sizeof db, "%s#%s/%d", ty_name(rr.as_ty), written_nm ? written_nm : "?", ac);
    return lir_fail_d(b, "builtin-row", db);
  }
  return lower_call_builtin_op(b, id, rv, rr, written_nm, row, av, ac, want_val, recv_n, recv_non_nil);
}

/* Lower 2-arg `hash.fetch(key, default)` (no block) via explicit CFG:
   evaluate key & default left-to-right, nil-check receiver, handle nullable
   Int/Float keys on typed Hashes (which miss directly), probe LIR_HASH_HAS_KEY,
   and branch between LIR_HASH_GET (safe even with default_proc) and default. */
static int lower_hash_fetch2_call(LirBuild *b, int id, int rv, const char *written_nm,
                                  const int *av) {
  Repr rr = b->fn->vals[rv].repr;
  if (rr.as_ty == TY_POLY_POLY_HASH && !cplan_poly_hash_fetch_plain(b->c))
    return lir_fail(b, "hash-fetch-poly-eq");
  TyKind kt = ty_hash_key(rr.as_ty), vt = ty_hash_val(rr.as_ty);
  int kv = lower_val(b, av[0]);
  if (b->failed || lir_terminated(b)) return -1;
  int dv = lower_val(b, av[1]);
  if (b->failed || lir_terminated(b)) return -1;
  Repr kr = b->fn->vals[kv].repr;
  int opt_key = 0;
  if (kt == TY_POLY) {
    kv = lower_coerce(b, kv, repr_storage(b->c, TY_POLY), av[0]);
    if (b->failed) return -1;
  }
  else if (lir_hash_key_ok(b->fn, kv, kt)) {
    /* direct match */
  }
  else if ((kt == TY_INT || kt == TY_FLOAT) && kr.kind == RK_OPT && kr.as_ty == kt) {
    opt_key = 1;
  }
  else {
    return lir_fail(b, "hash-fetch-key");
  }
  Repr nr = lir_val_repr(repr_of(b->c, id));
  if (!lir_supported_repr(b->c, nr)) return lir_fail(b, "hash-fetch-ret");
  if (!b->fn->vals[rv].non_null) {
    const BuiltinOp *srow = bop_find(BOP_ANY_HASH, "size", 0, 0);
    if (!srow || srow->prim != BP_HASH_LEN) return lir_fail(b, "hash-fetch-nil");
    emit_lir_call_op(b, id, srow, written_nm, rv, -1, repr_storage(b->c, TY_INT), 0);
    if (b->failed) return -1;
  }
  int probe_bb = b->cur_bb;
  int hit_bb = lir_add_block(b);
  int miss_bb = lir_add_block(b);
  int join_bb = lir_add_block(b);
  int join_v = lir_block_add_param(b->fn, join_bb, nr);
  if (opt_key) {
    int knil = lower_is_nil(b, kv, av[0]);
    probe_bb = lir_add_block(b);
    LirTerm *br = &b->fn->blocks[b->cur_bb].term;
    br->kind = LIR_TERM_BRANCH; br->cond = knil; br->node = id;
    lir_edge_set(&br->edge, miss_bb, NULL, 0);
    lir_edge_set(&br->else_edge, probe_bb, NULL, 0);
    b->cur_bb = probe_bb;
    kv = lower_coerce(b, kv, repr_storage(b->c, kt), av[0]);
    if (b->failed) return -1;
  }
  int hk = lir_new_val_ty(b, TY_BOOL);
  LirInst *hin = lir_emit(b->fn, b->cur_bb, LIR_HASH_HAS_KEY, hk, id);
  hin->a = rv; hin->b = kv; hin->u.nil_msg = written_nm;
  LirTerm *hbr = &b->fn->blocks[b->cur_bb].term;
  hbr->kind = LIR_TERM_BRANCH; hbr->cond = hk; hbr->node = id;
  lir_edge_set(&hbr->edge, hit_bb, NULL, 0);
  lir_edge_set(&hbr->else_edge, miss_bb, NULL, 0);

  b->cur_bb = hit_bb;
  int h_opt = (vt == TY_INT || vt == TY_FLOAT) && (nr.kind == RK_OPT || nr.kind == RK_BOXED);
  Repr hr = lir_bop_result_repr(b->c, id, vt, h_opt, 1);
  int hv = lir_new_val(b->fn, hr);
  LirInst *gin = lir_emit(b->fn, b->cur_bb, LIR_HASH_GET, hv, id);
  gin->a = rv; gin->b = kv; gin->u.get.opt = (unsigned char)h_opt; gin->u.get.nil_msg = written_nm;
  hv = lower_coerce(b, hv, nr, id);
  if (b->failed) return -1;
  lir_set_jmp1(b, join_bb, hv, id);

  b->cur_bb = miss_bb;
  int mv = lower_coerce(b, dv, nr, av[1]);
  if (b->failed) return -1;
  lir_set_jmp1(b, join_bb, mv, id);

  b->cur_bb = join_bb;
  return join_v;
}

static int lower_arr_extreme_call(LirBuild *b, int id, const BuiltinOp *row,
                                  const char *written_nm, int rv, int recv_n,
                                  Repr rr, int ac) {
  if (ac != 0 || rr.kind != RK_PTR || ty_is_ptr_array(rr.as_ty) ||
      nt_ref(b->nt, id, "block") >= 0)
    return lir_fail(b, "arr-extreme-shape");
  if (cplan_builtin_reopened_defines(b->c, "<=>"))
    return lir_fail(b, "arr-extreme-cmp");
  TyKind et = ty_array_elem(rr.as_ty);
  int opt = (et == TY_INT || et == TY_FLOAT);
  Repr ret_r = lir_bop_result_repr(b->c, id, et, opt, 1);
  int d = emit_lir_call_op(b, id, row, written_nm, rv, -1, ret_r, opt);
  if (d >= 0) {
    LirBlock *bb = &b->fn->blocks[b->cur_bb];
    bb->insts[bb->ninsts - 1].u.bop.lit = (unsigned char)cplan_array_lit_plain(b->c, recv_n);
  }
  return d;
}

static int lower_arr_include_call(LirBuild *b, int id, const BuiltinOp *row,
                                  const char *written_nm, int rv, Repr rr,
                                  const int *av, int ac) {
  if (ac != 1 || rr.kind != RK_PTR || ty_is_ptr_array(rr.as_ty) ||
      nt_ref(b->nt, id, "block") >= 0)
    return lir_fail(b, "arr-include-shape");
  if (cplan_builtin_reopened_defines(b->c, "=="))
    return lir_fail(b, "arr-include-eq");
  int bv = lower_val(b, av[0]);
  if (b->failed || lir_terminated(b)) return -1;
  Repr br = b->fn->vals[bv].repr;
  TyKind at = rr.as_ty;
  int typed_ok = ((at == TY_INT_ARRAY && br.as_ty == TY_INT &&
                   (br.kind == RK_SCALAR || br.kind == RK_OPT) && !br.big) ||
                  (at == TY_FLOAT_ARRAY && br.as_ty == TY_FLOAT &&
                   (br.kind == RK_SCALAR || br.kind == RK_OPT)) ||
                  (at == TY_STR_ARRAY && br.kind == RK_PTR && br.as_ty == TY_STRING));
  if (!typed_ok) {
    bv = lower_coerce(b, bv, repr_storage(b->c, TY_POLY), av[0]);
    if (b->failed) return -1;
  }
  return emit_lir_call_op(b, id, row, written_nm, rv, bv, repr_storage(b->c, TY_BOOL), 0);
}

static int lower_range_include_call(LirBuild *b, int id, const BuiltinOp *row,
                                    const char *written_nm, int rv, Repr rr,
                                    const int *av, int ac) {
  if (ac != 1 || rr.kind != RK_STRUCT || rr.as_ty != TY_RANGE ||
      nt_ref(b->nt, id, "block") >= 0)
    return lir_fail(b, "range-inc-shape");
  if (cplan_builtin_reopened_defines(b->c, "<=>"))
    return lir_fail(b, "range-inc-cmp");
  int bv = lower_val(b, av[0]);
  if (b->failed || lir_terminated(b)) return -1;
  Repr br = b->fn->vals[bv].repr;
  if (!(br.kind == RK_SCALAR && br.as_ty == TY_INT && !br.big)) {
    bv = lower_coerce(b, bv, repr_storage(b->c, TY_POLY), av[0]);
    if (b->failed) return -1;
  }
  return emit_lir_call_op(b, id, row, written_nm, rv, bv, repr_storage(b->c, TY_BOOL), 0);
}

static int lower_call_builtin_op(LirBuild *b, int id, int rv, Repr rr, const char *written_nm,
                                 const BuiltinOp *row, const int *av, int ac, int want_val,
                                 int recv_n, int recv_non_nil) {
  LirBinOp binop;
  if (lir_prim_to_binop(row->prim, &binop)) {
    if (ac != 1) return lir_fail(b, "binop-arity");
    if (rr.kind == RK_BOXED) {
      Repr poly_r = repr_storage(b->c, TY_POLY);
      int rhs = lower_val_hint(b, av[0], poly_r);
      if (b->failed || lir_terminated(b)) return -1;
      return lower_poly_binop(b, id, row, written_nm, rv, rhs);
    }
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
    case BP_INT_BIT: {
      if (ac != 1 || rr.as_ty != TY_INT || (rr.kind != RK_SCALAR && rr.kind != RK_OPT))
        return lir_fail(b, "int-bit-shape");
      int idx = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr ir = b->fn->vals[idx].repr;
      if (ir.as_ty != TY_INT || (ir.kind != RK_SCALAR && ir.kind != RK_OPT))
        return lir_fail(b, "int-bit-idx");
      if (rr.kind == RK_OPT) {
        rv = lower_opt_unwrap_recv(b, rv, written_nm, id);
        if (b->failed || rv < 0) return -1;
      }
      if (ir.kind == RK_OPT) {
        idx = lower_opt_unwrap_kind(b, idx, 5, NULL, av[0]);
        if (b->failed || idx < 0) return -1;
      }
      return emit_lir_call_op(b, id, row, written_nm, rv, idx, repr_storage(b->c, TY_INT), 0);
    }
    case BP_STR_GETBYTE: {
      if (ac != 1 || rr.kind != RK_PTR || rr.as_ty != TY_STRING) return lir_fail(b, "str-getbyte-shape");
      int idx = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr ir = b->fn->vals[idx].repr;
      if (ir.as_ty != TY_INT || (ir.kind != RK_SCALAR && ir.kind != RK_OPT))
        return lir_fail(b, "str-getbyte-idx");
      if (ir.kind == RK_OPT) {
        if (lir_check_str_nil_bytesize(b, id, rv, written_nm, "str-getbyte-nil") < 0) return -1;
        idx = lower_opt_unwrap_kind(b, idx, 3, NULL, av[0]);
        if (b->failed) return -1;
      }
      return emit_lir_call_op(b, id, row, written_nm, rv, idx, lir_opt_repr(b->c, TY_INT), 0);
    }
    case BP_STR_SETBYTE: {
      if (ac != 2 || rr.kind != RK_PTR || rr.as_ty != TY_STRING) return lir_fail(b, "str-setbyte-shape");
      int idx = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      int val = lower_val(b, av[1]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr ir = b->fn->vals[idx].repr;
      Repr vr = b->fn->vals[val].repr;
      if (ir.kind != RK_SCALAR || ir.as_ty != TY_INT ||
          vr.kind != RK_SCALAR || vr.as_ty != TY_INT)
        return lir_fail(b, "str-setbyte-arg");
      int d = lir_new_val_ty(b, TY_INT);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_OP, d, id);
      in->u.bop.row = row;
      in->u.bop.nil_msg = written_nm;
      in->a = rv;
      in->b = idx;
      in->c_op = val;
      return d;
    }
    case BP_STR_SUM: {
      if (ac != 0 || rr.kind != RK_PTR || rr.as_ty != TY_STRING) return lir_fail(b, "str-sum-shape");
      Repr nr = repr_of(b->c, id);
      if (nr.as_ty != TY_INT || nr.big || nr.kind != RK_SCALAR) return lir_fail(b, "int-wide");
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, repr_storage(b->c, TY_INT), 0);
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
      Repr ir = b->fn->vals[idx].repr;
      if (ir.as_ty != TY_INT || (ir.kind != RK_SCALAR && ir.kind != RK_OPT))
        return lir_fail(b, "str-slice-idx");
      int len_opt = 0;
      if (ac == 2) {
        Repr lr = b->fn->vals[len].repr;
        if (lr.as_ty != TY_INT || (lr.kind != RK_SCALAR && lr.kind != RK_OPT))
          return lir_fail(b, "str-slice-len");
        len_opt = (lr.kind == RK_OPT);
      }
      if ((ir.kind == RK_OPT || len_opt) &&
          lir_check_str_nil_bytesize(b, id, rv, written_nm, "str-slice-nil") < 0)
        return -1;
      if (ir.kind == RK_OPT) {
        idx = lower_opt_unwrap_kind(b, idx, 3, NULL, av[0]);
        if (b->failed) return -1;
      }
      if (ac == 2 && len_opt) {
        len = lower_opt_unwrap_kind(b, len, 3, NULL, av[1]);
        if (b->failed) return -1;
      }
      Repr ret_r = lir_bop_result_repr(b->c, id, TY_STRING, 0,
                                       (row->flags & (BOPF_MAY_NIL | BOPF_TAKEN_NIL)) != 0);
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
    case BP_STR_START_WITH:
    case BP_STR_END_WITH: {
      if (ac != 1 || rr.kind != RK_PTR || rr.as_ty != TY_STRING) return lir_fail(b, "str-pred-shape");
      int sub = lower_nullable_str_arg(b, av[0], "str-pred-arg");
      if (b->failed || lir_terminated(b)) return -1;
      return emit_lir_call_op(b, id, row, written_nm, rv, sub, repr_storage(b->c, TY_BOOL), 0);
    }
    case BP_STR_DUP: {
      if (ac != 0 || rr.kind != RK_PTR || rr.as_ty != TY_STRING) return lir_fail(b, "str-dup-shape");
      int d = emit_lir_call_op(b, id, row, written_nm, rv, -1, lir_val_repr(repr_storage(b->c, TY_STRING)), 0);
      if (d >= 0) b->fn->vals[d].non_null = 1;
      return d;
    }
    case BP_STR_TO_I: {
      if (ac != 0 || rr.kind != RK_PTR || rr.as_ty != TY_STRING) return lir_fail(b, "str-toi-shape");
      Repr nr = repr_of(b->c, id);
      if (nr.as_ty != TY_INT || nr.big || nr.kind != RK_SCALAR) return lir_fail(b, "int-wide");
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, repr_storage(b->c, TY_INT), 0);
    }
    case BP_STR_MUL: {
      if (ac != 1 || rr.kind != RK_PTR || rr.as_ty != TY_STRING) return lir_fail(b, "str-mul-shape");
      int cnt = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr cr = b->fn->vals[cnt].repr;
      if (cr.kind != RK_SCALAR || cr.as_ty != TY_INT) return lir_fail(b, "str-mul-arg");
      int d = emit_lir_call_op(b, id, row, written_nm, rv, cnt, lir_val_repr(repr_storage(b->c, TY_STRING)), 0);
      if (d >= 0) b->fn->vals[d].non_null = 1;
      return d;
    }
    case BP_STR_SPLIT: {
      if (ac != 1 || rr.kind != RK_PTR || rr.as_ty != TY_STRING) return lir_fail(b, "str-split-shape");
      if (repr_of(b->c, id).as_ty != TY_STR_ARRAY) return lir_fail(b, "str-split-ret");
      int sep = lower_nullable_str_arg(b, av[0], "str-split-arg");
      if (b->failed || lir_terminated(b)) return -1;
      int d = emit_lir_call_op(b, id, row, written_nm, rv, sep, repr_storage(b->c, TY_STR_ARRAY), 0);
      if (d >= 0) b->fn->vals[d].non_null = 1;
      return d;
    }
    case BP_STR_BYTESLICE2: {
      if (ac != 2 || rr.kind != RK_PTR || rr.as_ty != TY_STRING) return lir_fail(b, "str-bslice-shape");
      int pos = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      int len = lower_val(b, av[1]);
      if (b->failed || lir_terminated(b)) return -1;
      if (b->fn->vals[pos].repr.kind != RK_SCALAR || b->fn->vals[pos].repr.as_ty != TY_INT ||
          b->fn->vals[len].repr.kind != RK_SCALAR || b->fn->vals[len].repr.as_ty != TY_INT)
        return lir_fail(b, "str-bslice-arg");
      Repr ret_r = lir_bop_result_repr(b->c, id, TY_STRING, 0,
                                       (row->flags & (BOPF_MAY_NIL | BOPF_TAKEN_NIL)) != 0);
      int d = lir_new_val(b->fn, ret_r);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_OP, d, id);
      in->u.bop.row = row;
      in->u.bop.nil_msg = written_nm;
      in->a = rv;
      in->b = pos;
      in->c_op = len;
      return d;
    }
    case BP_STR_INDEX: {
      if ((ac != 1 && ac != 2) || rr.kind != RK_PTR || rr.as_ty != TY_STRING)
        return lir_fail(b, "str-index-shape");
      if (!repr_of(b->c, id).opt_producer) return lir_fail(b, "str-index-ret");
      int sub = lower_nullable_str_arg(b, av[0], "str-index-arg");
      if (b->failed || lir_terminated(b)) return -1;
      int off = -1;
      if (ac == 2) {
        off = lower_val(b, av[1]);
        if (b->failed || lir_terminated(b)) return -1;
        if (b->fn->vals[off].repr.kind != RK_SCALAR || b->fn->vals[off].repr.as_ty != TY_INT)
          return lir_fail(b, "str-index-off");
      }
      int d = lir_new_val(b->fn, lir_opt_repr(b->c, TY_INT));
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_OP, d, id);
      in->u.bop.row = row;
      in->u.bop.nil_msg = written_nm;
      in->a = rv;
      in->b = sub;
      in->c_op = off;
      return d;
    }
    case BP_STR_FMT: {
      if (ac != 1 || rr.kind != RK_PTR || rr.as_ty != TY_STRING || !rr.handle)
        return lir_fail(b, "str-fmt-shape");
      int fv = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      if (!ty_is_array(b->fn->vals[fv].repr.as_ty) &&
          comp_name_answered_any_side(b->c, "to_ary"))
        return lir_fail(b, "str-fmt-to-ary");
      fv = lower_coerce(b, fv, repr_storage(b->c, TY_POLY), av[0]);
      if (b->failed) return -1;
      int d = emit_lir_call_op(b, id, row, written_nm, rv, fv, lir_val_repr(repr_storage(b->c, TY_STRING)), 0);
      if (d >= 0) b->fn->vals[d].non_null = 1;
      return d;
    }
    case BP_FIBER_RESUME: {
      if (ac != 0 || rr.kind != RK_PTR || rr.as_ty != TY_FIBER)
        return lir_fail(b, "fiber-resume-shape");
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, repr_storage(b->c, TY_POLY), 0);
    }
    case BP_STR_GSUB2: {
      if (ac != 2 || rr.kind != RK_PTR || rr.as_ty != TY_STRING) return lir_fail(b, "str-gsub-shape");
      int pat = lower_nullable_str_arg(b, av[0], "str-gsub-arg");
      if (b->failed || lir_terminated(b)) return -1;
      int rep = lower_nullable_str_arg(b, av[1], "str-gsub-arg");
      if (b->failed || lir_terminated(b)) return -1;
      int d = lir_new_val_ty(b, TY_STRING);
      b->fn->vals[d].non_null = 1;
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_OP, d, id);
      in->u.bop.row = row;
      in->u.bop.nil_msg = written_nm;
      in->a = rv;
      in->b = pat;
      in->c_op = rep;
      return d;
    }
    case BP_POLY_TO_I:
    case BP_POLY_TO_F: {
      int is_f = (row->prim == BP_POLY_TO_F);
      if (ac != 0 || rr.kind != RK_BOXED) return lir_fail(b, "poly-to-num-shape");
      if (!cplan_poly_to_num_plain(b->c, id, is_f)) return lir_fail(b, "poly-to-num");
      int d = lir_new_val_ty(b, is_f ? TY_FLOAT : TY_INT);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_OP, d, id);
      in->u.bop.row = row;
      in->u.bop.nil_msg = written_nm;
      in->a = rv;
      return d;
    }
    case BP_POLY_TILDE: {
      if (ac != 0 || rr.kind != RK_BOXED) return lir_fail(b, "poly-tilde-shape");
      if (!cplan_poly_tilde_plain(b->c, id)) return lir_fail(b, "poly-tilde");
      int d = lir_new_val(b->fn, repr_storage(b->c, TY_POLY));
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_OP, d, id);
      in->u.bop.row = row;
      in->u.bop.nil_msg = written_nm;
      in->a = rv;
      return d;
    }
    case BP_POLY_ABS: {
      if (ac != 0 || rr.kind != RK_BOXED) return lir_fail(b, "poly-abs-shape");
      if (!cplan_poly_abs_plain(b->c, id, row->name)) return lir_fail(b, "poly-abs");
      int d = lir_new_val(b->fn, repr_storage(b->c, TY_POLY));
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_OP, d, id);
      in->u.bop.row = row;
      in->u.bop.nil_msg = written_nm;
      in->a = rv;
      return d;
    }
    case BP_TO_S: {
      if (ac != 0) return lir_fail(b, "to-s-arity");
      if (rr.kind == RK_BOXED) {
        if (!cplan_poly_to_s_plain(b->c, id)) return lir_fail(b, "poly-to-s");
        int d = lir_new_val_ty(b, TY_STRING);
        b->fn->vals[d].non_null = 1;
        LirInst *ts = lir_emit(b->fn, b->cur_bb, LIR_TO_S, d, id);
        ts->a = rv;
        ts->u.i = 1;
        return d;
      }
      if (rr.kind == RK_PTR && rr.as_ty == TY_STRING) {
        if (!lir_val_may_be_nil(b->fn, rv, recv_non_nil)) return rv;
        int is_n = lower_is_nil(b, rv, id);
        int nil_bb = lir_add_block(b);
        int ok_bb = lir_add_block(b);
        int merge_bb = lir_add_block(b);
        Repr sr = lir_val_repr(repr_storage(b->c, TY_STRING));
        sr.may_nil = 1;
        int mv = lir_block_add_param(b->fn, merge_bb, sr);
        lir_set_branch(b, is_n, nil_bb, ok_bb, id);
        b->cur_bb = nil_bb;
        int es = lir_new_val_ty(b, TY_STRING);
        b->fn->vals[es].non_null = 1;
        LirInst *cs = lir_emit(b->fn, b->cur_bb, LIR_CONST_STR, es, id);
        cs->u.str.bytes = "";
        cs->u.str.len = 0;
        cs->u.str.frozen = 1;
        lir_set_jmp1(b, merge_bb, es, id);
        b->cur_bb = ok_bb;
        lir_set_jmp1(b, merge_bb, rv, id);
        b->cur_bb = merge_bb;
        return mv;
      }
      if ((rr.kind == RK_SCALAR && (rr.as_ty == TY_INT || rr.as_ty == TY_FLOAT)) ||
          (rr.kind == RK_STRUCT && rr.as_ty == TY_CLASS)) {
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
      if (rhr.kind == RK_BOXED) {
        LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_STR_APPEND, -1, id);
        in->a = rv;
        in->b = rhs;
        in->u.str_append_allow_nil = 3;
        return rv;
      }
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
      if (ty_is_prim_array(row->result) && repr_of(b->c, id).as_ty != row->result)
        return lir_fail(b, "zero-ret-widen");
      Repr ret_r = lir_bop_result_repr(b->c, id, row->result, 0,
                                       (row->flags & (BOPF_MAY_NIL | BOPF_TAKEN_NIL)) != 0);
      if (!lir_supported_repr(b->c, ret_r)) return lir_fail(b, "zero-ret");
      int d = emit_lir_call_op(b, id, row, written_nm, v, -1, ret_r, 0);
      if (d >= 0 && !(row->flags & BOPF_MAY_NIL) &&
          (row->result == TY_STRING || row->result == TY_SYMBOL || ty_is_array(row->result)))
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
      Repr res_r = lir_bop_result_repr(b->c, id, et, opt,
                                       (row->flags & (BOPF_MAY_NIL | BOPF_TAKEN_NIL)) != 0);
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, res_r, (unsigned char)opt);
    }
    case BP_ARR_GET: {
      if (ac != 1 || rr.kind != RK_PTR) return lir_fail(b, "arr-get-shape");
      int iv = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr ir = b->fn->vals[iv].repr;
      TyKind et = ty_array_elem(rr.as_ty);
      Repr nr = repr_of(b->c, id);
      int idx_boxed = (ir.kind == RK_BOXED);
      if (idx_boxed) {
        if (rr.as_ty == TY_POLY_ARRAY && nr.kind == RK_BOXED &&
            cplan_poly_array_boxed_get(b->c, id)) {
          int rb = lower_coerce(b, rv, repr_storage(b->c, TY_POLY), id);
          if (b->failed) return -1;
          int d = lir_new_val(b->fn, repr_storage(b->c, TY_POLY));
          LirInst *pi = lir_emit(b->fn, b->cur_bb, LIR_RT_CALL, d, id);
          pi->u.rt_op = LIR_RT_POLY_IDX_POLY;
          pi->a = rb;
          pi->b = iv;
          return d;
        }
        if (index_may_be_range(b->c, av[0]) ||
            (ty_is_array(nr.as_ty) && !ty_is_array(et)) ||
            (et != TY_POLY && nr.kind == RK_BOXED))
          return lir_fail(b, "arr-idx");
      }
      else if (ir.as_ty != TY_INT || (ir.kind != RK_SCALAR && ir.kind != RK_OPT))
        return lir_fail(b, "arr-idx");
      if (ir.kind == RK_OPT || idx_boxed) {
        /* Preserve Ruby error order: nil receiver raises NoMethodError before index TypeError. */
        if (!b->fn->vals[rv].non_null) {
          const BuiltinOp *srow = bop_find(BOP_ANY_ARRAY, "size", 0, 0);
          if (!srow || srow->prim != BP_ARR_LEN) return lir_fail(b, "arr-idx");
          emit_lir_call_op(b, id, srow, written_nm, rv, -1, repr_storage(b->c, TY_INT), 0);
          if (b->failed) return -1;
        }
        if (idx_boxed) {
          int uid = lir_new_val_ty(b, TY_INT);
          LirInst *un = lir_emit(b->fn, b->cur_bb, LIR_UNBOX, uid, av[0]);
          un->a = iv;
          un->u.unbox.ty = TY_INT;
          un->u.unbox.arg_int_chk = 1;
          iv = uid;
        }
        else {
          iv = lower_opt_unwrap_kind(b, iv, 3, NULL, av[0]);
          if (b->failed) return -1;
        }
      }
      int opt = (et == TY_INT || et == TY_FLOAT) && nr.opt_producer;
      Repr res_r = lir_bop_result_repr(b->c, id, et, opt,
                                       (row->flags & (BOPF_MAY_NIL | BOPF_TAKEN_NIL)) != 0);
      int d = lir_new_val(b->fn, res_r);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_ARRAY_GET, d, id);
      in->a = rv; in->b = iv;
      in->u.get.opt = (unsigned char)opt;
      in->u.get.nil_msg = written_nm;
      return d;
    }
    case BP_ARR_SET: {
      if (ac == 3 && rr.kind == RK_PTR &&
          (rr.as_ty == TY_INT_ARRAY || rr.as_ty == TY_POLY_ARRAY)) {
        int sv = lower_val(b, av[0]);
        if (b->failed || lir_terminated(b)) return -1;
        int lv = lower_val(b, av[1]);
        if (b->failed || lir_terminated(b)) return -1;
        int vv = lower_val(b, av[2]);
        if (b->failed || lir_terminated(b)) return -1;
        Repr sr = b->fn->vals[sv].repr, lr = b->fn->vals[lv].repr, vr = b->fn->vals[vv].repr;
        if (sr.as_ty != TY_INT || sr.kind != RK_SCALAR || lr.as_ty != TY_INT || lr.kind != RK_SCALAR)
          return lir_fail(b, "arr-set-shape");
        if (!ty_is_array(vr.as_ty) && comp_name_answered_any_side(b->c, "to_ary"))
          return lir_fail(b, "arr-splice-to-ary");
        int vbx = lower_coerce(b, vv, repr_storage(b->c, TY_POLY), av[2]);
        if (b->failed) return -1;
        LirInst *sp = lir_emit(b->fn, b->cur_bb, LIR_RT_CALL, -1, id);
        sp->u.rt_op = (rr.as_ty == TY_POLY_ARRAY) ? LIR_RT_POLY_ARR_SPLICE : LIR_RT_INT_ARR_SPLICE;
        sp->a = rv; sp->b = sv; sp->c_op = lv;
        lir_inst_set_args(sp, &vbx, 1);
        return vv;
      }
      if (ac != 2 || rr.kind != RK_PTR) return lir_fail(b, "arr-set-shape");
      int iv = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      TyKind et = ty_array_elem(rr.as_ty);
      int vv = lower_val_hint(b, av[1], lir_val_repr(repr_storage(b->c, et)));
      if (b->failed || lir_terminated(b)) return -1;
      Repr ir = b->fn->vals[iv].repr;
      int boxed_idx_ok = (ir.kind == RK_BOXED && !ty_is_ptr_array(rr.as_ty) &&
                          !index_may_be_range(b->c, av[0]));
      if (!boxed_idx_ok &&
          (ir.as_ty != TY_INT ||
           !(ir.kind == RK_SCALAR || (ir.kind == RK_OPT && !ty_is_ptr_array(rr.as_ty)))))
        return lir_fail(b, "arr-idx");
      int sv = (rr.as_ty == TY_INT_ARRAY && b->fn->vals[vv].repr.kind == RK_BOXED)
               ? vv : lir_coerce_elem(b, vv, et, av[1]);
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
    case BP_ARR_CLEAR:
      if (ac != 0 || rr.kind != RK_PTR) return lir_fail(b, "arr-clear-shape");
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, rr, 0);
    case BP_ARR_ROTATE_BANG: {
      if ((ac != 0 && ac != 1) || rr.kind != RK_PTR) return lir_fail(b, "arr-rotate-shape");
      int nv = -1;
      if (ac == 0) {
        nv = lir_new_val_ty(b, TY_INT);
        lir_emit(b->fn, b->cur_bb, LIR_CONST_INT, nv, id)->u.i = 1;
      }
      else {
        nv = lower_val_hint(b, av[0], repr_storage(b->c, TY_INT));
        if (b->failed || lir_terminated(b)) return -1;
        Repr nr = b->fn->vals[nv].repr;
        if (nr.as_ty != TY_INT || nr.kind != RK_SCALAR) return lir_fail(b, "arr-rotate-arg");
      }
      return emit_lir_call_op(b, id, row, written_nm, rv, nv, rr, 0);
    }
    case BP_ARR_FILL: {
      if (ac != 1 || rr.kind != RK_PTR || ty_is_ptr_array(rr.as_ty) || nt_ref(b->nt, id, "block") >= 0)
        return lir_fail(b, "arr-fill-shape");
      TyKind et = ty_array_elem(rr.as_ty);
      int vv = lower_val_hint(b, av[0], lir_val_repr(repr_storage(b->c, et)));
      if (b->failed || lir_terminated(b)) return -1;
      Repr vr = b->fn->vals[vv].repr;
      if ((et == TY_INT || et == TY_FLOAT) && vr.kind != RK_SCALAR)
        return lir_fail(b, "arr-fill-val");
      vv = lir_coerce_elem(b, vv, et, av[0]);
      if (b->failed) return -1;
      return emit_lir_call_op(b, id, row, written_nm, rv, vv, rr, 0);
    }
    case BP_ARR_MUL: {
      if (ac != 1 || rr.kind != RK_PTR || ty_is_ptr_array(rr.as_ty))
        return lir_fail(b, "arr-mul-shape");
      int nv = lower_val_hint(b, av[0], repr_storage(b->c, TY_INT));
      if (b->failed || lir_terminated(b)) return -1;
      Repr nr = b->fn->vals[nv].repr;
      if (nr.as_ty != TY_INT || nr.kind != RK_SCALAR) return lir_fail(b, "arr-mul-arg");
      int d = emit_lir_call_op(b, id, row, written_nm, rv, nv, rr, 0);
      if (d >= 0) b->fn->vals[d].non_null = 1;
      return d;
    }
    case BP_ARR_JOIN: {
      if ((ac != 0 && ac != 1) || rr.kind != RK_PTR || ty_is_ptr_array(rr.as_ty))
        return lir_fail(b, "arr-join-shape");
      if ((rr.as_ty == TY_INT_ARRAY || rr.as_ty == TY_FLOAT_ARRAY) && builtin_display_any(b->c))
        return lir_fail(b, "arr-join-display");
      int sv = -1;
      if (ac == 1) {
        sv = lower_val_hint(b, av[0], lir_val_repr(repr_storage(b->c, TY_STRING)));
        if (b->failed || lir_terminated(b)) return -1;
        Repr sr = b->fn->vals[sv].repr;
        if (sr.as_ty == TY_NIL) sv = -1;
        else if (sr.kind != RK_PTR || sr.as_ty != TY_STRING || !sr.handle)
          return lir_fail(b, "arr-join-sep");
      }
      int d = emit_lir_call_op(b, id, row, written_nm, rv, sv, lir_val_repr(repr_storage(b->c, TY_STRING)), 0);
      if (d >= 0) b->fn->vals[d].non_null = 1;
      return d;
    }
    case BP_ARR_CONCAT: {
      if (ac != 1 || rr.kind != RK_PTR || ty_is_ptr_array(rr.as_ty))
        return lir_fail(b, "arr-concat-shape");
      int ov = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr orr = b->fn->vals[ov].repr;
      if (orr.kind != RK_PTR || orr.as_ty != rr.as_ty) return lir_fail(b, "arr-concat-arg");
      return emit_lir_call_op(b, id, row, written_nm, rv, ov, rr, 0);
    }
    case BP_ARR_SLICE_BANG2: {
      if (ac != 2 || rr.kind != RK_PTR || ty_is_ptr_array(rr.as_ty) || rr.as_ty == TY_POLY_ARRAY)
        return lir_fail(b, "arr-sliceb-shape");
      int fv = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      int lv = lower_val(b, av[1]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr fr = b->fn->vals[fv].repr, lr = b->fn->vals[lv].repr;
      if (fr.kind != RK_SCALAR || fr.as_ty != TY_INT || lr.kind != RK_SCALAR || lr.as_ty != TY_INT)
        return lir_fail(b, "arr-sliceb-arg");
      Repr res_r = lir_bop_result_repr(b->c, id, rr.as_ty, 0,
                                       (row->flags & (BOPF_MAY_NIL | BOPF_TAKEN_NIL)) != 0);
      int d = lir_new_val(b->fn, res_r);
      LirInst *in = lir_emit(b->fn, b->cur_bb, LIR_CALL_OP, d, id);
      in->u.bop.row = row;
      in->u.bop.nil_msg = written_nm;
      in->a = rv;
      in->b = fv;
      in->c_op = lv;
      return d;
    }
    case BP_ARR_DUP: {
      if (ac != 0 || rr.kind != RK_PTR || !ty_is_array(rr.as_ty))
        return lir_fail(b, "arr-dup-shape");
      int may_nil = lir_val_may_be_nil(b->fn, rv, recv_non_nil);
      Repr dr = lir_bop_result_repr(b->c, id, rr.as_ty, 0, may_nil);
      int d = emit_lir_call_op(b, id, row, written_nm, rv, -1, dr, 0);
      if (d >= 0 && !may_nil) b->fn->vals[d].non_null = 1;
      return d;
    }
    case BP_ARR_REVERSE_BANG: {
      if (ac != 0 || rr.kind != RK_PTR || !ty_is_array(rr.as_ty) ||
          ty_is_ptr_array(rr.as_ty))
        return lir_fail(b, "arr-revb-shape");
      int d = emit_lir_call_op(b, id, row, written_nm, rv, -1, lir_val_repr(repr_storage(b->c, rr.as_ty)), 0);
      if (d >= 0) b->fn->vals[d].non_null = 1;
      return d;
    }
    case BP_ARR_POP:
    case BP_ARR_SHIFT: {
      if (ac != 0 || rr.kind != RK_PTR || !ty_is_array(rr.as_ty) ||
          ty_is_ptr_array(rr.as_ty))
        return lir_fail(b, "arr-pop-shape");
      TyKind et = ty_array_elem(rr.as_ty);
      Repr dr = lir_bop_result_repr(b->c, id, et, et == TY_INT || et == TY_FLOAT,
                                    (row->flags & (BOPF_MAY_NIL | BOPF_TAKEN_NIL)) != 0);
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, dr, 0);
    }
    case BP_ARR_EQ:
    case BP_ARR_NE: {
      if (ac != 1 || rr.kind != RK_PTR || !ty_is_array(rr.as_ty) ||
          ty_is_ptr_array(rr.as_ty))
        return lir_fail(b, "arr-eq-shape");
      if (row->prim == BP_ARR_NE && lir_implied_has_user(b->c, id, id, rr.as_ty, "=="))
        return lir_fail(b, "arr-ne-eq-override");
      if (cplan_nil_lookup(b->c, id, "==").mi >= 0 ||
          cplan_nil_builtin_altered(b->c, id, "=="))
        return lir_fail(b, "arr-eq-nil-override");
      TyKind et = ty_array_elem(rr.as_ty);
      if (et != TY_POLY && lir_implied_has_user(b->c, id, id, et, "=="))
        return lir_fail(b, "arr-eq-elem-override");
      int rhs = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr rhr = b->fn->vals[rhs].repr;
      if (rhr.as_ty == TY_NIL) {
        int is_nil = lower_is_nil(b, rv, id);
        return (row->prim == BP_ARR_NE) ? lir_negate_bool(b, is_nil, id) : is_nil;
      }
      if (rhr.kind != RK_PTR || rhr.as_ty != rr.as_ty)
        return lir_fail(b, "arr-eq-rhs");
      return emit_lir_call_op(b, id, row, written_nm, rv, rhs, repr_storage(b->c, TY_BOOL), 0);
    }
    case BP_ARR_MIN:
    case BP_ARR_MAX:
      return lower_arr_extreme_call(b, id, row, written_nm, rv, recv_n, rr, ac);
    case BP_ARR_INCLUDE:
      return lower_arr_include_call(b, id, row, written_nm, rv, rr, av, ac);

    case BP_HASH_LEN:
      if (ac != 0 || rr.kind != RK_PTR) return lir_fail(b, "hash-len-shape");
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, repr_storage(b->c, TY_INT), 0);
    case BP_HASH_EMPTY:
      if (ac != 0 || rr.kind != RK_PTR) return lir_fail(b, "hash-empty-shape");
      return emit_lir_call_op(b, id, row, written_nm, rv, -1, repr_storage(b->c, TY_BOOL), 0);
    case BP_HASH_GET: {
      if (ac != 1 || rr.kind != RK_PTR) return lir_fail(b, "hash-get-shape");
      if (recv_n >= 0 && !cplan_hash_no_default_block(b->c, recv_n)) return lir_fail(b, "hash-default-block");
      TyKind kt = ty_hash_key(rr.as_ty), vt = ty_hash_val(rr.as_ty);
      int kv = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      if (!lir_hash_key_ok(b->fn, kv, kt)) return lir_fail(b, "hash-key");
      if (kt == TY_POLY) kv = lower_coerce(b, kv, repr_storage(b->c, TY_POLY), av[0]);
      if (b->failed) return -1;
      Repr nr = repr_of(b->c, id);
      int opt = (vt == TY_INT || vt == TY_FLOAT) && nr.opt_producer;
      Repr res_r = lir_bop_result_repr(b->c, id, vt, opt,
                                       (row->flags & (BOPF_MAY_NIL | BOPF_TAKEN_NIL)) != 0);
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
    case BP_HASH_KEYS: {
      if (ac != 0 || rr.kind != RK_PTR || !ty_is_hash(rr.as_ty) || rr.as_ty == TY_SYM_POLY_HASH)
        return lir_fail(b, "hash-keys-shape");
      TyKind kt = ty_hash_key(rr.as_ty);
      TyKind dt = kt == TY_STRING ? TY_STR_ARRAY : kt == TY_INT ? TY_INT_ARRAY : TY_POLY_ARRAY;
      int d = emit_lir_call_op(b, id, row, written_nm, rv, -1, lir_val_repr(repr_storage(b->c, dt)), 0);
      if (d >= 0) b->fn->vals[d].non_null = 1;
      return d;
    }
    case BP_HASH_DELETE: {
      if (ac != 1 || rr.kind != RK_PTR || !ty_is_hash(rr.as_ty))
        return lir_fail(b, "hash-delete-shape");
      TyKind kt = ty_hash_key(rr.as_ty);
      TyKind vt = ty_hash_val(rr.as_ty);
      int kv = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      if (!lir_hash_key_ok(b->fn, kv, kt)) return lir_fail(b, "hash-key");
      if (kt == TY_POLY) kv = lower_coerce(b, kv, repr_storage(b->c, TY_POLY), av[0]);
      if (b->failed) return -1;
      Repr ret_r = lir_bop_result_repr(b->c, id, vt, vt == TY_INT,
                                       (row->flags & (BOPF_MAY_NIL | BOPF_TAKEN_NIL)) != 0);
      return emit_lir_call_op(b, id, row, written_nm, rv, kv, ret_r, 0);
    }
    case BP_HASH_FETCH:
      if (ac != 2 || rr.kind != RK_PTR || !ty_is_hash(rr.as_ty) ||
          nt_ref(b->nt, id, "block") >= 0)
        return lir_fail(b, "hash-fetch-shape");
      return lower_hash_fetch2_call(b, id, rv, written_nm, av);
    case BP_RANGE_TO_A: {
      if (ac != 0 || rr.kind != RK_STRUCT || rr.as_ty != TY_RANGE)
        return lir_fail(b, "range-toa-shape");
      if (cplan_range_each(b->c, id) != RANGE_EACH_NATIVE || nt_int(b->nt, id, "to_set", 0) ||
          repr_of(b->c, id).as_ty != TY_INT_ARRAY)
        return lir_fail(b, "range-toa");
      int d = emit_lir_call_op(b, id, row, written_nm, rv, -1, lir_val_repr(repr_storage(b->c, TY_INT_ARRAY)), 0);
      if (d >= 0) b->fn->vals[d].non_null = 1;
      return d;
    }
    case BP_RANGE_INCLUDE:
      return lower_range_include_call(b, id, row, written_nm, rv, rr, av, ac);
    case BP_POW: {
      if (ac != 1 || g_promote_mode) return lir_fail(b, "pow-mode");
      if (rr.kind != RK_SCALAR || rr.big) return lir_fail(b, "pow-recv");
      Repr nr = repr_of(b->c, id);
      if (nr.kind != RK_SCALAR || nr.big) return lir_fail(b, "pow-ret");
      int bv = lower_val(b, av[0]);
      if (b->failed || lir_terminated(b)) return -1;
      Repr br = b->fn->vals[bv].repr;
      if (br.kind != RK_SCALAR || br.big || (br.as_ty != TY_INT && br.as_ty != TY_FLOAT))
        return lir_fail(b, "pow-arg");
      if (rr.as_ty == TY_INT && br.as_ty == TY_INT) {
        if (nr.as_ty != TY_INT) return lir_fail(b, "pow-ret");
        if (comp_pow_signed(b->c, id)) return lir_fail(b, "pow-signed");
        int en = av[0];
        while (en >= 0 && nt_kind(b->nt, en) == NK_ParenthesesNode) {
          int bd = nt_ref(b->nt, en, "body");
          if (bd < 0 || nt_kind(b->nt, bd) != NK_StatementsNode) { en = -1; break; }
          int sn = 0;
          const int *sb = nt_arr(b->nt, bd, "body", &sn);
          en = (sb && sn == 1) ? sb[0] : -1;
        }
        if (en >= 0 && nt_kind(b->nt, en) == NK_IntegerNode && !nt_str(b->nt, en, "bigval") &&
            nt_int(b->nt, en, "value", 0) < 0)
          return lir_fail(b, "pow-neg-lit");
        return emit_lir_call_op(b, id, row, written_nm, rv, bv, repr_storage(b->c, TY_INT), 0);
      }
      if ((rr.as_ty == TY_INT || rr.as_ty == TY_FLOAT) && nr.as_ty == TY_FLOAT) {
        if (br.as_ty == TY_INT) {
          bv = lower_coerce(b, bv, repr_storage(b->c, TY_FLOAT), av[0]);
          if (b->failed) return -1;
        }
        return emit_lir_call_op(b, id, row, written_nm, rv, bv, repr_storage(b->c, TY_FLOAT), 0);
      }
      return lir_fail(b, "pow-shape");
    }
    default:
      return lir_fail(b, "builtin-prim");
  }
}

