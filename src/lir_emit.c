/* lir_emit.c -- Linear, mechanical LIR -> C emitter.
   Zero g_pre hoisting, zero GNU statement expressions, zero speculative
   backtracking, and zero hand-written GC-rooting heuristics: every virtual
   temp with val.needs_root == 1 (derived by lir_compute_gc_roots) is rooted
   once at function entry, where gc_frame_build_with_context folds it into the
   function's _gcf frame. See docs/internals/lir-design.md. */
#include "codegen_internal.h"
#include "call_plan.h"
#include "lir.h"
#include <assert.h>
#include <limits.h>
#include <math.h>

static void emit_lir_val_zero(Compiler *c, const LirVal *v, Buf *b) {
  if (v->rk == RK_BOXED || v->ty == TY_POLY || v->ty == TY_NIL) { buf_puts(b, "sp_box_nil()"); return; }
  if (v->rk == RK_OPT) { buf_puts(b, oint_nil(v->ty)); return; }
  if (v->ty == TY_INT) { buf_puts(b, "0LL"); return; }
  if (v->ty == TY_FLOAT) { buf_puts(b, "0.0"); return; }
  if (v->ty == TY_BOOL) { buf_puts(b, "false"); return; }
  if (v->ty == TY_SYMBOL) { buf_puts(b, "0"); return; }
  if (v->ty == TY_STRING && v->handle) { buf_puts(b, "NULL"); return; }
  buf_puts(b, default_value_from_compiler(c, v->ty));
}

static void emit_lir_val_ctype(Compiler *c, const LirVal *v, Buf *b) {
  if (v->rk == RK_BOXED || v->ty == TY_POLY || v->ty == TY_NIL) { buf_puts(b, "sp_RbVal"); return; }
  if (v->rk == RK_OPT) { buf_puts(b, oint_ctype(v->ty)); return; }
  if (v->ty == TY_STRING && v->handle) { buf_puts(b, "sp_String *"); return; }
  emit_ctype_h(c, v->ty, v->handle, b);
}

static const char *lir_vref(const LirFunc *fn, int vid, int base, char *buf, size_t cap) {
  assert(vid >= 0 && vid < fn->nvals);
  const LirVal *v = &fn->vals[vid];
  if (v->alias_name) {
    if (v->alias_local) snprintf(buf, cap, "lv_%s", v->alias_name);
    else snprintf(buf, cap, "%s", v->alias_name);
    return buf;
  }
  snprintf(buf, cap, "_t%d", base + vid);
  return buf;
}

static void emit_lir_arg_as(Compiler *c, const LirFunc *fn, int vid, int base, TyKind want_ty, int want_handle, Buf *b) {
  const LirVal *v = &fn->vals[vid];
  char ref[256];
  lir_vref(fn, vid, base, ref, sizeof ref);
  if (want_ty == TY_STRING && !want_handle && v->ty == TY_STRING && v->handle) {
    buf_printf(b, "SP_STR_B(%s)", ref);
    return;
  }
  if (want_ty == TY_STRING && want_handle && v->ty == TY_STRING && !v->handle) {
    buf_printf(b, "SP_STR_HDL(%s)", ref);
    return;
  }
  buf_puts(b, ref);
  (void)c;
}

static void emit_lir_inst(Compiler *c, const LirFunc *fn, const LirInst *in, int base, Buf *b) {
  const LirVal *dv = in->dst >= 0 ? &fn->vals[in->dst] : NULL;
  const LirVal *av = in->a >= 0 ? &fn->vals[in->a] : NULL;
  const LirVal *bv = in->b >= 0 ? &fn->vals[in->b] : NULL;
  char rd[256] = "", ra[256] = "", rb[256] = "", rc[256] = "";
  if (in->dst >= 0) lir_vref(fn, in->dst, base, rd, sizeof rd);
  if (in->a >= 0) lir_vref(fn, in->a, base, ra, sizeof ra);
  if (in->b >= 0) lir_vref(fn, in->b, base, rb, sizeof rb);
  if (in->c_op >= 0) lir_vref(fn, in->c_op, base, rc, sizeof rc);

  if ((in->op == LIR_LOAD_SELF || in->op == LIR_LOAD_LOCAL) && dv && dv->alias_name)
    return;
  if (in->op == LIR_LOOP_POLL) {
    emit_loop_polls(c, in->node, b, 1, 1, 1, 0);
    return;
  }

  if (in->node >= 0) emit_line_directive(c, in->node, b);
  buf_puts(b, "  ");
  switch (in->op) {
    case LIR_NOP:
    case LIR_LOOP_POLL:
      buf_puts(b, ";\n");
      return;
    case LIR_MOV:
      buf_printf(b, "%s = %s;\n", rd, ra);
      return;
    case LIR_CONST_INT:
      if (in->imm_i == LLONG_MIN)
        buf_printf(b, "%s = (-9223372036854775807LL - 1);\n", rd);
      else
        buf_printf(b, "%s = %lldLL;\n", rd, in->imm_i);
      return;
    case LIR_CONST_FLOAT:
      if (isnan(in->imm_f)) buf_printf(b, "%s = NAN;\n", rd);
      else if (isinf(in->imm_f)) buf_printf(b, "%s = %sINFINITY;\n", rd, in->imm_f < 0 ? "-" : "");
      else if (in->imm_f == 0.0) buf_printf(b, "%s = %s0.0;\n", rd, signbit(in->imm_f) ? "-" : "");
      else buf_printf(b, "%s = %.17g;\n", rd, in->imm_f);
      return;
    case LIR_CONST_BOOL:
      buf_printf(b, "%s = %s;\n", rd, in->imm_i ? "true" : "false");
      return;
    case LIR_CONST_NIL:
      buf_printf(b, "%s = ", rd);
      emit_lir_val_zero(c, dv, b);
      buf_puts(b, ";\n");
      return;
    case LIR_CONST_STR: {
      /* Frozen literals emit a static 0xf1 header+bytes object shared via
         sp_String_new_shared; unfrozen literals allocate a fresh mutable handle. */
      const char *s = in->imm_s ? in->imm_s : "";
      buf_printf(b, "%s = %s(", rd, in->aux_flag ? "sp_String_new_shared" : "sp_String_new_unfrozen");
      emit_str_literal_n(b, s, strlen(s), in->aux_flag != 0);
      buf_puts(b, ");\n");
      return;
    }
    case LIR_CONST_SYM:
      buf_printf(b, "%s = (sp_sym)%lld;\n", rd, in->imm_i);
      return;
    case LIR_LOAD_SELF:
      buf_printf(b, "%s = self;\n", rd);
      return;
    case LIR_LOAD_LOCAL:
      buf_printf(b, "%s = lv_%s;\n", rd, in->imm_s);
      return;
    case LIR_STORE_LOCAL:
      buf_printf(b, "lv_%s = %s;\n", in->imm_s, ra);
      return;
    case LIR_LOAD_IVAR:
      buf_printf(b, "%s = self->iv_%s;\n", rd, iv_c(in->imm_s + 1));
      return;
    case LIR_STORE_IVAR:
      emit_frozen_obj_guard(c, fn->scope->class_id, "self", b);
      buf_printf(b, "self->iv_%s = %s;\n", iv_c(in->imm_s + 1), ra);
      return;
    case LIR_BINOP: {
      LirBinOp bop = (LirBinOp)in->imm_i;
      if (bop == LBIN_STR_ADD) {
        if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"+\");\n  ", ra);
        if (!bv->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_raise_cls(\"TypeError\", \"no implicit conversion of nil into String\");\n  ", rb);
        buf_printf(b, "%s = sp_String_new_fresh(sp_str_concat(SP_STR_B(%s), SP_STR_B(%s)));\n", rd, ra, rb);
        return;
      }
      if (av->ty == TY_STRING && (bop == LBIN_EQ || bop == LBIN_NE)) {
        if (av->non_null && bv->non_null)
          buf_printf(b, "%s = %ssp_str_eq(SP_STR_B(%s), SP_STR_B(%s));\n",
                     rd, bop == LBIN_NE ? "!" : "", ra, rb);
        else
          buf_printf(b, "%s = %s((%s && %s) ? sp_str_eq(SP_STR_B(%s), SP_STR_B(%s)) : (%s == %s));\n",
                     rd, bop == LBIN_NE ? "!" : "", ra, rb, ra, rb, ra, rb);
        return;
      }
      if ((av->rk == RK_OPT || bv->rk == RK_OPT) && (bop == LBIN_EQ || bop == LBIN_NE)) {
        const char *neg = (bop == LBIN_NE) ? "!" : "";
        if (av->rk == RK_OPT && bv->rk == RK_OPT)
          buf_printf(b, "%s = %s(%s.nil ? %s.nil : (!%s.nil && %s.v == %s.v));\n",
                     rd, neg, ra, rb, rb, ra, rb);
        else if (av->rk == RK_OPT)
          buf_printf(b, "%s = %s(!%s.nil && %s.v == %s);\n", rd, neg, ra, ra, rb);
        else
          buf_printf(b, "%s = %s(!%s.nil && %s == %s.v);\n", rd, neg, rb, ra, rb);
        return;
      }
      if (av->ty == TY_INT && bv->ty == TY_INT) {
        switch (bop) {
          case LBIN_ADD:  buf_printf(b, "%s = sp_int_add(%s, %s);\n", rd, ra, rb); return;
          case LBIN_SUB:  buf_printf(b, "%s = sp_int_sub(%s, %s);\n", rd, ra, rb); return;
          case LBIN_MUL:  buf_printf(b, "%s = sp_int_mul(%s, %s);\n", rd, ra, rb); return;
          case LBIN_DIV:  buf_printf(b, "%s = sp_idiv(%s, %s);\n", rd, ra, rb); return;
          case LBIN_MOD:  buf_printf(b, "%s = sp_imod(%s, %s);\n", rd, ra, rb); return;
          case LBIN_EQ:   buf_printf(b, "%s = (%s == %s);\n", rd, ra, rb); return;
          case LBIN_NE:   buf_printf(b, "%s = (%s != %s);\n", rd, ra, rb); return;
          case LBIN_LT:   buf_printf(b, "%s = (%s < %s);\n", rd, ra, rb); return;
          case LBIN_LE:   buf_printf(b, "%s = (%s <= %s);\n", rd, ra, rb); return;
          case LBIN_GT:   buf_printf(b, "%s = (%s > %s);\n", rd, ra, rb); return;
          case LBIN_GE:   buf_printf(b, "%s = (%s >= %s);\n", rd, ra, rb); return;
          case LBIN_BAND: buf_printf(b, "%s = (%s & %s);\n", rd, ra, rb); return;
          case LBIN_BOR:  buf_printf(b, "%s = (%s | %s);\n", rd, ra, rb); return;
          case LBIN_BXOR: buf_printf(b, "%s = (%s ^ %s);\n", rd, ra, rb); return;
          case LBIN_SHL:  buf_printf(b, "%s = sp_int_shl_ck(%s, %s);\n", rd, ra, rb); return;
          case LBIN_SHR:  buf_printf(b, "%s = sp_int_shr_ck(%s, %s);\n", rd, ra, rb); return;
          default: break;
        }
      }
      if (av->ty == TY_FLOAT && bv->ty == TY_FLOAT) {
        switch (bop) {
          case LBIN_ADD: buf_printf(b, "%s = (%s + %s);\n", rd, ra, rb); return;
          case LBIN_SUB: buf_printf(b, "%s = (%s - %s);\n", rd, ra, rb); return;
          case LBIN_MUL: buf_printf(b, "%s = (%s * %s);\n", rd, ra, rb); return;
          case LBIN_DIV: buf_printf(b, "%s = (%s / %s);\n", rd, ra, rb); return;
          case LBIN_MOD: buf_printf(b, "%s = sp_fmod(%s, %s);\n", rd, ra, rb); return;
          case LBIN_EQ:  buf_printf(b, "%s = (%s == %s);\n", rd, ra, rb); return;
          case LBIN_NE:  buf_printf(b, "%s = (%s != %s);\n", rd, ra, rb); return;
          case LBIN_LT:  buf_printf(b, "%s = (%s < %s);\n", rd, ra, rb); return;
          case LBIN_LE:  buf_printf(b, "%s = (%s <= %s);\n", rd, ra, rb); return;
          case LBIN_GT:  buf_printf(b, "%s = (%s > %s);\n", rd, ra, rb); return;
          case LBIN_GE:  buf_printf(b, "%s = (%s >= %s);\n", rd, ra, rb); return;
          default: break;
        }
      }
      if ((av->ty == TY_BOOL || av->ty == TY_SYMBOL) && (bop == LBIN_EQ || bop == LBIN_NE)) {
        buf_printf(b, "%s = (%s %s %s);\n", rd, ra, bop == LBIN_EQ ? "==" : "!=", rb);
        return;
      }
      buf_printf(b, "%s = 0;\n", rd);
      return;
    }
    case LIR_UNOP: {
      LirUnOp uop = (LirUnOp)in->imm_i;
      if (uop == LUN_NEG) {
        if (av->ty == TY_INT) buf_printf(b, "%s = sp_int_neg(%s);\n", rd, ra);
        else buf_printf(b, "%s = -%s;\n", rd, ra);
      }
      else if (uop == LUN_NOT) buf_printf(b, "%s = !%s;\n", rd, ra);
      else if (uop == LUN_BNOT) buf_printf(b, "%s = ~%s;\n", rd, ra);
      return;
    }
    case LIR_BOX: {
      buf_printf(b, "%s = ", rd);
      if (av->rk == RK_BOXED || av->ty == TY_POLY) buf_puts(b, ra);
      else if (av->rk == RK_OPT) buf_printf(b, "%s(%s)", oint_box(av->ty), ra);
      else emit_boxed_text_h(c, av->ty, av->handle, ra, b);
      buf_puts(b, ";\n");
      return;
    }
    case LIR_UNBOX: {
      buf_printf(b, "%s = ", rd);
      if (dv->rk == RK_OPT) buf_printf(b, "%s(%s)", oint_unbox(dv->ty), ra);
      else emit_unbox_text_h(c, dv->ty, dv->handle, ra, b);
      buf_puts(b, ";\n");
      return;
    }
    case LIR_INT_TO_FLOAT:
      buf_printf(b, "%s = (sp_float)%s;\n", rd, ra);
      return;
    case LIR_OPT_WRAP:
      buf_printf(b, "%s = %s(%s);\n", rd, oint_of(dv->ty), ra);
      return;
    case LIR_OPT_UNWRAP:
      if (in->imm_s)
        buf_printf(b, "%s = %s(%s, \"%s\");\n", rd, oint_val(av->ty), ra, in->imm_s);
      else
        buf_printf(b, "%s = %s(%s);\n", rd, oint_arg(av->ty), ra);
      return;
    case LIR_OPT_IS_NIL:
      buf_printf(b, "%s = %s.nil;\n", rd, ra);
      return;
    case LIR_IS_NULL:
      if (av->rk == RK_BOXED || av->ty == TY_POLY)
        buf_printf(b, "%s = sp_poly_nil_p(%s);\n", rd, ra);
      else if (av->rk == RK_OPT)
        buf_printf(b, "%s = %s.nil;\n", rd, ra);
      else if (av->ty == TY_NIL)
        buf_printf(b, "%s = true;\n", rd);
      else if (av->rk == RK_SCALAR || av->non_null)
        buf_printf(b, "%s = false;\n", rd);
      else
        buf_printf(b, "%s = (%s == NULL);\n", rd, ra);
      return;
    case LIR_TRUTHY:
      if (av->ty == TY_BOOL) buf_printf(b, "%s = %s;\n", rd, ra);
      else if (av->ty == TY_NIL) buf_printf(b, "%s = false;\n", rd);
      else if (av->rk == RK_BOXED || av->ty == TY_POLY) buf_printf(b, "%s = sp_poly_truthy(%s);\n", rd, ra);
      else if (av->rk == RK_OPT) buf_printf(b, "%s = !%s.nil;\n", rd, ra);
      else if (av->rk == RK_SCALAR || av->non_null) buf_printf(b, "%s = true;\n", rd);
      else buf_printf(b, "%s = (%s != NULL);\n", rd, ra);
      return;
    case LIR_ARRAY_NEW: {
      TyKind at = in->aux_ty;
      const char *k = (at == TY_POLY_ARRAY) ? "Poly" : array_kind(at);
      if (in->nargs > 0 && at != TY_STR_ARRAY) buf_printf(b, "%s = sp_%sArray_new_cap(%d);\n", rd, k, in->nargs);
      else buf_printf(b, "%s = sp_%sArray_new();\n", rd, k);
      for (int i = 0; i < in->nargs; i++) {
        int is_opt = (at == TY_INT_ARRAY || at == TY_FLOAT_ARRAY) && fn->vals[in->args[i]].rk == RK_OPT;
        char ea[256];
        lir_vref(fn, in->args[i], base, ea, sizeof ea);
        buf_puts(b, "  ");
        emit_elem_entry(b, 0, at, k, is_opt ? "push_o" : "push", "");
        buf_printf(b, "(%s, %s);\n", rd, ea);
      }
      return;
    }
    case LIR_ARRAY_GET: {
      TyKind at = av->ty;
      const char *k = (at == TY_POLY_ARRAY) ? "Poly" : array_kind(at);
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"[]\");\n  ", ra);
      if (at == TY_STR_ARRAY)
        buf_printf(b, "%s = sp_StrArray_get_e(%s, %s);\n", rd, ra, rb);
      else if (in->aux_flag && (at == TY_INT_ARRAY || at == TY_FLOAT_ARRAY))
        buf_printf(b, "%s = sp_%sArray_oget(%s, %s);\n", rd, k, ra, rb);
      else
        buf_printf(b, "%s = sp_%sArray_get(%s, %s);\n", rd, k, ra, rb);
      return;
    }
    case LIR_ARRAY_SET: {
      TyKind at = av->ty;
      const char *k = (at == TY_POLY_ARRAY) ? "Poly" : array_kind(at);
      int is_opt = (at == TY_INT_ARRAY || at == TY_FLOAT_ARRAY) && fn->vals[in->c_op].rk == RK_OPT;
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"[]=\");\n  ", ra);
      emit_elem_entry(b, 0, at, k, is_opt ? "oset" : "set", "");
      buf_printf(b, "(%s, %s, %s);\n", ra, rb, rc);
      return;
    }
    case LIR_ARRAY_PUSH: {
      TyKind at = av->ty;
      const char *k = (at == TY_POLY_ARRAY) ? "Poly" : array_kind(at);
      int is_opt = (at == TY_INT_ARRAY || at == TY_FLOAT_ARRAY) && bv->rk == RK_OPT;
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ", ra, in->imm_s ? in->imm_s : "<<");
      emit_elem_entry(b, 0, at, k, is_opt ? "push_o" : "push", "");
      buf_printf(b, "(%s, %s);\n", ra, rb);
      return;
    }
    case LIR_ARRAY_LEN: {
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ", ra, in->imm_s ? in->imm_s : "size");
      buf_printf(b, "%s = %s->len;\n", rd, ra);
      return;
    }
    case LIR_ARRAY_FIRST: {
      TyKind at = av->ty;
      const char *k = (at == TY_POLY_ARRAY) ? "Poly" : array_kind(at);
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"first\");\n  ", ra);
      if (at == TY_STR_ARRAY) buf_printf(b, "%s = sp_StrArray_get_e(%s, 0LL);\n", rd, ra);
      else if (in->aux_flag) buf_printf(b, "%s = sp_%sArray_oget(%s, 0LL);\n", rd, k, ra);
      else buf_printf(b, "%s = sp_%sArray_get(%s, 0LL);\n", rd, k, ra);
      return;
    }
    case LIR_ARRAY_LAST: {
      TyKind at = av->ty;
      const char *k = (at == TY_POLY_ARRAY) ? "Poly" : array_kind(at);
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"last\");\n  ", ra);
      if (at == TY_STR_ARRAY) buf_printf(b, "%s = sp_StrArray_get_e(%s, -1LL);\n", rd, ra);
      else if (in->aux_flag) buf_printf(b, "%s = sp_%sArray_oget(%s, -1LL);\n", rd, k, ra);
      else buf_printf(b, "%s = sp_%sArray_get(%s, -1LL);\n", rd, k, ra);
      return;
    }
    case LIR_HASH_NEW: {
      TyKind ht = in->aux_ty;
      const char *hn = ty_hash_cname(ht);
      TyKind kt = ty_hash_key(ht);
      buf_printf(b, "%s = sp_%sHash_new();\n", rd, hn);
      for (int i = 0; i + 1 < in->nargs; i += 2) {
        int is_opt = (ht == TY_STR_INT_HASH || ht == TY_INT_INT_HASH) && fn->vals[in->args[i + 1]].rk == RK_OPT;
        char ev[256];
        lir_vref(fn, in->args[i + 1], base, ev, sizeof ev);
        buf_puts(b, "  ");
        emit_elem_entry(b, 1, ht, hn, is_opt ? "oset" : "set", "");
        buf_printf(b, "(%s, ", rd);
        emit_lir_arg_as(c, fn, in->args[i], base, kt, 0, b);
        buf_printf(b, ", %s);\n", ev);
      }
      return;
    }
    case LIR_HASH_GET: {
      TyKind ht = av->ty;
      const char *hn = ty_hash_cname(ht);
      TyKind kt = ty_hash_key(ht);
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"[]\");\n  ", ra);
      if (in->aux_flag) buf_printf(b, "%s = sp_%sHash_oget(%s, ", rd, hn, ra);
      else if (typed_elem_is_handle(ht)) buf_printf(b, "%s = sp_%sHash_get_e(%s, ", rd, hn, ra);
      else buf_printf(b, "%s = sp_%sHash_get(%s, ", rd, hn, ra);
      emit_lir_arg_as(c, fn, in->b, base, kt, 0, b);
      buf_puts(b, ");\n");
      return;
    }
    case LIR_HASH_SET: {
      TyKind ht = av->ty;
      const char *hn = ty_hash_cname(ht);
      TyKind kt = ty_hash_key(ht);
      int is_opt = (ht == TY_STR_INT_HASH || ht == TY_INT_INT_HASH) && fn->vals[in->c_op].rk == RK_OPT;
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"[]=\");\n  ", ra);
      buf_printf(b, "if (sp_gc_is_frozen(%s)) sp_raise_frozen_hash_at(%s, %s);\n  ", ra, ra, hash_box_cls(ht));
      emit_elem_entry(b, 1, ht, hn, is_opt ? "oset" : "set", "");
      buf_printf(b, "(%s, ", ra);
      emit_lir_arg_as(c, fn, in->b, base, kt, 0, b);
      buf_printf(b, ", %s);\n", rc);
      return;
    }
    case LIR_HASH_LEN: {
      const char *hn = ty_hash_cname(av->ty);
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ", ra, in->imm_s ? in->imm_s : "size");
      buf_printf(b, "%s = sp_%sHash_length(%s);\n", rd, hn, ra);
      return;
    }
    case LIR_STR_LEN:
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ", ra, in->imm_s ? in->imm_s : "length");
      buf_printf(b, "%s = (sp_int)sp_str_length(SP_STR_B(%s));\n", rd, ra);
      return;
    case LIR_CALL_DIRECT: {
      const Scope *cal = &c->scopes[in->imm_i];
      int cal_void = method_is_void((Scope *)cal);
      int ret_h = repr_of_ret(c, cal).handle;
      if (cal->class_id >= 0 && !cal->is_cmethod && !av->non_null)
        buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ", ra, cal->name ? cal->name : "call");
      if (in->dst >= 0 && !cal_void) {
        buf_printf(b, "%s = ", rd);
        if (dv->ty == TY_STRING && dv->handle && !ret_h) buf_puts(b, "SP_STR_HDL(");
      }
      buf_printf(b, "%s(", mc_method(c, cal));
      int first = 1;
      if (cal->class_id >= 0 && !cal->is_cmethod) {
        buf_puts(b, ra);
        first = 0;
      }
      for (int i = 0; i < in->nargs; i++) {
        if (!first) buf_puts(b, ", ");
        first = 0;
        LocalVar *plv = (i < cal->nparams && cal->pnames[i]) ? scope_local((Scope *)cal, cal->pnames[i]) : NULL;
        int ph = plv ? repr_slot_is_handle(c, plv) : 0;
        TyKind pt = plv ? plv->type : TY_POLY;
        emit_lir_arg_as(c, fn, in->args[i], base, pt, ph, b);
      }
      buf_puts(b, ")");
      if (in->dst >= 0 && !cal_void && dv->ty == TY_STRING && dv->handle && !ret_h) buf_puts(b, ")");
      buf_puts(b, ";\n");
      if (in->dst >= 0 && cal_void) {
        buf_printf(b, "  %s = ", rd);
        emit_lir_val_zero(c, dv, b);
        buf_puts(b, ";\n");
      }
      return;
    }
    case LIR_OBJ_NEW: {
      int cid = (int)in->imm_i;
      int imi = in->aux_i;
      buf_printf(b, "%s = sp_%s_new(", rd, c->classes[cid].c_name);
      const Scope *isc = imi >= 0 ? &c->scopes[imi] : NULL;
      for (int i = 0; i < in->nargs; i++) {
        if (i) buf_puts(b, ", ");
        LocalVar *plv = (isc && i < isc->nparams && isc->pnames[i]) ? scope_local((Scope *)isc, isc->pnames[i]) : NULL;
        int ph = plv ? repr_slot_is_handle(c, plv) : 0;
        TyKind pt = plv ? plv->type : TY_POLY;
        emit_lir_arg_as(c, fn, in->args[i], base, pt, ph, b);
      }
      buf_puts(b, ");\n");
      return;
    }
  }
}

void lir_emit_c(Compiler *c, const LirFunc *fn, Buf *b) {
  int base = g_tmp + 1;
  g_tmp += fn->nvals;

  /* 1. Declare non-aliased virtual temps once at function top, zero/nil initialized. */
  for (int i = 0; i < fn->nvals; i++) {
    const LirVal *v = &fn->vals[i];
    if (v->alias_name) continue;
    buf_puts(b, "  ");
    emit_lir_val_ctype(c, v, b);
    buf_printf(b, " _t%d = ", base + i);
    emit_lir_val_zero(c, v, b);
    buf_puts(b, ";\n");
  }
  /* 2. Emit GC roots ONLY for non-aliased temps proven live across a safepoint. */
  for (int i = 0; i < fn->nvals; i++) {
    const LirVal *v = &fn->vals[i];
    if (!v->needs_root || v->alias_name) continue;
    int t = base + i;
    switch ((LirGcKind)v->gc_kind) {
      case LIR_GC_PTR:    buf_printf(b, "  SP_GC_ROOT(_t%d);\n", t); break;
      case LIR_GC_RBVAL:  buf_printf(b, "  SP_GC_ROOT_RBVAL(_t%d);\n", t); break;
      case LIR_GC_STR:    buf_printf(b, "  SP_GC_ROOT_STR(_t%d);\n", t); break;
      case LIR_GC_SRANGE: buf_printf(b, "  SP_GC_ROOT_SRANGE(_t%d);\n", t); break;
      case LIR_GC_VOBJ:   buf_puts(b, "  "); emit_gc_root_tmp_refs(c, v->ty, t, b); buf_puts(b, "\n"); break;
      case LIR_GC_NONE:   break;
    }
  }
  /* 3. Emit flat basic blocks sequentially with zero g_pre and zero ({ ... }). */
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    if (bi > 0) buf_printf(b, "_bb%d: ;\n", bb->id);
    for (int ii = 0; ii < bb->ninsts; ii++)
      emit_lir_inst(c, fn, &bb->insts[ii], base, b);
    if (bb->term.node >= 0) emit_line_directive(c, bb->term.node, b);
    switch (bb->term.kind) {
      case LIR_TERM_JMP:
        if (bb->term.target != bi + 1)
          buf_printf(b, "  goto _bb%d;\n", bb->term.target);
        break;
      case LIR_TERM_BRANCH: {
        char rc[256];
        lir_vref(fn, bb->term.cond, base, rc, sizeof rc);
        buf_printf(b, "  if (%s) goto _bb%d; else goto _bb%d;\n",
                   rc, bb->term.target, bb->term.else_target);
        break;
      }
      case LIR_TERM_RET: {
        const LirVal *rv = &fn->vals[bb->term.ret_val];
        char rr[256];
        lir_vref(fn, bb->term.ret_val, base, rr, sizeof rr);
        buf_puts(b, "  return ");
        if (fn->ret_ty == TY_STRING && !fn->ret_handle && rv->ty == TY_STRING && rv->handle)
          buf_printf(b, "SP_STR_B(%s)", rr);
        else
          buf_puts(b, rr);
        buf_puts(b, ";\n");
        break;
      }
      case LIR_TERM_RET_VOID:
        buf_puts(b, "  return;\n");
        break;
      case LIR_TERM_NONE:
        break;
    }
  }
  /* Fallback return only when the final block does not already return. */
  if (!fn->is_void && (fn->nblocks == 0 || fn->blocks[fn->nblocks - 1].term.kind != LIR_TERM_RET)) {
    buf_puts(b, "  return ");
    buf_printf(b, "%s;\n", method_ret_zero(c, fn->scope));
  }
}
