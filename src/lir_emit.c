/* lir_emit.c -- Linear, deterministic strict-SSA LIR -> C emitter & dumper.
   Consumes the verified LirFramePlan from lir_plan_frame() and method-local
   frozen descriptors (slots, callees, ctors, local C names, poll flags,
   pre-interned frozen string literal names) so printing never reopens Scope/AST
   tables or mutates compiler literal state. */
#include "codegen_internal.h"
#include "call_plan.h"
#include "lir.h"
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <string.h>

typedef struct {
  Compiler *c;
  const LirFunc *fn;
  int next_tmp;
  const LirInst *const *def_inst;
  const unsigned char *inlined;
  const int *home;
} LirEmitCtx;

static void emit_lir_val_zero(Compiler *c, const LirVal *v, Buf *b) {
  Repr r = v->repr;
  if (r.kind == RK_BOXED || r.as_ty == TY_POLY || r.as_ty == TY_NIL) { buf_puts(b, "sp_box_nil()"); return; }
  if (r.kind == RK_OPT) { buf_puts(b, oint_nil(r.as_ty)); return; }
  if (r.as_ty == TY_INT) { buf_puts(b, "0LL"); return; }
  if (r.as_ty == TY_FLOAT) { buf_puts(b, "0.0"); return; }
  if (r.as_ty == TY_BOOL) { buf_puts(b, "false"); return; }
  if (r.as_ty == TY_SYMBOL) { buf_puts(b, "((sp_sym)-1)"); return; }
  if (r.as_ty == TY_STRING) { buf_puts(b, "NULL"); return; }
  buf_puts(b, default_value_from_compiler(c, r.as_ty));
}

static void emit_lir_val_ctype(Compiler *c, const LirVal *v, Buf *b) {
  Repr r = v->repr;
  if (r.kind == RK_BOXED || r.as_ty == TY_POLY || r.as_ty == TY_NIL) { buf_puts(b, "sp_RbVal"); return; }
  if (r.kind == RK_OPT) { buf_puts(b, oint_ctype(r.as_ty)); return; }
  emit_storage_ctype(c, r.as_ty, b);
}

static void emit_lir_vname(const LirEmitCtx *ec, int vid, Buf *b) {
  const LirFunc *fn = ec->fn;
  assert(vid >= 0 && vid < fn->nvals);
  const LirVal *v = &fn->vals[vid];
  if (v->alias_kind == LIR_ALIAS_SELF) { buf_puts(b, "self"); return; }
  if (v->alias_kind == LIR_ALIAS_LOCAL && v->alias_slot >= 0 && v->alias_slot < fn->nlocals &&
      fn->local_c_names && fn->local_c_names[v->alias_slot]) {
    buf_puts(b, fn->local_c_names[v->alias_slot]);
    return;
  }
  buf_printf(b, "_lt%d", ec->home[vid]);
}

static void emit_lir_expr(const LirEmitCtx *ec, int vid, Buf *b);

static void emit_lir_pure_rhs(const LirEmitCtx *ec, const LirInst *in, Buf *b) {
  const LirFunc *fn = ec->fn;
  const LirVal *dv = in->dst >= 0 ? &fn->vals[in->dst] : NULL;
  switch (in->op) {
    case LIR_CONST_INT:
      if (in->u.i == LLONG_MIN) buf_puts(b, "(-9223372036854775807LL - 1)");
      else if (in->u.i < 0) buf_printf(b, "(%lldLL)", in->u.i);
      else buf_printf(b, "%lldLL", in->u.i);
      return;
    case LIR_CONST_FLOAT:
      if (isnan(in->u.f)) buf_puts(b, "((double)NAN)");
      else if (isinf(in->u.f)) buf_puts(b, in->u.f < 0 ? "(-(double)INFINITY)" : "((double)INFINITY)");
      else if (in->u.f == 0.0) buf_puts(b, signbit(in->u.f) ? "(-0.0)" : "0.0");
      else {
        char fb[64];
        snprintf(fb, sizeof fb, "%.17g", in->u.f);
        if (!strchr(fb, '.') && !strchr(fb, 'e') && !strchr(fb, 'E'))
          strncat(fb, ".0", sizeof(fb) - strlen(fb) - 1);
        if (fb[0] == '-') buf_printf(b, "(%s)", fb);
        else buf_puts(b, fb);
      }
      return;
    case LIR_CONST_BOOL:
      buf_puts(b, in->u.i ? "true" : "false");
      return;
    case LIR_CONST_NIL:
      if (dv && dv->repr.kind == RK_PTR) {
        buf_puts(b, "((");
        emit_lir_val_ctype(ec->c, dv, b);
        buf_puts(b, ")NULL)");
      }
      else {
        emit_lir_val_zero(ec->c, dv, b);
      }
      return;
    case LIR_CONST_SYM:
      buf_printf(b, "((sp_sym)%lld)", in->u.sym.id);
      return;
    case LIR_CONST_STR: {
      if (in->u.str.fzl_name) {
        buf_printf(b, "(&_fzl_%s_o.s)", in->u.str.fzl_name);
      }
      else {
        const char *s = in->u.str.bytes ? in->u.str.bytes : "";
        buf_puts(b, "sp_String_new_shared(");
        emit_str_literal_n(b, s, (size_t)in->u.str.len, 0);
        buf_puts(b, ")");
      }
      return;
    }
    case LIR_INT_TO_FLOAT:
      buf_puts(b, "((sp_float)");
      emit_lir_expr(ec, in->a, b);
      buf_puts(b, ")");
      return;
    case LIR_OPT_WRAP:
      buf_printf(b, "%s(", oint_of(fn->vals[in->a].repr.as_ty));
      emit_lir_expr(ec, in->a, b);
      buf_puts(b, ")");
      return;
    case LIR_IS_NIL: {
      const LirVal *av = &fn->vals[in->a];
      if (av->repr.kind == RK_OPT) { buf_puts(b, "("); emit_lir_expr(ec, in->a, b); buf_puts(b, ").nil"); }
      else if (av->repr.kind == RK_PTR) { buf_puts(b, "("); emit_lir_expr(ec, in->a, b); buf_puts(b, " == NULL)"); }
      else if (av->repr.kind == RK_BOXED) { buf_puts(b, "(("); emit_lir_expr(ec, in->a, b); buf_puts(b, ").tag == SP_TAG_NIL)"); }
      else if (av->repr.as_ty == TY_SYMBOL) {
        if (av->non_null) buf_puts(b, "false");
        else { buf_puts(b, "("); emit_lir_expr(ec, in->a, b); buf_puts(b, " == (sp_sym)-1)"); }
      }
      else if (av->repr.as_ty == TY_NIL) buf_puts(b, "true");
      else buf_puts(b, "false");
      return;
    }
    case LIR_TRUTHY: {
      const LirVal *av = &fn->vals[in->a];
      if (av->repr.as_ty == TY_BOOL && av->repr.kind == RK_SCALAR) emit_lir_expr(ec, in->a, b);
      else if (av->repr.kind == RK_BOXED) { buf_puts(b, "sp_poly_truthy("); emit_lir_expr(ec, in->a, b); buf_puts(b, ")"); }
      else if (av->repr.as_ty == TY_NIL) buf_puts(b, "false");
      else if (av->repr.kind == RK_OPT) { buf_puts(b, "!("); emit_lir_expr(ec, in->a, b); buf_puts(b, ").nil"); }
      else if (av->repr.as_ty == TY_SYMBOL) {
        if (av->non_null) buf_puts(b, "true");
        else { buf_puts(b, "("); emit_lir_expr(ec, in->a, b); buf_puts(b, " != (sp_sym)-1)"); }
      }
      else if (av->repr.kind == RK_SCALAR || av->non_null) buf_puts(b, "true");
      else { buf_puts(b, "("); emit_lir_expr(ec, in->a, b); buf_puts(b, " != NULL)"); }
      return;
    }
    case LIR_UNOP:
      if (in->u.unop == LUN_NOT) { buf_puts(b, "(!("); emit_lir_expr(ec, in->a, b); buf_puts(b, "))"); }
      else if (in->u.unop == LUN_BNOT) { buf_puts(b, "(~("); emit_lir_expr(ec, in->a, b); buf_puts(b, "))"); }
      else { buf_puts(b, "(-("); emit_lir_expr(ec, in->a, b); buf_puts(b, "))"); }
      return;
    case LIR_BINOP: {
      const char *op_s = NULL;
      switch (in->u.binop) {
        case LBIN_ADD:  op_s = "+";  break;
        case LBIN_SUB:  op_s = "-";  break;
        case LBIN_MUL:  op_s = "*";  break;
        case LBIN_DIV:  op_s = "/";  break;
        case LBIN_EQ:   op_s = "=="; break;
        case LBIN_NE:   op_s = "!="; break;
        case LBIN_LT:   op_s = "<";  break;
        case LBIN_LE:   op_s = "<="; break;
        case LBIN_GT:   op_s = ">";  break;
        case LBIN_GE:   op_s = ">="; break;
        case LBIN_BAND: op_s = "&";  break;
        case LBIN_BOR:  op_s = "|";  break;
        case LBIN_BXOR: op_s = "^";  break;
        default: assert(0 && "non-pure LIR_BINOP in emit_lir_pure_rhs"); abort();
      }
      buf_puts(b, "(");
      emit_lir_expr(ec, in->a, b);
      buf_printf(b, " %s ", op_s);
      emit_lir_expr(ec, in->b, b);
      buf_puts(b, ")");
      return;
    }
    default:
      assert(0 && "non-pure op in emit_lir_pure_rhs");
      abort();
  }
}

static void emit_lir_expr(const LirEmitCtx *ec, int vid, Buf *b) {
  assert(vid >= 0 && vid < ec->fn->nvals);
  if (ec->inlined && ec->inlined[vid] && ec->def_inst[vid]) {
    emit_lir_pure_rhs(ec, ec->def_inst[vid], b);
    return;
  }
  emit_lir_vname(ec, vid, b);
}

static char *lir_expr_str(const LirEmitCtx *ec, int vid) {
  Buf b; memset(&b, 0, sizeof b);
  emit_lir_expr(ec, vid, &b);
  return b.p ? b.p : sp_xstrdup("");
}

/* Parallel-copy lowering for SSA edge arguments -> target block parameters.
   Handles arbitrary permutations/cycles cleanly via a single typed scratch temp. */
static void emit_lir_edge_args(LirEmitCtx *ec, const LirEdge *e, const char *ind, Buf *b) {
  if (e->nargs <= 0) return;
  const LirFunc *fn = ec->fn;
  const LirBlock *tb = &fn->blocks[e->target];
  int n = e->nargs;
  int *dst = sp_xmalloc(sizeof(int) * (size_t)n);
  int *src = sp_xmalloc(sizeof(int) * (size_t)n);
  int m = 0;
  for (int i = 0; i < n; i++) {
    if (tb->params[i] != e->args[i]) {
      dst[m] = tb->params[i];
      src[m] = e->args[i];
      m++;
    }
  }
  unsigned char *done = m > 0 ? sp_xcalloc((size_t)m, 1) : NULL;
  int remaining = m;
  while (remaining > 0) {
    int progress = 0;
    for (int i = 0; i < m; i++) {
      if (done[i]) continue;
      int blocked = 0;
      for (int j = 0; j < m; j++) {
        if (!done[j] && src[j] == dst[i]) { blocked = 1; break; }
      }
      if (!blocked) {
        buf_puts(b, ind);
        emit_lir_vname(ec, dst[i], b);
        buf_puts(b, " = ");
        if (src[i] < 0) buf_printf(b, "_lt%d", -(src[i] + 1));
        else emit_lir_expr(ec, src[i], b);
        buf_puts(b, ";\n");
        done[i] = 1;
        remaining--;
        progress = 1;
      }
    }
    if (!progress) {
      int pick = -1;
      for (int i = 0; i < m; i++) if (!done[i]) { pick = i; break; }
      int scratch = ec->next_tmp++;
      int saved_vid = dst[pick];
      buf_puts(b, ind);
      emit_lir_val_ctype(ec->c, &fn->vals[saved_vid], b);
      buf_printf(b, " _lt%d = ", scratch);
      emit_lir_vname(ec, saved_vid, b);
      buf_puts(b, ";\n");
      for (int j = 0; j < m; j++) {
        if (!done[j] && src[j] == saved_vid) src[j] = -(scratch + 1);
      }
    }
  }
  free(done);
  free(dst);
  free(src);
}

static const char *lir_arr_cname(TyKind at) {
  if (at == TY_POLY_ARRAY) return "Poly";
  if (ty_is_ptr_array(at)) return "Ptr";
  return array_kind(at);
}

static const char *lir_math_c_fn(BopMathOp op) {
  switch (op) {
    case BMATH_SQRT:     return "sp_math_sqrt";
    case BMATH_SIN:      return "sin";
    case BMATH_COS:      return "cos";
    case BMATH_TAN:      return "tan";
    case BMATH_ASIN:     return "sp_math_asin";
    case BMATH_ACOS:     return "sp_math_acos";
    case BMATH_ATAN:     return "atan";
    case BMATH_SINH:     return "sinh";
    case BMATH_COSH:     return "cosh";
    case BMATH_TANH:     return "tanh";
    case BMATH_ASINH:    return "asinh";
    case BMATH_ACOSH:    return "sp_math_acosh";
    case BMATH_ATANH:    return "sp_math_atanh";
    case BMATH_EXP:      return "exp";
    case BMATH_CBRT:     return "sp_math_cbrt";
    case BMATH_EXPM1:    return "expm1";
    case BMATH_LOG1P:    return "sp_math_log1p";
    case BMATH_ERF:      return "erf";
    case BMATH_ERFC:     return "erfc";
    case BMATH_GAMMA:    return "sp_math_gamma";
    case BMATH_LOG:      return "sp_math_log";
    case BMATH_LOG2:     return "sp_math_log2";
    case BMATH_LOG10:    return "sp_math_log10";
    case BMATH_ATAN2:    return "atan2";
    case BMATH_HYPOT:    return "hypot";
    case BMATH_LOG_BASE: return "sp_math_log_base";
    default:             return "sp_math_sqrt";
  }
}

static void emit_lir_call_op(const LirEmitCtx *ec, const LirInst *in,
                             const char *rd, const char *ra, const char *rb, const char *rc, Buf *b) {
  const LirFunc *fn = ec->fn;
  const LirVal *av = &fn->vals[in->a];
  const LirVal *dv = &fn->vals[in->dst];
  const BuiltinOp *row = in->u.bop.row;
  const char *nm = in->u.bop.nil_msg ? in->u.bop.nil_msg : (row && row->name ? row->name : "call");
  if (av->repr.kind == RK_PTR && !av->non_null)
    buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ", ra, nm);
  else if (av->repr.as_ty == TY_SYMBOL && !av->non_null)
    buf_printf(b, "if (SP_UNLIKELY(%s == (sp_sym)-1)) sp_nil_recv(\"%s\");\n  ", ra, nm);
  switch (row->prim) {
    case BP_ARR_LEN:
    case BP_HASH_LEN:
      buf_printf(b, "%s = %s->len;\n", rd, ra);
      return;
    case BP_ARR_EMPTY:
    case BP_HASH_EMPTY:
      buf_printf(b, "%s = (%s->len == 0);\n", rd, ra);
      return;
    case BP_ARR_FIRST:
    case BP_ARR_LAST: {
      TyKind at = av->repr.as_ty;
      const char *k = lir_arr_cname(at);
      const char *ix = (row->prim == BP_ARR_FIRST) ? "0LL" : "-1LL";
      if (at == TY_STR_ARRAY) buf_printf(b, "%s = sp_StrArray_get_e(%s, %s);\n", rd, ra, ix);
      else if (in->u.bop.opt) buf_printf(b, "%s = sp_%sArray_oget(%s, %s);\n", rd, k, ra, ix);
      else buf_printf(b, "%s = sp_%sArray_get(%s, %s);\n", rd, k, ra, ix);
      return;
    }
    case BP_STR_PLUS:
      buf_printf(b, "%s = sp_String_plus(%s, %s);\n", rd, ra, rb);
      return;
    case BP_STR_LEN:
      buf_printf(b, "%s = (sp_int)sp_str_length(sp_String_cstr(%s));\n", rd, ra);
      return;
    case BP_FLOAT_TO_INT:
      if (dv->repr.kind == RK_BOXED)
        buf_printf(b, "%s = sp_box_f_to_int(%s);\n", rd, ra);
      else
        buf_printf(b, "%s = sp_float_to_i_checked(%s);\n", rd, ra);
      return;
    case BP_STR_GETBYTE:
      buf_printf(b, "%s = sp_str_getbyte_opt(sp_String_cstr(%s), %s);\n", rd, ra, rb);
      return;
    case BP_STR_SLICE:
      if (in->c_op < 0)
        buf_printf(b, "%s = sp_String_new_fresh(sp_str_char_at_or_nil(sp_String_cstr(%s), %s));\n", rd, ra, rb);
      else
        buf_printf(b, "%s = sp_String_new_fresh(sp_str_sub_range(sp_String_cstr(%s), %s, %s));\n", rd, ra, rb, rc);
      return;
    case BP_STR_INCLUDE:
      buf_printf(b, "%s = sp_str_include(sp_String_cstr(%s), sp_String_cstr_nil(%s));\n", rd, ra, rb);
      return;
    case BP_STR_END_WITH:
      buf_printf(b, "%s = sp_str_end_with(sp_String_cstr(%s), sp_String_cstr_nil(%s));\n", rd, ra, rb);
      return;
    case BP_ZERO_TEMPLATE: {
      buf_printf(b, "%s = ", rd);
      if (row->eff_flags & BOP_EFF_RECV_CSTR) {
        Buf rsub = {0};
        buf_printf(&rsub, "sp_String_cstr(%s)", ra);
        bop_emit_zero_template(row, rsub.p, ra, 1, b);
        free(rsub.p);
      }
      else {
        bop_emit_zero_template(row, ra, ra, 1, b);
      }
      buf_puts(b, ";\n");
      return;
    }
    default:
      assert(0 && "unhandled BopPrim in emit_lir_call_op");
      abort();
  }
}

static void emit_lir_inst(const LirEmitCtx *ec, const LirInst *in, Buf *b) {
  Compiler *c = ec->c;
  const LirFunc *fn = ec->fn;
  const LirVal *dv = in->dst >= 0 ? &fn->vals[in->dst] : NULL;
  const LirVal *av = in->a >= 0 ? &fn->vals[in->a] : NULL;
  const LirVal *bv = in->b >= 0 ? &fn->vals[in->b] : NULL;

  if (in->dst >= 0 && ec->inlined[in->dst]) return;
  if ((in->op == LIR_LOAD_SELF || in->op == LIR_LOAD_SLOT) && dv && dv->alias_kind != LIR_ALIAS_NONE)
    return;
  if (in->op == LIR_LOOP_POLL) {
    unsigned char pf = in->u.poll_flags;
    if (pf & LIR_POLL_THREADS)
      buf_puts(b, "  if (SP_UNLIKELY(SP_SAFEPOINT_POLL())) sp_safepoint();\n");
    if (pf & LIR_POLL_FINALIZERS)
      buf_puts(b, "  if (SP_UNLIKELY(SP_ATOMIC_LOAD(&sp_fin_pending_flag, __ATOMIC_RELAXED))) sp_fin_run_pending();\n");
    if (pf & LIR_POLL_SIGNALS)
      buf_printf(b, "  %s;\n", sig_poll_stmt());
    return;
  }

  if (c && in->node >= 0) emit_line_directive(c, in->node, b);
  int nogc_guard = g_check_lir_effects && !lir_inst_effects(fn, in).may_gc;
  if (nogc_guard) buf_puts(b, "  sp_lir_nogc_enter();\n");
  buf_puts(b, "  ");

  if (lir_inst_is_pure_const(in) || lir_inst_is_pure_inline_op(fn, in)) {
    emit_lir_vname(ec, in->dst, b);
    buf_puts(b, " = ");
    emit_lir_pure_rhs(ec, in, b);
    buf_puts(b, ";\n");
    if (nogc_guard) buf_puts(b, "  sp_lir_nogc_leave();\n");
    return;
  }

  char *rd = in->dst >= 0 ? lir_expr_str(ec, in->dst) : NULL;
  char *ra = in->a >= 0 ? lir_expr_str(ec, in->a) : NULL;
  char *rb = in->b >= 0 ? lir_expr_str(ec, in->b) : NULL;
  char *rc = in->c_op >= 0 ? lir_expr_str(ec, in->c_op) : NULL;

  switch (in->op) {
    case LIR_CONST_STR: {
      assert(!in->u.str.frozen && "frozen LIR_CONST_STR is emitted via emit_lir_pure_rhs");
      const char *s = in->u.str.bytes ? in->u.str.bytes : "";
      buf_printf(b, "%s = sp_String_new_unfrozen(", rd);
      emit_str_literal_n(b, s, (size_t)in->u.str.len, 0);
      buf_puts(b, ");\n");
      break;
    }
    case LIR_LOAD_SELF:
      buf_printf(b, "%s = self;\n", rd);
      break;
    case LIR_LOAD_SLOT: {
      const LirSlotDesc *sl = &fn->slots[in->u.slot_id];
      if (sl->kind == HK_IVAR && sl->is_opt && sl->ivar_nilbit_idx >= 0) {
        const char *sd = fn->abi.self_deref ? fn->abi.self_deref : "->";
        buf_printf(b, "%s = (self%siv__nilb[%d] ? %s : %s(%s));\n",
                   rd, sd, sl->ivar_nilbit_idx, oint_nil(sl->ty), oint_of(sl->ty), sl->c_name);
      }
      else {
        buf_printf(b, "%s = %s;\n", rd, sl->c_name);
      }
      break;
    }
    case LIR_STORE_SLOT: {
      const LirSlotDesc *sl = &fn->slots[in->u.slot_id];
      if (sl->kind == HK_IVAR) {
        const char *sd = fn->abi.self_deref ? fn->abi.self_deref : "->";
        if (sl->frozen_guard) buf_puts(b, sl->frozen_guard);
        if (sl->is_opt) {
          if (sl->ivar_nilbit_idx >= 0)
            buf_printf(b, "self%siv__nilb[%d] = %s.nil; %s = %s.v;\n",
                       sd, sl->ivar_nilbit_idx, ra, sl->c_name, ra);
          else
            buf_printf(b, "(void)0; %s = %s.v;\n", sl->c_name, ra);
        }
        else {
          const LirInst *def_a = (in->a >= 0 && in->a < fn->nvals) ? ec->def_inst[in->a] : NULL;
          int static_val = def_a && (def_a->op == LIR_CONST_NIL ||
                                     (def_a->op == LIR_CONST_STR && def_a->u.str.frozen));
          if (static_val && av->gc_kind != LIR_GC_NONE)
            buf_printf(b, "SP_GC_STORE_STATIC(%s, %s);\n", sl->c_name, ra);
          else
            buf_printf(b, "%s = %s;\n", sl->c_name, ra);
        }
        if (sl->ivar_mark) buf_printf(b, "  %s\n", sl->ivar_mark);
      }
      else if (sl->kind == HK_GVAR) {
        buf_printf(b, "%s = %s;\n", sl->c_name, ra);
        if (sl->gvar_def_flag) buf_printf(b, "  %s = 1;\n", sl->gvar_def_flag);
      }
      else {
        buf_printf(b, "%s = %s;\n", sl->c_name, ra);
      }
      break;
    }
    case LIR_BINOP: {
      LirBinOp bop = in->u.binop;
      if (av->repr.as_ty == TY_STRING && bv->repr.as_ty == TY_STRING && (bop == LBIN_EQ || bop == LBIN_NE)) {
        buf_printf(b, "%s = %s(sp_str_eq(sp_String_cstr_nil(%s), sp_String_cstr_nil(%s)));\n",
                   rd, bop == LBIN_NE ? "!" : "", ra, rb);
        break;
      }
      if ((av->repr.kind == RK_OPT || bv->repr.kind == RK_OPT) && (bop == LBIN_EQ || bop == LBIN_NE)) {
        char la[320], lb[320];
        if (av->repr.kind == RK_OPT) snprintf(la, sizeof la, "%s", ra);
        else snprintf(la, sizeof la, "%s(%s)", oint_of(av->repr.as_ty), ra);
        if (bv->repr.kind == RK_OPT) snprintf(lb, sizeof lb, "%s", rb);
        else snprintf(lb, sizeof lb, "%s(%s)", oint_of(bv->repr.as_ty), rb);
        buf_printf(b, "%s = %s((%s.nil && %s.nil) || (!%s.nil && !%s.nil && %s.v == %s.v));\n",
                   rd, bop == LBIN_NE ? "!" : "", la, lb, la, lb, la, lb);
        break;
      }
      if (av->repr.as_ty == TY_INT && bv->repr.as_ty == TY_INT) {
        switch (bop) {
          case LBIN_ADD:  buf_printf(b, "%s = sp_int_add(%s, %s);\n", rd, ra, rb); break;
          case LBIN_SUB:  buf_printf(b, "%s = sp_int_sub(%s, %s);\n", rd, ra, rb); break;
          case LBIN_MUL:  buf_printf(b, "%s = sp_int_mul(%s, %s);\n", rd, ra, rb); break;
          case LBIN_DIV:  buf_printf(b, "%s = sp_idiv(%s, %s);\n", rd, ra, rb); break;
          case LBIN_MOD:  buf_printf(b, "%s = sp_imod(%s, %s);\n", rd, ra, rb); break;
          case LBIN_SHL:  buf_printf(b, "%s = sp_int_shl_ck(%s, %s);\n", rd, ra, rb); break;
          case LBIN_SHR:  buf_printf(b, "%s = sp_int_shr_ck(%s, %s);\n", rd, ra, rb); break;
          default: assert(0 && "unhandled int LIR_BINOP in emit_lir_inst"); abort();
        }
        break;
      }
      if (av->repr.as_ty == TY_FLOAT && bv->repr.as_ty == TY_FLOAT && bop == LBIN_MOD) {
        buf_printf(b, "%s = sp_fmod(%s, %s);\n", rd, ra, rb);
        break;
      }
      assert(0 && "unhandled LIR_BINOP in emit_lir_inst");
      abort();
    }
    case LIR_UNOP:
      assert(in->u.unop == LUN_NEG && av->repr.as_ty == TY_INT);
      buf_printf(b, "%s = sp_int_sub(0LL, %s);\n", rd, ra);
      break;
    case LIR_BOX:
      buf_printf(b, "%s = ", rd);
      if (av->repr.kind == RK_OPT) buf_printf(b, "%s(%s)", oint_box(av->repr.as_ty), ra);
      else if (av->repr.kind == RK_BOXED) buf_puts(b, ra);
      else emit_boxed_repr(c, av->repr, ra, b);
      buf_puts(b, ";\n");
      break;
    case LIR_UNBOX:
      buf_printf(b, "%s = ", rd);
      if (dv->repr.kind == RK_OPT) emit_unbox_nilable_repr(c, dv->repr, ra, b);
      else if (dv->repr.as_ty == TY_SYMBOL) buf_printf(b, "sp_poly_to_sym_or_nil(%s)", ra);
      else emit_unbox_repr(c, dv->repr, ra, b);
      buf_puts(b, ";\n");
      break;
    case LIR_OPT_UNWRAP:
      if (in->u.nil_msg)
        buf_printf(b, "if (SP_UNLIKELY(%s.nil)) sp_nil_recv(\"%s\");\n  %s = %s.v;\n", ra, in->u.nil_msg, rd, ra);
      else
        buf_printf(b, "if (SP_UNLIKELY(%s.nil)) sp_raise_cls(\"TypeError\", \"nil can't be coerced into %s\");\n  %s = %s.v;\n",
                   ra, av->repr.as_ty == TY_FLOAT ? "Float" : "Integer", rd, ra);
      break;
    case LIR_TO_S: {
      if (av->repr.kind == RK_BOXED) {
        g_tu_poly_values = 1;
        buf_printf(b, "{ int _sp_in = 0; %s = sp_interp_string(%s, &_sp_in); }\n", rd, ra);
      }
      else if (av->repr.kind == RK_OPT) {
        if (av->repr.as_ty == TY_FLOAT)
          buf_printf(b, "%s = sp_String_new_fresh(%s.nil ? sp_str_empty : sp_float_to_s(%s.v));\n", rd, ra, ra);
        else
          buf_printf(b, "%s = sp_String_new_fresh(%s.nil ? sp_str_empty : sp_int_to_s(%s.v));\n", rd, ra, ra);
      }
      else if (av->repr.as_ty == TY_INT) {
        buf_printf(b, "%s = sp_String_new_fresh(sp_int_to_s(%s));\n", rd, ra);
      }
      else if (av->repr.as_ty == TY_FLOAT) {
        buf_printf(b, "%s = sp_String_new_fresh(sp_float_to_s(%s));\n", rd, ra);
      }
      else if (av->repr.as_ty == TY_BOOL) {
        buf_printf(b, "%s = sp_String_new_unfrozen(%s ? SPL(\"true\") : SPL(\"false\"));\n", rd, ra);
      }
      else if (av->repr.as_ty == TY_SYMBOL) {
        buf_printf(b, "%s = sp_String_new_fresh(%s == (sp_sym)-1 ? sp_str_empty : sp_sym_to_s(%s));\n", rd, ra, ra);
      }
      else {
        assert(0 && "unhandled LIR_TO_S operand");
        abort();
      }
      break;
    }
    case LIR_STR_APPEND:
      if (in->u.str_append_allow_nil == 2) {
        buf_printf(b, "if (%s) { const char *_sp_t = sp_String_cstr(%s); "
                      "if (!%s->binary && sp_str_is_binary(_sp_t)) sp_String_force_encoding(%s, 1); "
                      "sp_String_append_bin(%s, _sp_t); }\n",
                   rb, rb, ra, ra, ra);
      }
      else if (in->u.str_append_allow_nil == 1) {
        if (bv->non_null) buf_printf(b, "sp_String_append_bin(%s, sp_String_cstr(%s));\n", ra, rb);
        else buf_printf(b, "if (%s) sp_String_append_bin(%s, sp_String_cstr(%s));\n", rb, ra, rb);
      }
      else {
        if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"<<\");\n  ", ra);
        buf_printf(b, "if (SP_UNLIKELY(sp_String_is_immutable(%s))) sp_raise_frozen_str(%s->data);\n  ", ra, ra);
        if (!bv->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_raise_cls(\"TypeError\", \"no implicit conversion of nil into String\");\n  ", rb);
        buf_printf(b, "{ sp_String *_sp_sa = %s; sp_String_concat_multi(%s, 1, &_sp_sa); }\n", rb, ra);
      }
      break;
    case LIR_KERNEL_PUTS:
      if (in->a < 0) {
        buf_puts(b, "putchar('\\n');\n");
      }
      else {
        g_tu_poly_values = 1;
        buf_printf(b, "sp_poly_puts(%s);\n", ra);
      }
      break;
    case LIR_KERNEL_P:
      g_tu_poly_values = 1;
      buf_printf(b, "sp_p_line(sp_poly_inspect(%s));%s\n", ra, in->u.i ? " fflush(stdout);" : "");
      break;
    case LIR_ARRAY_ALLOC: {
      TyKind at = in->u.alloc.ty;
      const char *k = lir_arr_cname(at);
      if (in->u.alloc.cap > 0 && at != TY_STR_ARRAY)
        buf_printf(b, "%s = sp_%sArray_new_cap(%d);\n", rd, k, in->u.alloc.cap);
      else
        buf_printf(b, "%s = sp_%sArray_new();\n", rd, k);
      break;
    }
    case LIR_ARRAY_GET: {
      TyKind at = av->repr.as_ty;
      const char *k = lir_arr_cname(at);
      const char *nm = in->u.get.nil_msg ? in->u.get.nil_msg : "[]";
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ", ra, nm);
      if (at == TY_STR_ARRAY) buf_printf(b, "%s = sp_StrArray_get_e(%s, %s);\n", rd, ra, rb);
      else if (in->u.get.opt && (at == TY_INT_ARRAY || at == TY_FLOAT_ARRAY))
        buf_printf(b, "%s = sp_%sArray_oget(%s, %s);\n", rd, k, ra, rb);
      else
        buf_printf(b, "%s = sp_%sArray_get(%s, %s);\n", rd, k, ra, rb);
      break;
    }
    case LIR_ARRAY_SET: {
      TyKind at = av->repr.as_ty;
      const char *k = lir_arr_cname(at);
      int is_opt = (at == TY_INT_ARRAY || at == TY_FLOAT_ARRAY) && fn->vals[in->c_op].repr.kind == RK_OPT;
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"[]=\");\n  ", ra);
      if (ty_is_ptr_array(at))
        buf_printf(b, "sp_PtrArray_set_grow(%s, %s, %s);\n", ra, rb, rc);
      else {
        emit_elem_entry(b, 0, at, k, is_opt ? "oset" : "set", "");
        buf_printf(b, "(%s, %s, %s);\n", ra, rb, rc);
      }
      break;
    }
    case LIR_ARRAY_PUSH:
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ", ra, in->u.nil_msg);
      emit_array_push_call(b, repr_array_push(av->repr.as_ty, bv->repr), ra, rb);
      buf_puts(b, ";\n");
      break;
    case LIR_HASH_ALLOC:
      buf_printf(b, "%s = sp_%sHash_new();\n", rd, ty_hash_cname(in->u.ty));
      break;
    case LIR_HASH_GET: {
      TyKind ht = av->repr.as_ty;
      const char *hn = ty_hash_cname(ht);
      TyKind kt = ty_hash_key(ht);
      const char *nm = in->u.get.nil_msg ? in->u.get.nil_msg : "[]";
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ", ra, nm);
      if (in->u.get.opt) buf_printf(b, "%s = sp_%sHash_oget(%s, ", rd, hn, ra);
      else if (typed_elem_is_handle(ht)) buf_printf(b, "%s = sp_%sHash_get_e(%s, ", rd, hn, ra);
      else buf_printf(b, "%s = sp_%sHash_get(%s, ", rd, hn, ra);
      if (kt == TY_STRING) buf_printf(b, "sp_String_cstr_nil(%s));\n", rb);
      else buf_printf(b, "%s);\n", rb);
      break;
    }
    case LIR_HASH_SET: {
      TyKind ht = av->repr.as_ty;
      const char *hn = ty_hash_cname(ht);
      TyKind kt = ty_hash_key(ht);
      int is_opt = (ht == TY_STR_INT_HASH || ht == TY_INT_INT_HASH) && fn->vals[in->c_op].repr.kind == RK_OPT;
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"[]=\");\n  ", ra);
      if (!in->u.skip_frozen)
        buf_printf(b, "if (sp_gc_is_frozen(%s)) sp_raise_frozen_hash_at(%s, %s);\n  ", ra, ra, hash_box_cls(ht));
      emit_elem_entry(b, 1, ht, hn, is_opt ? "oset" : "set", "");
      if (kt == TY_STRING) buf_printf(b, "(%s, sp_String_cstr_nil(%s), %s);\n", ra, rb, rc);
      else buf_printf(b, "(%s, %s, %s);\n", ra, rb, rc);
      break;
    }
    case LIR_HASH_HAS_KEY: {
      TyKind ht = av->repr.as_ty;
      const char *hn = ty_hash_cname(ht);
      TyKind kt = ty_hash_key(ht);
      const char *nm = in->u.nil_msg ? in->u.nil_msg : "key?";
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ", ra, nm);
      if (kt == TY_STRING) buf_printf(b, "%s = sp_%sHash_has_key(%s, sp_String_cstr_nil(%s));\n", rd, hn, ra, rb);
      else buf_printf(b, "%s = sp_%sHash_has_key(%s, %s);\n", rd, hn, ra, rb);
      break;
    }
    case LIR_CALL_OP:
      emit_lir_call_op(ec, in, rd, ra, rb, rc, b);
      break;
    case LIR_CALL_MATH:
      if (in->b >= 0)
        buf_printf(b, "%s = %s(%s, %s);\n", rd, lir_math_c_fn(in->u.math.op), ra, rb);
      else
        buf_printf(b, "%s = %s(%s);\n", rd, lir_math_c_fn(in->u.math.op), ra);
      break;
    case LIR_CALL_DIRECT: {
      const LirCalleeDesc *cd = &fn->callees[in->u.call.callee_id];
      if (cd->abi.takes_self && cd->abi.self_kind == SA_SELF_PTR && !av->non_null)
        buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ",
                   ra, in->u.call.name ? in->u.call.name : "call");
      if (in->dst >= 0 && !cd->abi.ret_void) buf_printf(b, "%s = ", rd);
      buf_printf(b, "%s(", cd->c_name);
      int first = 1;
      if (cd->abi.takes_self_cls) {
        buf_printf(b, "((sp_Class){%d})", cd->self_cls_id);
        first = 0;
      }
      if (cd->abi.takes_self) {
        if (!first) buf_puts(b, ", ");
        buf_puts(b, cd->abi.self_kind == SA_SELF_NIL ? "0" : ra);
        first = 0;
      }
      for (int i = 0; i < in->nargs; i++) {
        if (!first) buf_puts(b, ", ");
        emit_lir_expr(ec, in->args[i], b);
        first = 0;
      }
      buf_puts(b, ");\n");
      if (in->dst >= 0 && cd->abi.ret_void) {
        buf_printf(b, "  %s = ", rd);
        emit_lir_val_zero(c, dv, b);
        buf_puts(b, ";\n");
      }
      break;
    }
    case LIR_OBJ_NEW: {
      const LirCtorDesc *ct = &fn->ctors[in->u.ctor_id];
      buf_printf(b, "%s = %s(", rd, ct->c_name);
      for (int i = 0; i < in->nargs; i++) {
        if (i) buf_puts(b, ", ");
        emit_lir_expr(ec, in->args[i], b);
      }
      buf_puts(b, ");\n");
      break;
    }
    case LIR_OBJ_CLS_ID: {
      const char *nm = in->u.nil_msg ? in->u.nil_msg : "call";
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ", ra, nm);
      buf_printf(b, "%s = %s->cls_id;\n", rd, ra);
      break;
    }
    case LIR_OBJ_CAST: {
      int tcid = ty_object_class(dv->repr.as_ty);
      buf_printf(b, "%s = (sp_%s *)%s;\n", rd, c->classes[tcid].c_name, ra);
      break;
    }
    case LIR_OBJ_FIELD_GET: {
      const LirFieldDesc *fd = &fn->fields[in->u.field.field_id];
      if (!av->non_null)
        buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ",
                   ra, in->u.field.nil_msg ? in->u.field.nil_msg : "call");
      if (fd->is_opt && fd->ivar_nilbit_idx >= 0)
        buf_printf(b, "%s = (%s->iv__nilb[%d] ? %s : %s(%s->%s));\n",
                   rd, ra, fd->ivar_nilbit_idx, oint_nil(fd->repr.as_ty),
                   oint_of(fd->repr.as_ty), ra, fd->c_field);
      else
        buf_printf(b, "%s = %s->%s;\n", rd, ra, fd->c_field);
      break;
    }
    case LIR_OBJ_FIELD_SET: {
      const LirFieldDesc *fd = &fn->fields[in->u.field.field_id];
      if (!av->non_null)
        buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ",
                   ra, in->u.field.nil_msg ? in->u.field.nil_msg : "call");
      if (fd->check_frozen) {
        if (fd->has_dyn_cls) {
          buf_printf(b, "if (SP_UNLIKELY(sp_gc_is_frozen((void *)%s))) sp_raise_frozen_obj(sp_box_obj((void *)%s, (int)%s->cls_id), "
                        "sp_str_concat3((&(\"\\xff\" \"can't modify frozen \")[1]), sp_class_to_s(((sp_Class){(int)%s->cls_id, NULL})), (&(\"\\xff\" \"\")[1])));\n  ",
                     ra, ra, ra, ra);
        }
        else {
          const char *rn = fd->ruby_cls_name ? fd->ruby_cls_name : "Object";
          buf_printf(b, "if (SP_UNLIKELY(sp_gc_is_frozen((void *)%s))) sp_raise_frozen_obj(sp_box_obj((void *)%s, %d), (&(\"\\xff\" \"can't modify frozen %s\")[1]));\n  ",
                     ra, ra, fd->recv_cid, rn);
        }
      }
      if (fd->is_opt && fd->ivar_nilbit_idx >= 0) {
        buf_printf(b, "%s->iv__nilb[%d] = %s.nil; %s->%s = %s.v;\n",
                   ra, fd->ivar_nilbit_idx, rb, ra, fd->c_field, rb);
      }
      else {
        const LirInst *def_b = (in->b >= 0 && in->b < fn->nvals) ? ec->def_inst[in->b] : NULL;
        int static_val = def_b && (def_b->op == LIR_CONST_NIL ||
                                   (def_b->op == LIR_CONST_STR && def_b->u.str.frozen));
        if (static_val && bv->gc_kind != LIR_GC_NONE)
          buf_printf(b, "SP_GC_STORE_STATIC(%s->%s, %s);\n", ra, fd->c_field, rb);
        else {
          if (bv->gc_kind != LIR_GC_NONE) buf_printf(b, "sp_gc_wb((void *)%s); ", ra);
          buf_printf(b, "%s->%s = %s;\n", ra, fd->c_field, rb);
        }
      }
      if (fd->c_mark_field) buf_printf(b, "  %s->%s = TRUE;\n", ra, fd->c_mark_field);
      break;
    }
    case LIR_PTR_EQ:
      buf_printf(b, "%s = ((void *)%s %s (void *)%s);\n", rd, ra, in->u.i ? "!=" : "==", rb);
      break;
    case LIR_EXC_POP:
      buf_puts(b, "sp_exc_top--;\n");
      break;
    case LIR_EXC_LAND:
      buf_puts(b, "sp_exc_top--; sp_gc_nroots = sp_exc_rootmark[sp_exc_top]; sp_rescue_sp = sp_rescue_mark[sp_exc_top];\n");
      break;
    case LIR_EXC_MATCH_STD:
      buf_printf(b, "%s = (sp_unwind_kind == SP_UNWIND_NONE && strcmp((const char *)sp_last_exc_cls, \"FiberKillSignal\") != 0 && sp_exc_is_standard_error(sp_exc_cls[sp_exc_top]));\n", rd);
      break;
    case LIR_EXC_RESCUE_ENTER:
      buf_puts(b, "{ sp_Exception *_ce = sp_exc_obj[sp_exc_top] ? (sp_Exception *)sp_exc_obj[sp_exc_top] : sp_exc_new_for_catch(sp_exc_cls[sp_exc_top], sp_exc_msg[sp_exc_top]); "
                  "sp_rescue_push((void *)_ce); sp_exc_take_backtrace(_ce); "
                  "if (!_ce->cause) { sp_gc_wb((void *)_ce); _ce->cause = (sp_Exception *)sp_pending_cause; } sp_pending_cause = NULL; }\n");
      break;
    case LIR_EXC_RESCUE_EXIT:
      buf_puts(b, "sp_rescue_sp--;\n");
      break;
    case LIR_EXC_SAVE:
      buf_printf(b, "if (sp_unwind_kind != SP_UNWIND_NONE) { %s = sp_box_nil(); } else { "
                    "sp_Exception *_se = (sp_Exception *)sp_exc_caught_obj(); "
                    "if (!_se) _se = sp_exc_new_for_catch(sp_exc_cls[sp_exc_top], sp_exc_msg[sp_exc_top]); "
                    "%s = sp_box_obj(_se, SP_BUILTIN_EXCEPTION); }\n", rd, rd);
      break;
    case LIR_ENSURE_ENTER: {
      int es = in->u.ensure_slot;
      buf_printf(b, "_luw%d = sp_unwind_pause(); _lic%d = sp_inflight_cause; _lrsp%d = sp_rescue_sp; "
                    "if (%s.tag == SP_TAG_OBJ) { sp_inflight_cause = %s.v.p; sp_rescue_push(%s.v.p); }\n",
                 es, es, es, ra, ra, ra);
      break;
    }
    case LIR_ENSURE_EXIT: {
      int es = in->u.ensure_slot;
      buf_printf(b, "sp_rescue_sp = _lrsp%d; sp_inflight_cause = _lic%d; sp_unwind_restore(&_luw%d);\n",
                 es, es, es);
      break;
    }
    default:
      assert(0 && "unhandled LirOp in emit_lir_inst");
      abort();
  }

  if (nogc_guard) buf_puts(b, "  sp_lir_nogc_leave();\n");
  free(rd);
  free(ra);
  free(rb);
  free(rc);
}

void lir_emit_c(Compiler *c, const LirFunc *fn, Buf *b) {
  LirFramePlan plan;
  lir_plan_frame(fn, &plan);
  const char *ferr = lir_verify_frame_plan(fn, &plan);
  if (ferr) {
    fprintf(stderr, "spinel: LIR frame plan verification failed: %s\n", ferr);
    lir_frame_plan_free(&plan);
    exit(1);
  }

  LirEmitCtx ec = { c, fn, fn->nvals, plan.def_inst, plan.inlined, plan.home };

  /* 1. Declare non-aliased, non-inlined, surviving physical homes once at function top. */
  for (int i = 0; i < fn->nvals; i++) {
    const LirVal *v = &fn->vals[i];
    if (plan.home[i] != i || !plan.defined[i] || v->alias_kind != LIR_ALIAS_NONE || plan.inlined[i])
      continue;
    buf_puts(b, "  ");
    emit_lir_val_ctype(c, v, b);
    buf_printf(b, " _lt%d = ", i);
    emit_lir_val_zero(c, v, b);
    buf_puts(b, ";\n");
  }
  /* 1b. Declare ensure-region unwind/cause save slots at function top. */
  for (int es = 0; es < fn->n_ensure_slots; es++) {
    buf_printf(b, "  sp_unwind_state _luw%d = {0}; void *_lic%d = NULL; int _lrsp%d = 0;\n", es, es, es);
    buf_printf(b, "  SP_GC_ROOT_RBVAL(_luw%d.value);\n", es);
  }
  int has_try = 0;
  for (int bi = 0; bi < fn->nblocks; bi++)
    if (fn->blocks[bi].term.kind == LIR_TERM_TRY) { has_try = 1; break; }
  /* 2. Shrink-wrap GC root registration (R3-5): when the prologue has no
        depth-1 roots and EVERY rooted physical home is defined & used strictly
        inside one non-entry terminal block `shrink_bb > 0` (e.g. recursive arm
        after an early leaf return like `bm_binary_trees#make_tree`), scope its
        SP_GC_ROOT calls inside `{ ... }` in that block so fast non-rooting
        paths skip GC frame setup completely. Disabled when has_try so all
        roots are registered before setjmp. */
  int shrink_bb = -1;
  if (!fn->has_prologue_roots && !has_try && plan.n_physical_roots > 0) {
    int cand = -1, ok = 1;
    for (int i = 0; i < fn->nvals && ok; i++) {
      const LirVal *v = &fn->vals[i];
      if (!plan.defined[i] || !v->needs_root || v->alias_kind != LIR_ALIAS_NONE) continue;
      int db = plan.def_bb[i];
      if (db <= 0 || plan.def_ii[i] < 0 || plan.end_ii[i] < 0) { ok = 0; break; }
      if (cand < 0) cand = db;
      else if (cand != db) { ok = 0; break; }
    }
    if (ok && cand > 0) {
      LirTermKind tk = fn->blocks[cand].term.kind;
      if (tk == LIR_TERM_RET || tk == LIR_TERM_RET_VOID) shrink_bb = cand;
    }
  }
  if (shrink_bb < 0) {
    for (int i = 0; i < fn->nvals; i++) {
      const LirVal *v = &fn->vals[i];
      if (plan.home[i] != i || !plan.defined[i] || !v->needs_root || v->alias_kind != LIR_ALIAS_NONE)
        continue;
      switch ((LirGcKind)v->gc_kind) {
        case LIR_GC_PTR:    buf_printf(b, "  SP_GC_ROOT(_lt%d);\n", i); break;
        case LIR_GC_RBVAL:  buf_printf(b, "  SP_GC_ROOT_RBVAL(_lt%d);\n", i); break;
        case LIR_GC_SRANGE: buf_printf(b, "  SP_GC_ROOT_SRANGE(_lt%d);\n", i); break;
        case LIR_GC_VOBJ:   assert(0 && "RK_VOBJ not yet supported in LIR"); abort();
        case LIR_GC_NONE:   break;
      }
    }
  }
  /* 3. Emit flat basic blocks linearly with parallel-copy edge lowering. */
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    if (bi > 0) buf_printf(b, "_bb%d: ;\n", bb->id);
    if (bi == shrink_bb) {
      buf_puts(b, "  {\n");
      for (int i = 0; i < fn->nvals; i++) {
        const LirVal *v = &fn->vals[i];
        if (plan.home[i] != i || !plan.defined[i] || !v->needs_root || v->alias_kind != LIR_ALIAS_NONE)
          continue;
        switch ((LirGcKind)v->gc_kind) {
          case LIR_GC_PTR:    buf_printf(b, "    SP_GC_ROOT(_lt%d);\n", i); break;
          case LIR_GC_RBVAL:  buf_printf(b, "    SP_GC_ROOT_RBVAL(_lt%d);\n", i); break;
          case LIR_GC_SRANGE: buf_printf(b, "    SP_GC_ROOT_SRANGE(_lt%d);\n", i); break;
          case LIR_GC_VOBJ:   assert(0 && "RK_VOBJ not yet supported in LIR"); abort();
          case LIR_GC_NONE:   break;
        }
      }
    }
    for (int ii = 0; ii < bb->ninsts; ii++)
      emit_lir_inst(&ec, &bb->insts[ii], b);
    if (c && bb->term.node >= 0) emit_line_directive(c, bb->term.node, b);
    switch (bb->term.kind) {
      case LIR_TERM_JMP:
        emit_lir_edge_args(&ec, &bb->term.edge, "  ", b);
        if (bb->term.edge.target != bi + 1)
          buf_printf(b, "  goto _bb%d;\n", bb->term.edge.target);
        break;
      case LIR_TERM_BRANCH:
        if (bb->term.edge.nargs == 0 && bb->term.else_edge.nargs == 0) {
          buf_puts(b, "  if (");
          emit_lir_expr(&ec, bb->term.cond, b);
          buf_printf(b, ") goto _bb%d; else goto _bb%d;\n",
                     bb->term.edge.target, bb->term.else_edge.target);
        }
        else {
          buf_puts(b, "  if (");
          emit_lir_expr(&ec, bb->term.cond, b);
          buf_puts(b, ") {\n");
          emit_lir_edge_args(&ec, &bb->term.edge, "    ", b);
          buf_printf(b, "    goto _bb%d;\n  } else {\n", bb->term.edge.target);
          emit_lir_edge_args(&ec, &bb->term.else_edge, "    ", b);
          buf_printf(b, "    goto _bb%d;\n  }\n", bb->term.else_edge.target);
        }
        break;
      case LIR_TERM_SWITCH:
        buf_puts(b, "  switch (");
        emit_lir_expr(&ec, bb->term.cond, b);
        buf_puts(b, ") {\n");
        for (int k = 0; k < bb->term.ncases; k++) {
          const LirEdge *ce = &bb->term.cases[k].edge;
          if (bb->term.cases[k].key == LLONG_MIN)
            buf_puts(b, "    case (-9223372036854775807LL - 1):");
          else
            buf_printf(b, "    case %lldLL:", bb->term.cases[k].key);
          if (ce->nargs == 0) {
            buf_printf(b, " goto _bb%d;\n", ce->target);
          }
          else {
            buf_puts(b, " {\n");
            emit_lir_edge_args(&ec, ce, "      ", b);
            buf_printf(b, "      goto _bb%d;\n    }\n", ce->target);
          }
        }
        if (bb->term.edge.nargs == 0) {
          buf_printf(b, "    default: goto _bb%d;\n  }\n", bb->term.edge.target);
        }
        else {
          buf_puts(b, "    default: {\n");
          emit_lir_edge_args(&ec, &bb->term.edge, "      ", b);
          buf_printf(b, "      goto _bb%d;\n    }\n  }\n", bb->term.edge.target);
        }
        break;
      case LIR_TERM_TRY:
        buf_puts(b, "  sp_exc_check_depth();\n"
                    "  sp_exc_rootmark[sp_exc_top] = sp_gc_nroots; sp_rescue_mark[sp_exc_top] = sp_rescue_sp;\n"
                    "  sp_exc_msg[sp_exc_top] = 0; sp_exc_obj[sp_exc_top] = 0; sp_exc_top++;\n");
        buf_printf(b, "  if (setjmp(sp_exc_stack[sp_exc_top - 1]) == 0) goto _bb%d; else goto _bb%d;\n",
                   bb->term.edge.target, bb->term.else_edge.target);
        break;
      case LIR_TERM_RET:
        buf_puts(b, "  return ");
        emit_lir_expr(&ec, bb->term.ret_val, b);
        buf_puts(b, ";\n");
        break;
      case LIR_TERM_RET_VOID:
        buf_puts(b, "  return;\n");
        break;
      case LIR_TERM_RERAISE:
        if (bb->term.ret_val >= 0) {
          char *rv = lir_expr_str(&ec, bb->term.ret_val);
          buf_printf(b, "  if (sp_unwind_kind != SP_UNWIND_NONE) sp_unwind_resume();\n"
                        "  else { sp_Exception *_re = (sp_Exception *)%s.v.p; sp_pending_exc_obj = _re; sp_reraise_continues = 1; sp_raise_cls(_re->cls_name, _re->msg); }\n",
                     rv);
          free(rv);
        }
        else {
          buf_puts(b, "  if (sp_unwind_kind != SP_UNWIND_NONE) sp_unwind_resume();\n"
                      "  else { sp_pending_exc_obj = sp_exc_obj[sp_exc_top]; sp_bt_keep = 1; sp_raise_cls(sp_exc_cls[sp_exc_top], sp_exc_msg[sp_exc_top]); }\n");
        }
        break;
      case LIR_TERM_UNREACHABLE:
      case LIR_TERM_NONE:
        buf_puts(b, "  SP_UNREACHABLE();\n");
        break;
    }
    if (bi == shrink_bb) buf_puts(b, "  }\n");
  }

  lir_frame_plan_free(&plan);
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
    buf_puts(b, (c && cid >= 0 && cid < c->nclasses && c->classes[cid].name) ? c->classes[cid].name : "Object");
  }
  else buf_puts(b, ty_name(r.as_ty));
}

static void lir_dump_slot(const LirFunc *fn, int slot_id, Buf *b) {
  if (slot_id < 0 || slot_id >= fn->nslots) { buf_puts(b, "slot?"); return; }
  const LirSlotDesc *sl = &fn->slots[slot_id];
  const char *dn = sl->debug_name ? sl->debug_name : (sl->c_name ? sl->c_name : "?");
  switch ((HolderKind)sl->kind) {
    case HK_LOCAL: buf_printf(b, "local#%d(%s)", sl->idx, dn); break;
    case HK_IVAR:  buf_printf(b, "ivar#%d.%d(%s)", sl->cid, sl->idx, dn); break;
    case HK_GVAR:  buf_printf(b, "gvar#%d($%s)", sl->idx, dn); break;
    case HK_CONST: buf_printf(b, "const(%s)", dn); break;
    default:       buf_puts(b, "slot?"); break;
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
  buf_printf(b, "fn %s(", (c && s) ? mc_method((Compiler *)c, s) : "<anon>");
  int first = 1;
  if (fn->abi.takes_self && s) {
    buf_printf(b, "self: %s", (c && s->class_id >= 0) ? c->classes[s->class_id].name : "Object");
    first = 0;
  }
  if (s) {
    for (int i = 0; i < s->nparams; i++) {
      const LocalVar *lv = s->pnames[i] ? scope_local(s, s->pnames[i]) : NULL;
      if (!first) buf_puts(b, ", ");
      first = 0;
      buf_printf(b, "%s: ", s->pnames[i] ? s->pnames[i] : "_");
      if (c && lv) lir_dump_repr(c, repr_of_slot(c, lv), b);
      else buf_puts(b, "poly");
    }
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
        case LIR_LOAD_SLOT:     buf_puts(b, "load_slot "); lir_dump_slot(fn, in->u.slot_id, b); break;
        case LIR_STORE_SLOT:    buf_puts(b, "store_slot "); lir_dump_slot(fn, in->u.slot_id, b); buf_printf(b, ", v%d", in->a); break;
        case LIR_BINOP:         buf_printf(b, "binop %s v%d, v%d", lir_binop_name(in->u.binop), in->a, in->b); break;
        case LIR_UNOP:          buf_printf(b, "unop %s v%d", lir_unop_name(in->u.unop), in->a); break;
        case LIR_BOX:           buf_printf(b, "box v%d", in->a); break;
        case LIR_UNBOX:         buf_printf(b, "unbox(%s) v%d", ty_name(in->u.ty), in->a); break;
        case LIR_INT_TO_FLOAT:  buf_printf(b, "int_to_float v%d", in->a); break;
        case LIR_OPT_WRAP:      buf_printf(b, "opt_wrap v%d", in->a); break;
        case LIR_OPT_UNWRAP:    buf_printf(b, "opt_unwrap v%d", in->a); break;
        case LIR_IS_NIL:        buf_printf(b, "is_nil v%d", in->a); break;
        case LIR_TRUTHY:        buf_printf(b, "truthy v%d", in->a); break;
        case LIR_TO_S:          buf_printf(b, "to_s v%d", in->a); break;
        case LIR_STR_APPEND:    buf_printf(b, "str_append%s v%d, v%d",
                                           in->u.str_append_allow_nil == 2 ? "_enc" :
                                           in->u.str_append_allow_nil == 1 ? "_nil" : "", in->a, in->b); break;
        case LIR_KERNEL_PUTS:   if (in->a < 0) buf_puts(b, "kernel_puts"); else buf_printf(b, "kernel_puts v%d", in->a); break;
        case LIR_KERNEL_P:      buf_printf(b, "kernel_p%s v%d", in->u.i ? "_flush" : "", in->a); break;
        case LIR_ARRAY_ALLOC:   buf_printf(b, "array_alloc(%s, cap=%d)", ty_name(in->u.alloc.ty), in->u.alloc.cap); break;
        case LIR_ARRAY_GET:     buf_printf(b, "array_get%s v%d, v%d", in->u.get.opt ? "_opt" : "", in->a, in->b); break;
        case LIR_ARRAY_SET:     buf_printf(b, "array_set v%d, v%d, v%d", in->a, in->b, in->c_op); break;
        case LIR_ARRAY_PUSH:    buf_printf(b, "array_push %s v%d, v%d", in->u.nil_msg ? in->u.nil_msg : "<init>", in->a, in->b); break;
        case LIR_HASH_ALLOC:    buf_printf(b, "hash_alloc(%s)", ty_name(in->u.ty)); break;
        case LIR_HASH_GET:      buf_printf(b, "hash_get%s v%d, v%d", in->u.get.opt ? "_opt" : "", in->a, in->b); break;
        case LIR_HASH_SET:      buf_printf(b, "hash_set v%d, v%d, v%d", in->a, in->b, in->c_op); break;
        case LIR_HASH_HAS_KEY:  buf_printf(b, "hash_has_key v%d, v%d", in->a, in->b); break;
        case LIR_CALL_DIRECT: {
          const char *cn = (in->u.call.callee_id >= 0 && in->u.call.callee_id < fn->ncallees &&
                            fn->callees[in->u.call.callee_id].c_name)
                             ? fn->callees[in->u.call.callee_id].c_name : "?";
          buf_printf(b, "call %s(", cn);
          if (in->a >= 0) buf_printf(b, "v%d%s", in->a, in->nargs ? ", " : "");
          for (int k = 0; k < in->nargs; k++) buf_printf(b, "%sv%d", k ? ", " : "", in->args[k]);
          buf_puts(b, ")");
          break;
        }
        case LIR_CALL_OP: {
          const BuiltinOp *row = in->u.bop.row;
          buf_printf(b, "call_op %s.%s%s(v%d",
                     ty_name(fn->vals[in->a].repr.as_ty),
                     row && row->name ? row->name : "?",
                     in->u.bop.opt ? "_opt" : "", in->a);
          if (in->b >= 0) buf_printf(b, ", v%d", in->b);
          if (in->c_op >= 0) buf_printf(b, ", v%d", in->c_op);
          buf_puts(b, ")");
          break;
        }
        case LIR_CALL_MATH:
          if (in->b >= 0) buf_printf(b, "call_math %s(v%d, v%d)", lir_math_c_fn(in->u.math.op), in->a, in->b);
          else buf_printf(b, "call_math %s(v%d)", lir_math_c_fn(in->u.math.op), in->a);
          break;
        case LIR_OBJ_NEW: {
          const char *cn = (in->u.ctor_id >= 0 && in->u.ctor_id < fn->nctors &&
                            fn->ctors[in->u.ctor_id].c_name)
                             ? fn->ctors[in->u.ctor_id].c_name : "?";
          buf_printf(b, "obj_new %s(", cn);
          for (int k = 0; k < in->nargs; k++) buf_printf(b, "%sv%d", k ? ", " : "", in->args[k]);
          buf_puts(b, ")");
          break;
        }
        case LIR_OBJ_CLS_ID:
          buf_printf(b, "obj_cls_id v%d", in->a);
          break;
        case LIR_OBJ_CAST:
          buf_printf(b, "obj_cast(%s) v%d", ty_name(fn->vals[in->dst].repr.as_ty), in->a);
          break;
        case LIR_OBJ_FIELD_GET: {
          const char *cf = (in->u.field.field_id >= 0 && in->u.field.field_id < fn->nfields &&
                            fn->fields[in->u.field.field_id].c_field)
                             ? fn->fields[in->u.field.field_id].c_field : "?";
          buf_printf(b, "obj_field_get v%d.%s", in->a, cf);
          break;
        }
        case LIR_OBJ_FIELD_SET: {
          const char *cf = (in->u.field.field_id >= 0 && in->u.field.field_id < fn->nfields &&
                            fn->fields[in->u.field.field_id].c_field)
                             ? fn->fields[in->u.field.field_id].c_field : "?";
          buf_printf(b, "obj_field_set v%d.%s, v%d", in->a, cf, in->b);
          break;
        }
        case LIR_PTR_EQ:
          buf_printf(b, "ptr_%s v%d, v%d", in->u.i ? "ne" : "eq", in->a, in->b);
          break;
        case LIR_LOOP_POLL:        buf_printf(b, "loop_poll(0x%x)", (unsigned)in->u.poll_flags); break;
        case LIR_EXC_POP:          buf_puts(b, "exc_pop"); break;
        case LIR_EXC_LAND:         buf_puts(b, "exc_land"); break;
        case LIR_EXC_MATCH_STD:    buf_puts(b, "exc_match_std"); break;
        case LIR_EXC_RESCUE_ENTER: buf_puts(b, "exc_rescue_enter"); break;
        case LIR_EXC_RESCUE_EXIT:  buf_puts(b, "exc_rescue_exit"); break;
        case LIR_EXC_SAVE:         buf_puts(b, "exc_save"); break;
        case LIR_ENSURE_ENTER:     buf_printf(b, "ensure_enter #%d, v%d", in->u.ensure_slot, in->a); break;
        case LIR_ENSURE_EXIT:      buf_printf(b, "ensure_exit #%d", in->u.ensure_slot); break;
      }
      buf_puts(b, "\n");
    }
    buf_puts(b, "    ");
    switch (bb->term.kind) {
      case LIR_TERM_JMP:         buf_puts(b, "jmp "); lir_dump_edge(&bb->term.edge, b); break;
      case LIR_TERM_BRANCH:
        buf_printf(b, "br v%d, ", bb->term.cond);
        lir_dump_edge(&bb->term.edge, b);
        buf_puts(b, ", ");
        lir_dump_edge(&bb->term.else_edge, b);
        break;
      case LIR_TERM_TRY:
        buf_puts(b, "try ");
        lir_dump_edge(&bb->term.edge, b);
        buf_puts(b, " catch ");
        lir_dump_edge(&bb->term.else_edge, b);
        break;
      case LIR_TERM_SWITCH:
        buf_printf(b, "switch v%d [", bb->term.cond);
        for (int k = 0; k < bb->term.ncases; k++) {
          buf_printf(b, "%s%lld->", k ? ", " : "", bb->term.cases[k].key);
          lir_dump_edge(&bb->term.cases[k].edge, b);
        }
        buf_puts(b, "] default ");
        lir_dump_edge(&bb->term.edge, b);
        break;
      case LIR_TERM_RET:         buf_printf(b, "ret v%d", bb->term.ret_val); break;
      case LIR_TERM_RET_VOID:    buf_puts(b, "ret_void"); break;
      case LIR_TERM_RERAISE:
        if (bb->term.ret_val >= 0) buf_printf(b, "reraise v%d", bb->term.ret_val);
        else buf_puts(b, "reraise");
        break;
      case LIR_TERM_UNREACHABLE: buf_puts(b, "unreachable"); break;
      case LIR_TERM_NONE:        buf_puts(b, "<unterminated>"); break;
    }
    buf_puts(b, "\n");
  }
}
