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
  const unsigned char *spec_add;
  const unsigned char *dead_hc_load;
  const LirInst *const *fused_uw;
  int nhc;
  int hc_slot[4];
  TyKind hc_ty[4];
} LirEmitCtx;

static void emit_lir_hc_reload(const LirEmitCtx *ec, const char *ind, Buf *b) {
  for (int k = 0; k < ec->nhc; k++) {
    const LirSlotDesc *sl = &ec->fn->slots[ec->hc_slot[k]];
    if (ec->hc_ty[k] == TY_FLOAT_ARRAY) {
      buf_printf(b, "%s_hca%d = %s; _hcd%d = _hca%d ? _hca%d->data : NULL; _hcn%d = _hca%d ? SP_FLOAT_NILFREE_LEN(_hca%d) : 0;\n",
                 ind, k, sl->c_name, k, k, k, k, k, k);
    }
    else {
      buf_printf(b, "%s_hca%d = %s; _hcd%d = _hca%d ? (_hca%d->data + _hca%d->start) : NULL; _hcn%d = _hca%d ? SP_INT_NILFREE_LEN(_hca%d) : 0;\n",
                 ind, k, sl->c_name, k, k, k, k, k, k, k);
    }
  }
}

static int lir_find_hc_idx(const LirEmitCtx *ec, int val_id) {
  if (ec->nhc <= 0 || val_id < 0 || val_id >= ec->fn->nvals) return -1;
  const LirInst *def = ec->def_inst[val_id];
  if (!def || def->op != LIR_LOAD_SLOT) return -1;
  for (int k = 0; k < ec->nhc; k++)
    if (ec->hc_slot[k] == def->u.slot_id) return k;
  return -1;
}

static void emit_lir_val_zero(Compiler *c, const LirVal *v, Buf *b) {
  Repr r = v->repr;
  if (r.kind == RK_BOXED || r.as_ty == TY_POLY || r.as_ty == TY_NIL) { buf_puts(b, "sp_box_nil()"); return; }
  if (r.kind == RK_OPT) { buf_puts(b, oint_nil(r.as_ty)); return; }
  if (r.as_ty == TY_INT) { buf_puts(b, "0LL"); return; }
  if (r.as_ty == TY_FLOAT) { buf_puts(b, "0.0"); return; }
  if (r.as_ty == TY_BOOL) { buf_puts(b, "false"); return; }
  if (r.as_ty == TY_SYMBOL) { buf_puts(b, "((sp_sym)-1)"); return; }
  if (r.as_ty == TY_CLASS) { buf_puts(b, "SP_CLASS_NIL"); return; }
  if (r.as_ty == TY_RANGE) { buf_puts(b, "((sp_Range){0})"); return; }
  if (r.as_ty == TY_STRING || r.as_ty == TY_FIBER || r.as_ty == TY_METHOD ||
      r.as_ty == TY_PROC || r.as_ty == TY_EXCEPTION) { buf_puts(b, "NULL"); return; }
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
    case LIR_CONST_CLASS:
      if (in->u.cls.name)
        buf_printf(b, "((sp_Class){%d, SPL(\"%s\")})", in->u.cls.id, in->u.cls.name);
      else
        buf_printf(b, "((sp_Class){%d, NULL})", in->u.cls.id);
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
      else if (av->repr.kind == RK_PTR) {
        if (av->non_null) buf_puts(b, "false");
        else { buf_puts(b, "("); emit_lir_expr(ec, in->a, b); buf_puts(b, " == NULL)"); }
      }
      else if (av->repr.kind == RK_BOXED) { buf_puts(b, "(("); emit_lir_expr(ec, in->a, b); buf_puts(b, ").tag == SP_TAG_NIL)"); }
      else if (av->repr.as_ty == TY_SYMBOL) {
        if (av->non_null) buf_puts(b, "false");
        else { buf_puts(b, "("); emit_lir_expr(ec, in->a, b); buf_puts(b, " == (sp_sym)-1)"); }
      }
      else if (av->repr.as_ty == TY_CLASS) {
        if (av->non_null) buf_puts(b, "false");
        else { buf_puts(b, "sp_class_nil_p("); emit_lir_expr(ec, in->a, b); buf_puts(b, ")"); }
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
      else if (av->repr.as_ty == TY_CLASS) {
        if (av->non_null) buf_puts(b, "true");
        else { buf_puts(b, "!sp_class_nil_p("); emit_lir_expr(ec, in->a, b); buf_puts(b, ")"); }
      }
      else if (av->repr.kind == RK_SCALAR || av->repr.kind == RK_STRUCT || av->non_null) buf_puts(b, "true");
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

typedef enum {
  LBP_A_RAW = 0,     /* ra */
  LBP_A_CSTR,        /* sp_String_cstr(ra) */
  LBP_A_ADDR,        /* &ra */
  LBP_B_NONE = 0,
  LBP_B_RAW,         /* , rb */
  LBP_B_CSTR_NIL,    /* , sp_String_cstr_nil(rb) */
  LBP_B_ZERO,        /* , 0 */
  LBP_B_SIXTEEN,     /* , 16 */
  LBP_B_BOX_NIL,     /* , sp_box_nil() */
  LBP_B_BOX_NIL_ZERO,/* , sp_box_nil(), 0 */
  LBP_B_NIL_MSG      /* , "<written_sel>" */
} LirBopArgMode;

typedef struct {
  BopPrim prim;
  const char *prefix; /* optional cast/wrapper prefix before fn( */
  const char *fn;
  const char *suffix; /* optional closing paren after fn(...) */
  unsigned char amode;
  unsigned char bmode;
  unsigned char tu_poly;
} LirBopSimpleSpec;

static int emit_lir_simple_bop(const BuiltinOp *row, const char *rd,
                               const char *ra, const char *rb, const char *nm, Buf *b) {
  static const LirBopSimpleSpec tbl[] = {
    { BP_STR_PLUS,        "", "sp_str_plus_h",         "",  LBP_A_RAW,  LBP_B_RAW,          0 },
    { BP_STR_LEN,         "(sp_int)", "sp_str_length", "",  LBP_A_CSTR, LBP_B_NONE,         0 },
    { BP_STR_GETBYTE,     "", "sp_str_getbyte_opt",    "",  LBP_A_CSTR, LBP_B_RAW,          0 },
    { BP_STR_START_WITH,  "", "sp_str_start_with",     "",  LBP_A_CSTR, LBP_B_CSTR_NIL,     0 },
    { BP_STR_DUP,         "", "sp_String_dup_h",       "",  LBP_A_RAW,  LBP_B_ZERO,         0 },
    { BP_STR_MUL,         "sp_String_new_fresh(", "sp_str_repeat", ")", LBP_A_CSTR, LBP_B_RAW, 0 },
    { BP_STR_SPLIT,       "", "sp_str_split_drop_trailing", "", LBP_A_CSTR, LBP_B_CSTR_NIL, 0 },
    { BP_STR_SUM,         "", "sp_str_sum_bits",       "",  LBP_A_CSTR, LBP_B_SIXTEEN,      0 },
    { BP_INT_BIT,         "", "sp_int_bit",            "",  LBP_A_RAW,  LBP_B_RAW,          0 },
    { BP_FIBER_RESUME,    "", "sp_Fiber_resume_n",     "",  LBP_A_RAW,  LBP_B_BOX_NIL_ZERO, 1 },
    { BP_RANGE_TO_A,      "", "sp_range_to_ia",        "",  LBP_A_RAW,  LBP_B_NONE,         0 },
    { BP_RANGE_COVER_POLY,"", "sp_range_cover_poly",   "",  LBP_A_ADDR, LBP_B_RAW,          1 },
    { BP_EQ,              "", "sp_poly_eq",            "",  LBP_A_RAW,  LBP_B_RAW,          1 },
    { BP_NE,              "!", "sp_poly_eq",           "",  LBP_A_RAW,  LBP_B_RAW,          1 },
    { BP_ADD,             "", "sp_poly_add",           "",  LBP_A_RAW,  LBP_B_RAW,          1 },
    { BP_SUB,             "", "sp_poly_sub",           "",  LBP_A_RAW,  LBP_B_RAW,          1 },
    { BP_MUL,             "", "sp_poly_mul",           "",  LBP_A_RAW,  LBP_B_RAW,          1 },
    { BP_DIV,             "", "sp_poly_div",           "",  LBP_A_RAW,  LBP_B_RAW,          1 },
    { BP_MOD,             "", "sp_poly_mod",           "",  LBP_A_RAW,  LBP_B_RAW,          1 },
    { BP_SHL,             "", "sp_poly_shl",           "",  LBP_A_RAW,  LBP_B_RAW,          1 },
    { BP_SHR,             "", "sp_poly_shr",           "",  LBP_A_RAW,  LBP_B_RAW,          1 },
    { BP_LT,              "", "sp_poly_lt",            "",  LBP_A_RAW,  LBP_B_RAW,          1 },
    { BP_LE,              "", "sp_poly_le",            "",  LBP_A_RAW,  LBP_B_RAW,          1 },
    { BP_GT,              "", "sp_poly_gt",            "",  LBP_A_RAW,  LBP_B_RAW,          1 },
    { BP_GE,              "", "sp_poly_ge",            "",  LBP_A_RAW,  LBP_B_RAW,          1 },
    { BP_POLY_TO_I,       "", "sp_poly_to_i_meth",     "",  LBP_A_RAW,  LBP_B_NONE,         1 },
    { BP_POLY_TO_F,       "", "sp_poly_to_f_meth",     "",  LBP_A_RAW,  LBP_B_NONE,         1 },
    { BP_POLY_TILDE,      "", "sp_poly_tilde",         "",  LBP_A_RAW,  LBP_B_BOX_NIL,      1 },
    { BP_POLY_ABS,        "", "sp_poly_abs_sel",       "",  LBP_A_RAW,  LBP_B_NIL_MSG,      1 }
  };
  for (size_t i = 0; i < sizeof tbl / sizeof tbl[0]; i++) {
    if (tbl[i].prim != row->prim) continue;
    if (tbl[i].tu_poly) g_cgp.tu_poly_values = 1;
    buf_printf(b, "%s = %s%s(", rd, tbl[i].prefix, tbl[i].fn);
    if (tbl[i].amode == LBP_A_CSTR) buf_printf(b, "sp_String_cstr(%s)", ra);
    else if (tbl[i].amode == LBP_A_ADDR) buf_printf(b, "&%s", ra);
    else buf_puts(b, ra);
    if (tbl[i].bmode == LBP_B_RAW) buf_printf(b, ", %s", rb);
    else if (tbl[i].bmode == LBP_B_CSTR_NIL) buf_printf(b, ", sp_String_cstr_nil(%s)", rb);
    else if (tbl[i].bmode == LBP_B_ZERO) buf_puts(b, ", 0");
    else if (tbl[i].bmode == LBP_B_SIXTEEN) buf_puts(b, ", 16");
    else if (tbl[i].bmode == LBP_B_BOX_NIL) buf_puts(b, ", sp_box_nil()");
    else if (tbl[i].bmode == LBP_B_BOX_NIL_ZERO) buf_puts(b, ", sp_box_nil(), 0");
    else if (tbl[i].bmode == LBP_B_NIL_MSG) buf_printf(b, ", \"%s\"", nm ? nm : row->name);
    buf_printf(b, ")%s;\n", tbl[i].suffix);
    return 1;
  }
  return 0;
}

static void emit_lir_plain_template(const LirFunc *fn, const LirInst *in,
                                    const BuiltinOp *row, const char *rd,
                                    const char *ra, const char *rb, const char *rc, Buf *b) {
  const LirVal *av = &fn->vals[in->a];
  BopPlainTmpl pt;
  int ok = bop_is_plain_template(row, &pt);
  assert(ok && "expected plain BOPE_TEMPLATE row");
  (void)ok;
  Buf rsub = {0}, a0 = {0}, a1 = {0};
  const char *rbytes = ra;
  if (!pt.uses_handle && av->repr.as_ty == TY_STRING) {
    buf_printf(&rsub, "sp_String_cstr(%s)", ra);
    rbytes = rsub.p;
  }
  const char *arg_s[2] = { rb, rc };
  int arg_v[2] = { in->b, in->c_op };
  Buf *ab[2] = { &a0, &a1 };
  for (int k = 0; k < pt.nargs; k++) {
    if (pt.arg_kind[k] == 's') {
      buf_printf(ab[k], "%s(%s)",
                 fn->vals[arg_v[k]].non_null ? "sp_String_cstr" : "sp_String_cstr_nil",
                 arg_s[k]);
      arg_s[k] = ab[k]->p;
    }
  }
  const char *ak = pt.uses_arr ? array_iter_kind(av->repr.as_ty) : NULL;
  const char *hk = pt.uses_hash ? ty_hash_cname(av->repr.as_ty) : NULL;
  BopPlainArgs pa = {
    pt.uses_handle ? NULL : rbytes,
    pt.uses_handle ? ra : NULL,
    ak, hk, { arg_s[0], arg_s[1] }
  };
  buf_printf(b, "%s = ", rd);
  bop_emit_plain_template(row, &pa, 1, b);
  buf_puts(b, ";\n");
  free(rsub.p); free(a0.p); free(a1.p);
}

static void emit_lir_call_op(const LirEmitCtx *ec, const LirInst *in,
                             const char *rd, const char *ra, const char *rb, const char *rc, Buf *b) {
  const LirFunc *fn = ec->fn;
  const LirVal *av = &fn->vals[in->a];
  const LirVal *dv = &fn->vals[in->dst];
  const BuiltinOp *row = in->u.bop.row;
  const char *nm = in->u.bop.nil_msg ? in->u.bop.nil_msg : (row && row->name ? row->name : "call");
  if (av->repr.kind == RK_PTR && !av->non_null &&
      row->prim != BP_STR_TO_I && row->prim != BP_ARR_DUP &&
      row->prim != BP_ARR_EQ && row->prim != BP_ARR_NE)
    buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ", ra, nm);
  else if (av->repr.as_ty == TY_SYMBOL && !av->non_null)
    buf_printf(b, "if (SP_UNLIKELY(%s == (sp_sym)-1)) sp_nil_recv(\"%s\");\n  ", ra, nm);
  if (emit_lir_simple_bop(row, rd, ra, rb, nm, b)) return;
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
      const char *k = array_iter_kind(at);
      const char *ix = (row->prim == BP_ARR_FIRST) ? "0LL" : "-1LL";
      if (at == TY_STR_ARRAY) buf_printf(b, "%s = sp_StrArray_get_e(%s, %s);\n", rd, ra, ix);
      else if (in->u.bop.opt) buf_printf(b, "%s = sp_%sArray_oget(%s, %s);\n", rd, k, ra, ix);
      else buf_printf(b, "%s = sp_%sArray_get(%s, %s);\n", rd, k, ra, ix);
      return;
    }
    case BP_ARR_CLEAR: {
      TyKind at = av->repr.as_ty;
      buf_printf(b, "if (SP_UNLIKELY(%s->frozen)) sp_raise_frozen_array_at(%s, %s);\n  ",
                 ra, ra, array_frozen_cls(at));
      if (at == TY_INT_ARRAY) buf_printf(b, "sp_IntArray_cut(%s, 0);\n  ", ra);
      else if (at == TY_FLOAT_ARRAY) buf_printf(b, "sp_FloatArray_cut(%s, 0);\n  ", ra);
      else buf_printf(b, "%s->len = 0;\n  ", ra);
      buf_printf(b, "%s = %s;\n", rd, ra);
      return;
    }
    case BP_ARR_ROTATE_BANG: {
      const char *k = array_iter_kind(av->repr.as_ty);
      buf_printf(b, "sp_%sArray_rotate_bang(%s, %s);\n  %s = %s;\n", k, ra, rb, rd, ra);
      return;
    }
    case BP_ARR_FILL: {
      TyKind at = av->repr.as_ty;
      buf_printf(b, "if (SP_UNLIKELY(%s->frozen)) sp_raise_frozen_array_at(%s, %s);\n  ",
                 ra, ra, array_frozen_cls(at));
      if (at == TY_INT_ARRAY)
        buf_printf(b, "sp_IntArray_fill_span(%s, 0, %s->len, %s);\n  %s = %s;\n", ra, ra, rb, rd, ra);
      else if (at == TY_FLOAT_ARRAY)
        buf_printf(b, "sp_FloatArray_fill_span(%s, 0, %s->len, %s);\n  %s = %s;\n", ra, ra, rb, rd, ra);
      else if (at == TY_STR_ARRAY)
        buf_printf(b, "for (sp_int _fi = 0; _fi < %s->len; _fi++) sp_StrArray_set_e(%s, _fi, %s);\n  %s = %s;\n",
                   ra, ra, rb, rd, ra);
      else
        buf_printf(b, "for (sp_int _fi = 0; _fi < %s->len; _fi++) sp_PolyArray_set(%s, _fi, %s);\n  %s = %s;\n",
                   ra, ra, rb, rd, ra);
      return;
    }
    case BP_ARR_MUL: {
      TyKind at = av->repr.as_ty;
      if (at == TY_POLY_ARRAY)
        buf_printf(b, "%s = sp_poly_array_repeat(sp_box_poly_array(%s), %s);\n", rd, ra, rb);
      else
        buf_printf(b, "%s = sp_%sArray_repeat(%s, %s);\n", rd, array_iter_kind(at), ra, rb);
      return;
    }
    case BP_ARR_JOIN: {
      const char *k = array_iter_kind(av->repr.as_ty);
      if (in->b >= 0) {
        if (fn->vals[in->b].non_null)
          buf_printf(b, "%s = sp_String_new_fresh(sp_%sArray_join(%s, sp_String_cstr(%s)));\n", rd, k, ra, rb);
        else
          buf_printf(b, "%s = sp_String_new_fresh(sp_%sArray_join(%s, %s ? sp_String_cstr(%s) : NULL));\n", rd, k, ra, rb, rb);
      }
      else {
        buf_printf(b, "%s = sp_String_new_fresh(sp_%sArray_join(%s, NULL));\n", rd, k, ra);
      }
      return;
    }
    case BP_ARR_CONCAT: {
      TyKind at = av->repr.as_ty;
      buf_printf(b, "if (SP_UNLIKELY(%s->frozen)) sp_raise_frozen_array_at(%s, %s);\n  ",
                 ra, ra, array_frozen_cls(at));
      if (!fn->vals[in->b].non_null)
        buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_raise_cls(\"TypeError\", \"no implicit conversion of nil into Array\");\n  ", rb);
      if (at == TY_INT_ARRAY)
        buf_printf(b, "sp_IntArray_append_o(%s, %s);\n  %s = %s;\n", ra, rb, rd, ra);
      else if (at == TY_FLOAT_ARRAY)
        buf_printf(b, "{ sp_int _cl = %s->len; for (sp_int _ci = 0; _ci < _cl; _ci++) sp_FloatArray_push_o(%s, sp_FloatArray_oget(%s, _ci)); }\n  %s = %s;\n",
                   rb, ra, rb, rd, ra);
      else if (at == TY_STR_ARRAY)
        buf_printf(b, "{ sp_int _cl = %s->len; for (sp_int _ci = 0; _ci < _cl; _ci++) sp_StrArray_push_e(%s, sp_StrArray_get_e(%s, _ci)); }\n  %s = %s;\n",
                   rb, ra, rb, rd, ra);
      else
        buf_printf(b, "sp_PolyArray_append_all(%s, %s);\n  %s = %s;\n", ra, rb, rd, ra);
      return;
    }
    case BP_ARR_SLICE_BANG2: {
      const char *k = array_iter_kind(av->repr.as_ty);
      buf_printf(b, "%s = sp_%sArray_slice_bang(%s, %s, %s->frozen ? %s : sp_ary_slice_len_chk(%s, %s, %s->len));\n",
                 rd, k, ra, rb, ra, rc, rb, rc, ra);
      return;
    }
    case BP_ARR_REVERSE_BANG: {
      const char *k = array_iter_kind(av->repr.as_ty);
      buf_printf(b, "sp_%sArray_reverse_bang(%s);\n  %s = %s;\n", k, ra, rd, ra);
      return;
    }
    case BP_ARR_POP:
    case BP_ARR_SHIFT: {
      TyKind at = av->repr.as_ty;
      const char *k = array_iter_kind(at);
      const char *op = (row->prim == BP_ARR_POP) ? "pop" : "shift";
      buf_printf(b, "%s = ", rd);
      emit_elem_entry(b, 0, at, k, op, (at == TY_INT_ARRAY || at == TY_FLOAT_ARRAY) ? "_o" : "");
      buf_printf(b, "(%s);\n", ra);
      return;
    }
    case BP_ARR_EQ:
    case BP_ARR_NE: {
      TyKind at = av->repr.as_ty;
      const char *k = array_iter_kind(at);
      if (at == TY_POLY_ARRAY) g_cgp.tu_poly_values = 1;
      buf_printf(b, "%s = %ssp_%sArray_eq(%s, %s);\n",
                 rd, row->prim == BP_ARR_NE ? "!" : "", k, ra, rb);
      return;
    }
    case BP_ARR_MIN:
    case BP_ARR_MAX: {
      TyKind at = av->repr.as_ty;
      int want_max = (row->prim == BP_ARR_MAX);
      const char *op = want_max ? "max" : "min";
      if (at == TY_POLY_ARRAY) {
        g_cgp.tu_poly_values = 1;
        if (in->u.bop.lit) buf_printf(b, "%s = sp_PolyArray_minmax_lit(%s, %d);\n", rd, ra, want_max);
        else buf_printf(b, "%s = sp_PolyArray_%s(%s);\n", rd, op, ra);
      }
      else if (at == TY_INT_ARRAY || at == TY_FLOAT_ARRAY) {
        const char *k = array_iter_kind(at);
        buf_printf(b, "%s = ", rd);
        emit_elem_entry(b, 0, at, k, op, "_o");
        if (in->u.bop.lit)
          buf_printf(b, "(sp_%sArray_nil_lit_if_flagged(%s, %d));\n", k, ra, want_max);
        else
          buf_printf(b, "(sp_%sArray_nil_cmp_if_flagged(%s));\n", k, ra);
      }
      else {
        buf_printf(b, "%s = ", rd);
        emit_elem_entry(b, 0, at, "Str", op, "");
        buf_printf(b, "(%s);\n", ra);
      }
      return;
    }
    case BP_ARR_INCLUDE: {
      TyKind at = av->repr.as_ty;
      const LirVal *bv = &fn->vals[in->b];
      if (at == TY_POLY_ARRAY) {
        g_cgp.tu_poly_values = 1;
        buf_printf(b, "%s = sp_PolyArray_include(%s, %s);\n", rd, ra, rb);
      }
      else if (bv->repr.kind == RK_BOXED) {
        g_cgp.tu_poly_values = 1;
        buf_printf(b, "%s = sp_poly_arr_include_eq(sp_box_nullable_obj((void *)%s, %s), %s);\n",
                   rd, ra, array_frozen_cls(at), rb);
      }
      else if (at == TY_INT_ARRAY) {
        if (bv->repr.kind == RK_OPT) buf_printf(b, "%s = sp_IntArray_include_o(%s, %s);\n", rd, ra, rb);
        else buf_printf(b, "%s = sp_IntArray_include(%s, %s);\n", rd, ra, rb);
      }
      else if (at == TY_FLOAT_ARRAY) {
        if (bv->repr.kind == RK_OPT) buf_printf(b, "%s = sp_FloatArray_include_o(%s, %s);\n", rd, ra, rb);
        else buf_printf(b, "%s = sp_FloatArray_include(%s, %s);\n", rd, ra, rb);
      }
      else {
        if (bv->non_null) buf_printf(b, "%s = sp_StrArray_include(%s, sp_String_cstr(%s));\n", rd, ra, rb);
        else buf_printf(b, "%s = sp_StrArray_include(%s, %s ? sp_String_cstr(%s) : NULL);\n", rd, ra, rb, rb);
      }
      return;
    }
    case BP_FLOAT_TO_INT:
      if (dv->repr.kind == RK_BOXED)
        buf_printf(b, "%s = sp_box_f_to_int(%s);\n", rd, ra);
      else
        buf_printf(b, "%s = sp_float_to_i_checked(%s);\n", rd, ra);
      return;
    case BP_STR_SLICE:
      if (in->c_op < 0)
        buf_printf(b, "%s = sp_String_new_fresh(sp_str_char_at_or_nil(sp_String_cstr(%s), %s));\n", rd, ra, rb);
      else
        buf_printf(b, "%s = sp_String_new_fresh(sp_str_sub_range(sp_String_cstr(%s), %s, %s));\n", rd, ra, rb, rc);
      return;
    case BP_STR_TO_I:
      if (av->non_null)
        buf_printf(b, "%s = sp_str_to_i_cruby(sp_String_cstr(%s));\n", rd, ra);
      else
        buf_printf(b, "%s = (%s ? sp_str_to_i_cruby(sp_String_cstr(%s)) : 0LL);\n", rd, ra, ra);
      return;
    case BP_STR_INDEX:
      if (!fn->vals[in->b].non_null)
        buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_raise_cls(\"TypeError\", \"no implicit conversion of nil into String\");\n  ", rb);
      if (in->c_op < 0)
        buf_printf(b, "%s = sp_str_index_opt(sp_String_cstr(%s), sp_String_cstr(%s));\n", rd, ra, rb);
      else
        buf_printf(b, "%s = sp_str_index_from_opt(sp_String_cstr(%s), sp_String_cstr(%s), %s);\n", rd, ra, rb, rc);
      return;
    case BP_STR_GSUB2:
      if (!fn->vals[in->b].non_null)
        buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_raise_cls(\"TypeError\", \"no implicit conversion of nil into String\");\n  ", rb);
      if (!fn->vals[in->c_op].non_null)
        buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_raise_cls(\"TypeError\", \"no implicit conversion of nil into String\");\n  ", rc);
      emit_lir_plain_template(fn, in, row, rd, ra, rb, rc, b);
      return;
    case BP_STR_FMT:
      g_cgp.tu_poly_values = 1;
      buf_printf(b, "%s = sp_String_new_fresh(sp_str_format_polyarr(sp_String_cstr(%s), sp_format_args(%s)));\n", rd, ra, rb);
      return;
    case BP_STR_SETBYTE:
      buf_printf(b, "if (SP_UNLIKELY(sp_String_is_immutable(%s))) sp_raise_frozen_str(%s->data);\n  "
                    "%s = sp_String_setbyte(%s, %s, %s);\n", ra, ra, rd, ra, rb, rc);
      return;
    case BP_BAND: case BP_BOR: case BP_BXOR: {
      int bit_op = row->prim == BP_BAND ? 0 : (row->prim == BP_BOR ? 1 : 2);
      g_cgp.tu_poly_values = 1;
      buf_printf(b, "%s = sp_poly_bitop(%s, %s, %d);\n", rd, ra, rb, bit_op);
      return;
    }
    case BP_HASH_KEYS: {
      TyKind ht = av->repr.as_ty;
      buf_printf(b, "%s = sp_%sHash_keys(%s);\n", rd, ty_hash_cname(ht), ra);
      return;
    }
    case BP_HASH_DELETE: {
      TyKind ht = av->repr.as_ty;
      const char *hn = ty_hash_cname(ht);
      TyKind kt = ty_hash_key(ht);
      TyKind vt = ty_hash_val(ht);
      const LirVal *bv = &fn->vals[in->b];
      buf_printf(b, "if (sp_gc_is_frozen(%s)) sp_raise_frozen_hash_at(%s, %s);\n  ", ra, ra, hash_box_cls(ht));
      const char *del_op = (vt == TY_INT) ? "delete_o" : (vt == TY_STRING) ? "delete" : "delete_value";
      const char *nil_v  = (vt == TY_INT) ? "sp_oint_nil()" : (vt == TY_STRING) ? "NULL" : "sp_box_nil()";
      if (kt == TY_STRING) {
        if (bv->non_null) {
          buf_printf(b, "%s = ", rd);
          emit_elem_entry(b, 1, ht, hn, del_op, "");
          buf_printf(b, "(%s, sp_String_cstr(%s));\n", ra, rb);
        }
        else {
          buf_printf(b, "%s = (%s ? ", rd, rb);
          emit_elem_entry(b, 1, ht, hn, del_op, "");
          buf_printf(b, "(%s, sp_String_cstr(%s)) : %s);\n", ra, rb, nil_v);
        }
      }
      else if (kt == TY_SYMBOL && !bv->non_null) {
        buf_printf(b, "%s = (%s != (sp_sym)-1 ? ", rd, rb);
        emit_elem_entry(b, 1, ht, hn, del_op, "");
        buf_printf(b, "(%s, %s) : %s);\n", ra, rb, nil_v);
      }
      else {
        buf_printf(b, "%s = ", rd);
        emit_elem_entry(b, 1, ht, hn, del_op, "");
        buf_printf(b, "(%s, %s);\n", ra, rb);
      }
      return;
    }
    case BP_RANGE_INCLUDE:
      if (fn->vals[in->b].repr.kind == RK_BOXED) {
        g_cgp.tu_poly_values = 1;
        buf_printf(b, "%s = sp_range_include_poly(&%s, %s);\n", rd, ra, rb);
      }
      else {
        buf_printf(b, "%s = sp_range_include(&%s, %s);\n", rd, ra, rb);
      }
      return;
    case BP_POW:
      if (av->repr.as_ty == TY_INT && fn->vals[in->b].repr.as_ty == TY_INT)
        buf_printf(b, "%s = sp_int_pow(%s, %s);\n", rd, ra, rb);
      else if (av->repr.as_ty == TY_INT)
        buf_printf(b, "%s = sp_int_pow_float(%s, %s);\n", rd, ra, rb);
      else
        buf_printf(b, "%s = sp_float_pow(%s, %s);\n", rd, ra, rb);
      return;
    case BP_ZERO_TEMPLATE:
    case BP_ARR_DUP:
    case BP_STR_INCLUDE:
    case BP_STR_END_WITH:
    case BP_STR_BYTESLICE2:
      emit_lir_plain_template(fn, in, row, rd, ra, rb, rc, b);
      return;
    default:
      assert(0 && "unhandled BopPrim in emit_lir_call_op");
      abort();
  }
}

static void emit_lir_opt_unwrap_stmt(const LirInst *uw, TyKind elem_ty,
                                     const char *ra, const char *rd, const char *ind, Buf *b) {
  if (uw->u.unwrap.kind == 1)
    buf_printf(b, "if (SP_UNLIKELY(%s.nil)) sp_raise_cls(\"ArgumentError\", \"comparison of Integer with nil failed\");\n%s%s = %s.v;\n",
               ra, ind, rd, ra);
  else if (uw->u.unwrap.kind == 2)
    buf_printf(b, "if (SP_UNLIKELY(%s.nil)) sp_raise_cls(\"ArgumentError\", \"comparison of Float with nil failed\");\n%s%s = %s.v;\n",
               ra, ind, rd, ra);
  else if (uw->u.unwrap.kind == 3)
    buf_printf(b, "if (SP_UNLIKELY(%s.nil)) sp_raise_cls(\"TypeError\", \"no implicit conversion from nil to integer\");\n%s%s = %s.v;\n",
               ra, ind, rd, ra);
  else if (uw->u.unwrap.kind == 4)
    buf_printf(b, "%s = sp_oint_bitrecv(%s, \"%s\");\n", rd, ra, uw->u.unwrap.nil_msg);
  else if (uw->u.unwrap.kind == 5)
    buf_printf(b, "%s = sp_oint_arg_of(%s);\n", rd, ra);
  else if (uw->u.unwrap.kind == 6)
    buf_printf(b, "%s = %s(%s, \"%s\");\n", rd,
               elem_ty == TY_FLOAT ? "sp_ofloat_opnd_in" : "sp_oint_opnd_in",
               ra, uw->u.unwrap.nil_msg);
  else if (uw->u.unwrap.nil_msg)
    buf_printf(b, "if (SP_UNLIKELY(%s.nil)) sp_nil_recv(\"%s\");\n%s%s = %s.v;\n", ra, uw->u.unwrap.nil_msg, ind, rd, ra);
  else
    buf_printf(b, "if (SP_UNLIKELY(%s.nil)) sp_raise_cls(\"TypeError\", \"nil can't be coerced into %s\");\n%s%s = %s.v;\n",
               ra, elem_ty == TY_FLOAT ? "Float" : "Integer", ind, rd, ra);
}

static void emit_lir_rt_call(const LirEmitCtx *ec, const LirInst *in, const char *rd,
                             const char *ra, const char *rb, const char *rc, Buf *b) {
  const LirFunc *fn = ec->fn;
  const LirRtOpSpec *sp = lir_rt_op_spec(in->u.rt_op);
  assert(sp && "unknown LirRtOp");
  if (sp->tu_poly) g_cgp.tu_poly_values = 1;
  if (in->u.rt_op == LIR_RT_P_POLY || in->u.rt_op == LIR_RT_P_POLY_FLUSH) {
    buf_printf(b, "sp_p_line(sp_poly_inspect(%s));%s\n",
               ra, in->u.rt_op == LIR_RT_P_POLY_FLUSH ? " fflush(stdout);" : "");
    return;
  }
  if (in->u.rt_op == LIR_RT_IS_CLASS_VAL) {
    buf_printf(b, "{ sp_RbVal _cv = %s; %s = (_cv.tag == SP_TAG_CLASS); }\n", ra, rd);
    return;
  }
  if (in->u.rt_op == LIR_RT_CLASS_VAL_ID) {
    buf_printf(b, "{ sp_RbVal _cv = %s; if (_cv.cls_id == SP_CLASS_BY_NAME) { "
                  "sp_int _cid = _cv.v.s ? (sp_int)sp_builtin_class_id_of(_cv.v.s) : (sp_int)-1; ",
               ra);
    if (g_cgp.emit_class_names && ec->c->nclasses > 0) {
      buf_printf(b, "if (_cid == -1 && _cv.v.s) { for (sp_int _j = 0; _j < %d; _j++) { "
                    "const char *_s = sp_class_to_s((sp_Class){_j, NULL}); "
                    "if (_s && _s[0] && !strcmp(_s, _cv.v.s)) { _cid = _j; break; } } } ",
                 ec->c->nclasses);
    }
    buf_printf(b, "%s = _cid; } else { %s = sp_rtclass_site(_cv.cls_id); } }\n", rd, rd);
    return;
  }
  if (in->u.rt_op == LIR_RT_BUILTIN_HASH_AREF1) {
    buf_printf(b, "%s = sp_builtin_class_aref('H', 1, (sp_RbVal[]){%s});\n", rd, ra);
    return;
  }
  if (in->dst >= 0) buf_printf(b, "%s = ", rd);
  buf_printf(b, "%s(", sp->c_fn);
  for (int i = 0; i < sp->nargs; i++) {
    if (i) buf_puts(b, ", ");
    const char *as = (i == 0) ? ra : (i == 1) ? rb : (i == 2) ? rc : NULL;
    int vid = (i == 0) ? in->a : (i == 1) ? in->b : (i == 2) ? in->c_op : in->args[0];
    if (sp->args[i] == LIR_RT_ARG_STR_CSTR) {
      buf_printf(b, "%s(", fn->vals[vid].non_null ? "sp_String_cstr" : "sp_String_cstr_nil");
      if (as) buf_puts(b, as);
      else emit_lir_expr(ec, vid, b);
      buf_puts(b, ")");
    }
    else if (as) {
      buf_puts(b, as);
    }
    else {
      emit_lir_expr(ec, vid, b);
    }
  }
  buf_puts(b, ");\n");
}

static void emit_lir_inst(const LirEmitCtx *ec, const LirInst *in, const LirInst *fused_uw, Buf *b) {
  Compiler *c = ec->c;
  const LirFunc *fn = ec->fn;
  const LirVal *dv = in->dst >= 0 ? &fn->vals[in->dst] : NULL;
  const LirVal *av = in->a >= 0 ? &fn->vals[in->a] : NULL;
  const LirVal *bv = in->b >= 0 ? &fn->vals[in->b] : NULL;

  if (in->dst >= 0 && (ec->inlined[in->dst] ||
                       (ec->spec_add && ec->spec_add[in->dst]) ||
                       (ec->dead_hc_load && ec->dead_hc_load[in->dst])))
    return;
  if ((in->op == LIR_LOAD_SELF || in->op == LIR_LOAD_SLOT) && dv && dv->alias_kind != LIR_ALIAS_NONE)
    return;
  if (in->op == LIR_LOOP_POLL) {
    unsigned char pf = in->u.poll_flags;
    if (pf & LIR_POLL_THREADS) {
      if (ec->nhc > 0) {
        buf_puts(b, "  if (SP_UNLIKELY(SP_SAFEPOINT_POLL())) { sp_safepoint();\n");
        emit_lir_hc_reload(ec, "    ", b);
        buf_puts(b, "  }\n");
      }
      else {
        buf_puts(b, "  if (SP_UNLIKELY(SP_SAFEPOINT_POLL())) sp_safepoint();\n");
      }
    }
    if (pf & LIR_POLL_FINALIZERS) {
      if (ec->nhc > 0) {
        buf_puts(b, "  if (SP_UNLIKELY(SP_ATOMIC_LOAD(&sp_fin_pending_flag, __ATOMIC_RELAXED))) { sp_fin_run_pending();\n");
        emit_lir_hc_reload(ec, "    ", b);
        buf_puts(b, "  }\n");
      }
      else {
        buf_puts(b, "  if (SP_UNLIKELY(SP_ATOMIC_LOAD(&sp_fin_pending_flag, __ATOMIC_RELAXED))) sp_fin_run_pending();\n");
      }
    }
    if (pf & LIR_POLL_SIGNALS) {
      const char *fn_call = g_cgp.uses_traps ? "sp_sig_run_pending()" : "sp_sig_poll_raise()";
      if (pf & LIR_POLL_SIGNALS_EAGER) {
        if (ec->nhc > 0) {
          buf_printf(b, "  if (SP_UNLIKELY(SP_ATOMIC_LOAD(&sp_sig_pending_flag, __ATOMIC_RELAXED))) { %s;\n", fn_call);
          emit_lir_hc_reload(ec, "    ", b);
          buf_puts(b, "  }\n");
        }
        else {
          buf_printf(b, "  %s;\n", sig_poll_stmt());
        }
      }
      else {
        if (ec->nhc > 0) {
          buf_printf(b, "  if (SP_UNLIKELY((++_sp_lp & 1023u) == 0 && SP_ATOMIC_LOAD(&sp_sig_pending_flag, __ATOMIC_RELAXED))) { %s;\n", fn_call);
          emit_lir_hc_reload(ec, "    ", b);
          buf_puts(b, "  }\n");
        }
        else {
          buf_printf(b, "  if (SP_UNLIKELY((++_sp_lp & 1023u) == 0)) { %s; }\n", sig_poll_stmt());
        }
      }
    }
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
      if (sl->const_init_guard) {
        buf_printf(b, "if (SP_UNLIKELY(%s)) sp_raise_cls(\"NameError\", \"uninitialized constant %s\");\n  ",
                   sl->const_init_guard, sl->debug_name ? sl->debug_name : "");
      }
      if (sl->kind == HK_IVAR && sl->is_opt && sl->ivar_nilbit_idx >= 0) {
        const char *sd = fn->abi.self_deref ? fn->abi.self_deref : "->";
        buf_printf(b, "%s = (self%siv__nilb[%d] ? %s : %s(%s));\n",
                   rd, sd, sl->ivar_nilbit_idx, oint_nil(sl->ty), oint_of(sl->ty), sl->c_name);
      }
      else if (sl->kind == HK_IVAR && sl->is_opt) {
        buf_printf(b, "%s = %s(%s);\n", rd, oint_of(sl->ty), sl->c_name);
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
        if (sl->frozen_guard && !sl->skip_wb && !in->store_skip_frozen) buf_puts(b, sl->frozen_guard);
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
          if (static_val && av->gc_kind != LIR_GC_NONE && !sl->skip_wb)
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
      else if (sl->kind == HK_CONST) {
        buf_printf(b, "%s = %s;\n", sl->c_name, ra);
        if (sl->const_set_flag) buf_printf(b, "  %s = 1;\n", sl->const_set_flag);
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
      if (av->repr.as_ty == TY_STRING && bv->repr.as_ty == TY_STRING && bop >= LBIN_LT && bop <= LBIN_GE) {
        const char *op_s = bop == LBIN_LT ? "<" : bop == LBIN_LE ? "<=" : bop == LBIN_GT ? ">" : ">=";
        if (!av->non_null)
          buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ", ra, op_s);
        if (!bv->non_null)
          buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_raise_cls(\"ArgumentError\", \"comparison of String with nil failed\");\n  ", rb);
        buf_printf(b, "%s = (sp_str_cmp_bytes(sp_String_cstr(%s), sp_String_cstr(%s)) %s 0);\n", rd, ra, rb, op_s);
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
          case LBIN_DIV:
            if (in->raise_site) buf_printf(b, "%s = sp_idiv_at(%s, %s, %s);\n", rd, in->raise_site, ra, rb);
            else buf_printf(b, "%s = sp_idiv(%s, %s);\n", rd, ra, rb);
            break;
          case LBIN_MOD:
            if (in->raise_site) buf_printf(b, "%s = sp_imod_at(%s, %s, %s);\n", rd, in->raise_site, ra, rb);
            else buf_printf(b, "%s = sp_imod(%s, %s);\n", rd, ra, rb);
            break;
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
      if (in->u.unbox.arg_int_chk) {
        g_cgp.tu_poly_values = 1;
        buf_printf(b, "sp_poly_arg_int_chk(%s)", ra);
      }
      else if (in->u.unbox.slot_ck) {
        g_cgp.tu_poly_values = 1;
        buf_printf(b, "%s(%s, \"%s\")",
                   dv->repr.as_ty == TY_INT ? "sp_slot_oint_ck" : "sp_slot_ofloat_ck",
                   ra, in->u.unbox.slot_name);
      }
      else if (dv->repr.kind == RK_OPT) emit_unbox_nilable_repr(c, dv->repr, ra, b);
      else if (dv->repr.as_ty == TY_SYMBOL) buf_printf(b, "sp_poly_to_sym_or_nil(%s)", ra);
      else if (dv->repr.as_ty == TY_POLY_ARRAY) buf_printf(b, "(%s.tag == SP_TAG_NIL ? NULL : sp_poly_to_poly_array(%s))", ra, ra);
      else emit_unbox_repr(c, dv->repr, ra, b);
      buf_puts(b, ";\n");
      break;
    case LIR_IS_A_CORE:
      g_cgp.tu_poly_values = 1;
      switch (in->u.core_cls) {
        case LIR_CORE_INT:
          buf_printf(b, "%s = (%s.tag == SP_TAG_INT || %s.tag == SP_TAG_BIGINT);\n", rd, ra, ra);
          break;
        case LIR_CORE_FLOAT:
          buf_printf(b, "%s = (%s.tag == SP_TAG_FLT);\n", rd, ra);
          break;
        case LIR_CORE_NUMERIC:
          buf_printf(b, "%s = (%s.tag == SP_TAG_INT || %s.tag == SP_TAG_FLT || %s.tag == SP_TAG_BIGINT || "
                        "(%s.tag == SP_TAG_OBJ && (%s.cls_id == SP_BUILTIN_RATIONAL || "
                        "%s.cls_id == SP_BUILTIN_BIG_RATIONAL || %s.cls_id == SP_BUILTIN_COMPLEX)));\n",
                     rd, ra, ra, ra, ra, ra, ra, ra);
          break;
        case LIR_CORE_STRING:
          buf_printf(b, "%s = sp_rbval_is_string(%s);\n", rd, ra);
          break;
        case LIR_CORE_SYMBOL:
          buf_printf(b, "%s = (%s.tag == SP_TAG_SYM);\n", rd, ra);
          break;
        case LIR_CORE_ARRAY:
          buf_printf(b, "%s = (%s.tag == SP_TAG_OBJ && sp_poly_is_array_kind(%s.cls_id));\n", rd, ra, ra);
          break;
        case LIR_CORE_HASH:
          buf_printf(b, "%s = (%s.tag == SP_TAG_OBJ && sp_poly_is_hash_kind(%s.cls_id));\n", rd, ra, ra);
          break;
        case LIR_CORE_TRUE:
          buf_printf(b, "%s = (%s.tag == SP_TAG_BOOL && %s.v.b);\n", rd, ra, ra);
          break;
        case LIR_CORE_FALSE:
          buf_printf(b, "%s = (%s.tag == SP_TAG_BOOL && !%s.v.b);\n", rd, ra, ra);
          break;
        case LIR_CORE_NIL:
          buf_printf(b, "%s = (%s.tag == SP_TAG_NIL);\n", rd, ra);
          break;
        case LIR_CORE_OBJECT:
          buf_printf(b, "%s = TRUE;\n", rd);
          break;
      }
      break;
    case LIR_OPT_UNWRAP:
      emit_lir_opt_unwrap_stmt(in, av->repr.as_ty, ra, rd, "  ", b);
      break;
    case LIR_TO_S: {
      if (av->repr.kind == RK_BOXED) {
        g_cgp.tu_poly_values = 1;
        if (in->u.i == 1)
          buf_printf(b, "%s = sp_poly_as_strbuf(sp_poly_to_s_box(%s));\n", rd, ra);
        else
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
      else if (av->repr.as_ty == TY_CLASS) {
        buf_printf(b, "%s = sp_String_new_fresh(sp_class_to_s(%s));\n", rd, ra);
      }
      else {
        assert(0 && "unhandled LIR_TO_S operand");
        abort();
      }
      break;
    }
    case LIR_STR_APPEND:
      if (in->u.str_append_allow_nil == 3) {
        g_cgp.tu_poly_values = 1;
        if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"<<\");\n  ", ra);
        buf_printf(b, "if (sp_rbval_is_string(%s)) { if (SP_UNLIKELY(sp_String_is_immutable(%s))) sp_raise_frozen_str(%s->data); "
                      "sp_String *_sp_sa = (sp_String *)%s.v.p; sp_String_concat_multi(%s, 1, &_sp_sa); }\n  "
                      "else (void)sp_poly_str_shl_builtin(sp_box_obj(%s, SP_BUILTIN_STRBUF), %s);\n",
                   rb, ra, ra, rb, ra, ra, rb);
      }
      else if (in->u.str_append_allow_nil == 2) {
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
    case LIR_ARRAY_FILL: {
      TyKind at = in->u.ty;
      buf_printf(b, "sp_ary_new_size_chk(%s);\n  ", ra);
      if (at == TY_INT_ARRAY || at == TY_FLOAT_ARRAY) {
        const char *k = array_iter_kind(at);
        if (in->b < 0)
          buf_printf(b, "%s = sp_%sArray_new_nil(%s);\n", rd, k, ra);
        else if (bv->repr.kind == RK_OPT)
          buf_printf(b, "%s = (%s.nil ? sp_%sArray_new_nil(%s) : sp_%sArray_new_fill(%s, %s.v));\n", rd, rb, k, ra, k, ra, rb);
        else
          buf_printf(b, "%s = sp_%sArray_new_fill(%s, %s);\n", rd, k, ra, rb);
      }
      else if (at == TY_STR_ARRAY) {
        buf_printf(b, "{ sp_StrArray *_sp_af = sp_StrArray_new(); SP_GC_ROOT(_sp_af); "
                      "for (sp_int _sp_fi = 0; _sp_fi < %s; _sp_fi++) sp_StrArray_push_e(_sp_af, %s); %s = _sp_af; }\n",
                   ra, in->b >= 0 ? rb : "NULL", rd);
      }
      else {
        buf_printf(b, "{ sp_PolyArray *_sp_af = sp_PolyArray_new_cap(%s); SP_GC_ROOT(_sp_af); "
                      "for (sp_int _sp_fi = 0; _sp_fi < %s; _sp_fi++) sp_PolyArray_push(_sp_af, %s); %s = _sp_af; }\n",
                   ra, ra, in->b >= 0 ? rb : "sp_box_nil()", rd);
      }
      break;
    }
    case LIR_ARRAY_ALLOC: {
      TyKind at = in->u.alloc.ty;
      const char *k = array_iter_kind(at);
      if (in->u.alloc.cap > 0 && at != TY_STR_ARRAY)
        buf_printf(b, "%s = sp_%sArray_new_cap(%d);\n", rd, k, in->u.alloc.cap);
      else
        buf_printf(b, "%s = sp_%sArray_new();\n", rd, k);
      break;
    }
    case LIR_ARRAY_GET: {
      TyKind at = av->repr.as_ty;
      const char *k = array_iter_kind(at);
      const char *nm = in->u.get.nil_msg ? in->u.get.nil_msg : "[]";
      int hci = (at == TY_INT_ARRAY || at == TY_FLOAT_ARRAY) ? lir_find_hc_idx(ec, in->a) : -1;
      if (hci >= 0) {
        TyKind elem_ty = ty_array_elem(at);
        const char *opt_ct = (elem_ty == TY_FLOAT) ? "sp_ofloat" : "sp_oint";
        if (fused_uw) {
          char *urd = lir_expr_str(ec, fused_uw->dst);
          if (ec->spec_add && in->b >= 0 && ec->spec_add[in->b]) {
            const LirInst *add_in = ec->def_inst[in->b];
            char *xa = lir_expr_str(ec, add_in->a);
            long long kv = ec->def_inst[add_in->b]->u.i;
            buf_printf(b, "{ sp_int _si = sp_int_c_add(%s, %lldLL); if (SP_LIKELY((unsigned long long)_si < (unsigned long long)_hcn%d)) { %s = _hcd%d[_si]; } else { _si = sp_int_add(%s, %lldLL); ",
                       xa, kv, hci, urd, hci, xa, kv);
            if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!_hca%d)) sp_nil_recv(\"%s\"); ", hci, nm);
            buf_printf(b, "%s _ou = sp_%sArray_oget(_hca%d, _si); ", opt_ct, k, hci);
            emit_lir_opt_unwrap_stmt(fused_uw, elem_ty, "_ou", urd, "    ", b);
            buf_puts(b, "  } }\n");
            free(xa);
          }
          else {
            buf_printf(b, "if (SP_LIKELY((unsigned long long)%s < (unsigned long long)_hcn%d)) { %s = _hcd%d[%s]; } else { ",
                       rb, hci, urd, hci, rb);
            if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!_hca%d)) sp_nil_recv(\"%s\"); ", hci, nm);
            buf_printf(b, "%s _ou = sp_%sArray_oget(_hca%d, %s); ", opt_ct, k, hci, rb);
            emit_lir_opt_unwrap_stmt(fused_uw, elem_ty, "_ou", urd, "    ", b);
            buf_puts(b, "  }\n");
          }
          free(urd);
          break;
        }
        if (ec->spec_add && in->b >= 0 && ec->spec_add[in->b]) {
          const LirInst *add_in = ec->def_inst[in->b];
          char *xa = lir_expr_str(ec, add_in->a);
          long long kv = ec->def_inst[add_in->b]->u.i;
          /* When _hca == NULL, _hcn == 0 so the unsigned check always takes the
             cold branch, where sp_int_add runs before sp_nil_recv (preserving
             RangeError-before-NoMethodError order on nil[LLONG_MAX + 1]). */
          if (in->u.get.opt) {
            if (av->non_null)
              buf_printf(b, "{ sp_int _si = sp_int_c_add(%s, %lldLL); %s = SP_LIKELY((unsigned long long)_si < (unsigned long long)_hcn%d) ? %s(_hcd%d[_si]) : (_si = sp_int_add(%s, %lldLL), sp_%sArray_oget(_hca%d, _si)); }\n",
                         xa, kv, rd, hci, oint_of(elem_ty), hci, xa, kv, k, hci);
            else
              buf_printf(b, "{ sp_int _si = sp_int_c_add(%s, %lldLL); if (SP_LIKELY((unsigned long long)_si < (unsigned long long)_hcn%d)) { %s = %s(_hcd%d[_si]); } else { _si = sp_int_add(%s, %lldLL); if (SP_UNLIKELY(!_hca%d)) sp_nil_recv(\"%s\"); %s = sp_%sArray_oget(_hca%d, _si); } }\n",
                         xa, kv, hci, rd, oint_of(elem_ty), hci, xa, kv, hci, nm, rd, k, hci);
          }
          else {
            if (av->non_null)
              buf_printf(b, "{ sp_int _si = sp_int_c_add(%s, %lldLL); %s = SP_LIKELY((unsigned long long)_si < (unsigned long long)_hcn%d) ? _hcd%d[_si] : (_si = sp_int_add(%s, %lldLL), sp_%sArray_get(_hca%d, _si)); }\n",
                         xa, kv, rd, hci, hci, xa, kv, k, hci);
            else
              buf_printf(b, "{ sp_int _si = sp_int_c_add(%s, %lldLL); if (SP_LIKELY((unsigned long long)_si < (unsigned long long)_hcn%d)) { %s = _hcd%d[_si]; } else { _si = sp_int_add(%s, %lldLL); if (SP_UNLIKELY(!_hca%d)) sp_nil_recv(\"%s\"); %s = sp_%sArray_get(_hca%d, _si); } }\n",
                         xa, kv, hci, rd, hci, xa, kv, hci, nm, rd, k, hci);
          }
          free(xa);
          break;
        }
        if (in->u.get.opt) {
          if (av->non_null)
            buf_printf(b, "%s = SP_LIKELY((unsigned long long)%s < (unsigned long long)_hcn%d) ? %s(_hcd%d[%s]) : sp_%sArray_oget(_hca%d, %s);\n",
                       rd, rb, hci, oint_of(elem_ty), hci, rb, k, hci, rb);
          else
            buf_printf(b, "if (SP_LIKELY((unsigned long long)%s < (unsigned long long)_hcn%d)) { %s = %s(_hcd%d[%s]); } else { if (SP_UNLIKELY(!_hca%d)) sp_nil_recv(\"%s\"); %s = sp_%sArray_oget(_hca%d, %s); }\n",
                       rb, hci, rd, oint_of(elem_ty), hci, rb, hci, nm, rd, k, hci, rb);
        }
        else {
          if (av->non_null)
            buf_printf(b, "%s = SP_LIKELY((unsigned long long)%s < (unsigned long long)_hcn%d) ? _hcd%d[%s] : sp_%sArray_get(_hca%d, %s);\n",
                       rd, rb, hci, hci, rb, k, hci, rb);
          else
            buf_printf(b, "if (SP_LIKELY((unsigned long long)%s < (unsigned long long)_hcn%d)) { %s = _hcd%d[%s]; } else { if (SP_UNLIKELY(!_hca%d)) sp_nil_recv(\"%s\"); %s = sp_%sArray_get(_hca%d, %s); }\n",
                       rb, hci, rd, hci, rb, hci, nm, rd, k, hci, rb);
        }
        break;
      }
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
      const char *k = array_iter_kind(at);
      int boxed_elem = (at == TY_INT_ARRAY && fn->vals[in->c_op].repr.kind == RK_BOXED);
      int is_opt = boxed_elem || ((at == TY_INT_ARRAY || at == TY_FLOAT_ARRAY) && fn->vals[in->c_op].repr.kind == RK_OPT);
      const char *acls = array_frozen_cls(at);
      if (boxed_elem) g_cgp.tu_poly_values = 1;
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"[]=\");\n  ", ra);
      if (bv->repr.kind == RK_OPT) {
        buf_printf(b, "if (SP_UNLIKELY(%s.nil)) { if (%s->frozen) sp_raise_frozen_array_at(%s, %s); "
                      "sp_raise_cls(\"TypeError\", \"no implicit conversion from nil to integer\"); }\n  ",
                   rb, ra, ra, acls);
      }
      if (ty_is_ptr_array(at))
        buf_printf(b, "sp_PtrArray_set_grow(%s, %s, %s);\n", ra, rb, rc);
      else if (bv->repr.kind == RK_BOXED) {
        g_cgp.tu_poly_values = 1;
        buf_printf(b, "if (SP_UNLIKELY(%s->frozen)) sp_raise_frozen_array_at(%s, %s);\n  { sp_int _ai = sp_poly_arg_int_chk(%s); ",
                   ra, ra, acls, rb);
        emit_elem_entry(b, 0, at, k, is_opt ? "oset" : "set", "");
        if (boxed_elem) buf_printf(b, "(%s, _ai, sp_poly_elem_i(%s)); }\n", ra, rc);
        else buf_printf(b, "(%s, _ai, %s); }\n", ra, rc);
      }
      else {
        if (boxed_elem)
          buf_printf(b, "if (SP_UNLIKELY(%s->frozen)) sp_raise_frozen_array_at(%s, %s);\n  ", ra, ra, acls);
        emit_elem_entry(b, 0, at, k, is_opt ? "oset" : "set", "");
        if (bv->repr.kind == RK_OPT) {
          if (boxed_elem) buf_printf(b, "(%s, %s.v, sp_poly_elem_i(%s));\n", ra, rb, rc);
          else buf_printf(b, "(%s, %s.v, %s);\n", ra, rb, rc);
        }
        else if (boxed_elem) buf_printf(b, "(%s, %s, sp_poly_elem_i(%s));\n", ra, rb, rc);
        else buf_printf(b, "(%s, %s, %s);\n", ra, rb, rc);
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
        buf_printf(b, "%s = %s(%s, %s);\n", rd, bop_math_c_fn(in->u.math.op), ra, rb);
      else
        buf_printf(b, "%s = %s(%s);\n", rd, bop_math_c_fn(in->u.math.op), ra);
      break;
    case LIR_RT_CALL:
      emit_lir_rt_call(ec, in, rd, ra, rb, rc, b);
      break;
    case LIR_CLASS_OF:
      if (av->repr.kind == RK_BOXED) {
        g_cgp.tu_poly_values = 1;
        buf_printf(b, "%s = sp_poly_class_val(%s);\n", rd, ra);
      }
      else {
        int ocid = ty_is_object(av->repr.as_ty) ? ty_object_class(av->repr.as_ty) : -1;
        char tv[288];
        snprintf(tv, sizeof tv, "%s->cls_id", ra);
        if (av->non_null) {
          buf_printf(b, "%s = ((sp_Class){(sp_int)", rd);
          emit_visible_cls_id(c, ocid, ra, tv, 1, b);
          buf_puts(b, ", NULL});\n");
        }
        else if (in->u.cls_of.nil_cls_name) {
          buf_printf(b, "%s = (%s ? ((sp_Class){(sp_int)", rd, ra);
          emit_visible_cls_id(c, ocid, ra, tv, 1, b);
          buf_printf(b, ", NULL}) : ((sp_Class){%d, SPL(\"%s\")}));\n",
                     in->u.cls_of.nil_cls_id, in->u.cls_of.nil_cls_name);
        }
        else {
          buf_printf(b, "%s = (%s ? ((sp_Class){(sp_int)", rd, ra);
          emit_visible_cls_id(c, ocid, ra, tv, 1, b);
          buf_printf(b, ", NULL}) : ((sp_Class){%d, NULL}));\n", in->u.cls_of.nil_cls_id);
        }
      }
      break;
    case LIR_POLY_SLICE2:
      g_cgp.tu_poly_values = 1;
      if (in->u.i == 0) {
        buf_printf(b, "if (SP_UNLIKELY(%s.tag == SP_TAG_OBJ && sp_poly_is_hash_kind(%s.cls_id))) "
                      "sp_raise_cls(\"ArgumentError\", \"wrong number of arguments (given 2, expected 1)\");\n  "
                      "%s = sp_poly_slice(%s, %s, %s);\n", ra, ra, rd, ra, rb, rc);
      }
      else {
        buf_printf(b, "if (SP_UNLIKELY(%s.tag == SP_TAG_NIL)) sp_nil_recv(\"[]\");\n  "
                      "if (SP_UNLIKELY(%s.tag == SP_TAG_OBJ && (sp_poly_is_hash_kind(%s.cls_id) || %s.cls_id == SP_BUILTIN_THREAD || sp_poly_struct_size(%s) >= 0))) "
                      "sp_raise_cls(\"ArgumentError\", \"wrong number of arguments (given 2, expected 1)\");\n  "
                      "if (SP_UNLIKELY(!(%s.tag == SP_TAG_INT || %s.tag == SP_TAG_BIGINT || %s.tag == SP_TAG_SYM || sp_rbval_is_string(%s) || "
                      "(%s.tag == SP_TAG_OBJ && %s.v.p && (sp_poly_is_array_kind(%s.cls_id) || %s.cls_id == SP_BUILTIN_MATCHDATA || "
                      "%s.cls_id == SP_BUILTIN_PROC || %s.cls_id == SP_BUILTIN_CURRY || %s.cls_id == SP_BUILTIN_METHOD))))) "
                      "sp_raise_nomethod(sp_nomethod_msg_args(\"[]\", %s, 2, (sp_RbVal[]){ %s, %s }));\n  "
                      "%s = sp_poly_slice_or_call(%s, %s, %s);\n",
                   ra, ra, ra, ra, ra, ra, ra, ra, ra, ra, ra, ra, ra, ra, ra, ra, ra, rb, rc, rd, ra, rb, rc);
      }
      break;
    case LIR_POLY_CASE_INT:
      g_cgp.tu_poly_values = 1;
      buf_printf(b, "%s = (%s.tag == SP_TAG_INT ? %s.v.i : sp_poly_case_int_key(%s, (const sp_int[]){",
                 rd, ra, ra, ra);
      for (int ki = 0; ki < in->u.poly_case.nkeys; ki++) {
        if (ki) buf_puts(b, ", ");
        if (in->u.poly_case.keys[ki] == LLONG_MIN)
          buf_puts(b, "(-9223372036854775807LL - 1)");
        else
          buf_printf(b, "%lldLL", in->u.poly_case.keys[ki]);
      }
      buf_printf(b, "}, %d, ", in->u.poly_case.nkeys);
      if (in->u.poly_case.miss == LLONG_MIN)
        buf_puts(b, "(-9223372036854775807LL - 1)");
      else
        buf_printf(b, "%lldLL", in->u.poly_case.miss);
      buf_puts(b, "));\n");
      break;
    case LIR_RANGE_NEW:
      buf_printf(b, "%s = ((sp_Range){%s, %s, %d});\n", rd, ra, rb, (int)in->u.i);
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
    case LIR_PROC_CALL: {
      g_cgp.needs_proc_poly_argslot = 1;
      g_cgp.tu_poly_values = 1;
      if (!in->u.proc_call.is_yield && !av->non_null) {
        buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv_raise(\"%s\");\n  ",
                   ra, in->u.proc_call.nil_msg ? in->u.proc_call.nil_msg : "call");
      }
      const char *pfn = in->u.proc_call.is_yield ? "sp_proc_yield" : "sp_proc_call";
      int n = in->nargs;
      if (n == 0) {
        buf_printf(b, "_sp_proc_kwpos = 0; _sp_proc_poly_ret = sp_box_nil(); (void)%s(%s, 0, NULL);\n",
                   pfn, ra);
      }
      else {
        int nslots = n < 16 ? 16 : n;
        buf_puts(b, "{ ");
        for (int k = 0; k < n; k++) {
          const LirVal *kv = &fn->vals[in->args[k]];
          char *ks = lir_expr_str(ec, in->args[k]);
          buf_printf(b, "_sp_proc_poly_args[%d] = ", k);
          if (kv->repr.kind == RK_BOXED) buf_puts(b, ks);
          else if (kv->repr.kind == RK_OPT) buf_printf(b, "%s(%s)", oint_box(kv->repr.as_ty), ks);
          else emit_boxed_repr(c, kv->repr, ks, b);
          buf_puts(b, "; ");
          free(ks);
        }
        buf_printf(b, "_sp_proc_kwpos = 1; _sp_proc_poly_ret = sp_box_nil(); sp_int _pa[%d] = {", nslots);
        for (int k = 0; k < n; k++) {
          const LirVal *kv = &fn->vals[in->args[k]];
          char *ks = lir_expr_str(ec, in->args[k]);
          if (k) buf_puts(b, ", ");
          if (kv->repr.kind == RK_BOXED)
            buf_printf(b, "sp_poly_slot_arg(_sp_proc_poly_args[%d])", k);
          else if (kv->repr.kind == RK_OPT)
            buf_printf(b, "%s", kv->repr.as_ty == TY_INT ? ks : "0");
          else if (kv->repr.kind == RK_SCALAR) {
            if (kv->repr.as_ty == TY_FLOAT) buf_puts(b, "0");
            else buf_printf(b, "(sp_int)(%s)", ks);
          }
          else if (kv->repr.kind == RK_PTR) {
            if (kv->repr.as_ty == TY_STRING)
              buf_printf(b, "(sp_int)(uintptr_t)((%s) ? sp_String_cstr(%s) : NULL)", ks, ks);
            else
              buf_printf(b, "(sp_int)(uintptr_t)(%s)", ks);
          }
          else {
            buf_puts(b, "0");
          }
          if (kv->repr.kind == RK_OPT && kv->repr.as_ty == TY_INT)
            buf_puts(b, ".v");
          free(ks);
        }
        buf_printf(b, "}; (void)%s(%s, %d, _pa); }\n", pfn, ra, n);
      }
      if (in->dst >= 0) buf_printf(b, "  %s = _sp_proc_poly_ret;\n", rd);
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
    case LIR_CLASS_PRESENT_CHK:
      buf_printf(b, "if (SP_UNLIKELY(!sp_class_present_%d)) sp_raise_cls(\"NameError\", \"uninitialized constant %s\");\n",
                 in->u.cls.id, in->u.cls.name);
      break;
    case LIR_OBJ_CLS_ID: {
      if (av->repr.kind == RK_BOXED) {
        buf_printf(b, "%s = (%s.tag == SP_TAG_OBJ && %s.v.p ? (sp_int)%s.cls_id : -1LL);\n",
                   rd, ra, ra, ra);
      }
      else if (!av->non_null && !in->u.nil_msg) {
        buf_printf(b, "%s = (%s ? (sp_int)%s->cls_id : -1LL);\n", rd, ra, ra);
      }
      else {
        const char *nm = in->u.nil_msg ? in->u.nil_msg : "call";
        if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ", ra, nm);
        buf_printf(b, "%s = %s->cls_id;\n", rd, ra);
      }
      break;
    }
    case LIR_ARRAY_WIDEN: {
      g_cgp.tu_poly_values = 1;
      const char *wfn = repr_array_widen_fn(av->repr.as_ty);
      assert(wfn && "unexpected LIR_ARRAY_WIDEN source type");
      if (av->non_null) buf_printf(b, "%s = %s(%s);\n", rd, wfn, ra);
      else buf_printf(b, "%s = (%s ? %s(%s) : NULL);\n", rd, ra, wfn, ra);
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
        else
          buf_printf(b, "%s->%s = %s;\n", ra, fd->c_field, rb);
      }
      if (fd->c_mark_field) buf_printf(b, "  %s->%s = TRUE;\n", ra, fd->c_mark_field);
      break;
    }
    case LIR_PTR_EQ:
      if (fn->vals[in->a].repr.kind == RK_BOXED) {
        g_cgp.tu_poly_values = 1;
        buf_printf(b, "%s = %ssp_poly_equal(%s, %s);\n", rd, in->u.i ? "!" : "", ra, rb);
      }
      else {
        buf_printf(b, "%s = ((void *)%s %s (void *)%s);\n", rd, ra, in->u.i ? "!=" : "==", rb);
      }
      break;
    case LIR_EXC_POP:
      buf_puts(b, "sp_exc_top--;\n");
      break;
    case LIR_EXC_LAND:
      buf_puts(b, "sp_exc_top--; sp_gc_nroots = sp_exc_rootmark[sp_exc_top]; sp_rescue_sp = sp_rescue_mark[sp_exc_top];\n");
      break;
    case LIR_EXC_MATCH_STD:
      if (!in->u.exc_cls)
        buf_printf(b, "%s = (sp_unwind_kind == SP_UNWIND_NONE && strcmp((const char *)sp_last_exc_cls, \"FiberKillSignal\") != 0 && sp_exc_is_standard_error(sp_exc_cls[sp_exc_top]));\n", rd);
      else
        buf_printf(b, "%s = (sp_unwind_kind == SP_UNWIND_NONE && strcmp((const char *)sp_last_exc_cls, \"FiberKillSignal\") != 0 && sp_exc_cls_matches(sp_exc_cls[sp_exc_top], \"%s\"));\n", rd, in->u.exc_cls);
      break;
    case LIR_EXC_RESCUE_ENTER:
      buf_puts(b, "{ sp_Exception *_ce = sp_exc_obj[sp_exc_top] ? (sp_Exception *)sp_exc_obj[sp_exc_top] : sp_exc_new_for_catch(sp_exc_cls[sp_exc_top], sp_exc_msg[sp_exc_top]); "
                  "sp_rescue_push((void *)_ce); sp_exc_take_backtrace(_ce); "
                  "if (!_ce->cause) { sp_gc_wb((void *)_ce); _ce->cause = (sp_Exception *)sp_pending_cause; } sp_pending_cause = NULL; ");
      if (rd) {
        if (dv->repr.kind == RK_BOXED) {
          g_cgp.tu_poly_values = 1;
          buf_printf(b, "%s = sp_box_obj(_ce, SP_BUILTIN_EXCEPTION); ", rd);
        }
        else {
          buf_printf(b, "%s = _ce; ", rd);
        }
      }
      buf_puts(b, "}\n");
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

  LirEmitCtx ec = { c, fn, fn->nvals, plan.def_inst, plan.inlined, plan.home, NULL, NULL, NULL, 0, {0}, {0} };
  unsigned char *spec_add = NULL;
  unsigned char *dead_hc_load = NULL;
  const LirInst **fused_uw = NULL;

  int has_try = 0, has_chunked_poll = 0, has_loop = 0, arrays_ro = 1, emitted_toplevel_exit = 0;
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    if (bb->term.kind == LIR_TERM_TRY) { has_try = 1; arrays_ro = 0; }
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      if (in->op == LIR_LOOP_POLL) {
        has_loop = 1;
        if ((in->u.poll_flags & LIR_POLL_SIGNALS) && !(in->u.poll_flags & LIR_POLL_SIGNALS_EAGER))
          has_chunked_poll = 1;
        continue;
      }
      if (arrays_ro && lir_inst_effects(fn, in).may_gc) arrays_ro = 0;
      if (arrays_ro && (in->op == LIR_ARRAY_SET || in->op == LIR_ARRAY_PUSH ||
                        in->op == LIR_ARRAY_FILL ||
                        in->op == LIR_OBJ_FIELD_SET ||
                        in->op == LIR_CALL_DIRECT || in->op == LIR_PROC_CALL || in->op == LIR_OBJ_NEW ||
                        in->op == LIR_POLY_SLICE2 ||
                        (in->op == LIR_RT_CALL &&
                         (!lir_rt_op_spec(in->u.rt_op) || lir_rt_op_spec(in->u.rt_op)->mutates_arr)) ||
                        (in->op == LIR_CALL_OP && in->u.bop.row &&
                         (in->u.bop.row->prim == BP_ARR_CLEAR ||
                          in->u.bop.row->prim == BP_ARR_ROTATE_BANG ||
                          in->u.bop.row->prim == BP_ARR_FILL ||
                          in->u.bop.row->prim == BP_ARR_CONCAT ||
                          in->u.bop.row->prim == BP_ARR_SLICE_BANG2 ||
                          in->u.bop.row->prim == BP_FIBER_RESUME))))
        arrays_ro = 0;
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
    for (int bi = 0; bi < fn->nblocks && ec.nhc < 4; bi++) {
      for (int ii = 0; ii < fn->blocks[bi].ninsts && ec.nhc < 4; ii++) {
        const LirInst *in = &fn->blocks[bi].insts[ii];
        if (in->op != LIR_ARRAY_GET || in->a < 0 || in->a >= fn->nvals) continue;
        TyKind at = fn->vals[in->a].repr.as_ty;
        if (at != TY_INT_ARRAY && at != TY_FLOAT_ARRAY) continue;
        const LirInst *def = plan.def_inst[in->a];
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
        for (int k = 0; k < ec.nhc; k++) if (ec.hc_slot[k] == sid) { dup = 1; break; }
        if (!dup) {
          ec.hc_slot[ec.nhc] = sid;
          ec.hc_ty[ec.nhc] = at;
          ec.nhc++;
        }
      }
    }
    free(slot_wr);
    if (ec.nhc > 0 && fn->nvals > 0) {
      int *uc = sp_xcalloc((size_t)fn->nvals, sizeof(int));
      int *hc_uc = sp_xcalloc((size_t)fn->nvals, sizeof(int));
      for (int bi = 0; bi < fn->nblocks; bi++) {
        const LirBlock *bb = &fn->blocks[bi];
        for (int ii = 0; ii < bb->ninsts; ii++) {
          const LirInst *in = &bb->insts[ii];
          if (in->a >= 0) {
            uc[in->a]++;
            if (in->op == LIR_ARRAY_GET &&
                (fn->vals[in->a].repr.as_ty == TY_INT_ARRAY || fn->vals[in->a].repr.as_ty == TY_FLOAT_ARRAY) &&
                lir_find_hc_idx(&ec, in->a) >= 0)
              hc_uc[in->a]++;
          }
          if (in->b >= 0) uc[in->b]++;
          if (in->c_op >= 0) uc[in->c_op]++;
          for (int k = 0; k < in->nargs; k++) if (in->args[k] >= 0) uc[in->args[k]]++;
        }
        const LirTerm *t = &bb->term;
        if (t->kind == LIR_TERM_BRANCH || t->kind == LIR_TERM_SWITCH) if (t->cond >= 0) uc[t->cond]++;
        if (t->kind == LIR_TERM_RET || t->kind == LIR_TERM_RAISE ||
            t->kind == LIR_TERM_RAISE_NOMETHOD || t->kind == LIR_TERM_RERAISE || t->kind == LIR_TERM_ABORT)
          if (t->ret_val >= 0) uc[t->ret_val]++;
        if (t->kind == LIR_TERM_RAISE_NOMETHOD)
          for (int k = 0; k < t->nargs; k++) if (t->args[k] >= 0) uc[t->args[k]]++;
        if (t->kind == LIR_TERM_JMP || t->kind == LIR_TERM_BRANCH || t->kind == LIR_TERM_TRY || t->kind == LIR_TERM_SWITCH)
          for (int k = 0; k < t->edge.nargs; k++) if (t->edge.args[k] >= 0) uc[t->edge.args[k]]++;
        if (t->kind == LIR_TERM_BRANCH || t->kind == LIR_TERM_TRY)
          for (int k = 0; k < t->else_edge.nargs; k++) if (t->else_edge.args[k] >= 0) uc[t->else_edge.args[k]]++;
        if (t->kind == LIR_TERM_SWITCH)
          for (int ci = 0; ci < t->ncases; ci++)
            for (int k = 0; k < t->cases[ci].edge.nargs; k++)
              if (t->cases[ci].edge.args[k] >= 0) uc[t->cases[ci].edge.args[k]]++;
      }
      dead_hc_load = sp_xcalloc((size_t)fn->nvals, 1);
      for (int v = 0; v < fn->nvals; v++) {
        const LirInst *def = plan.def_inst[v];
        if (def && def->op == LIR_LOAD_SLOT && lir_find_hc_idx(&ec, v) >= 0 &&
            hc_uc[v] == uc[v] && !fn->vals[v].needs_root &&
            fn->vals[v].alias_kind == LIR_ALIAS_NONE)
          dead_hc_load[v] = 1;
      }
      fused_uw = sp_xcalloc((size_t)fn->nvals, sizeof(const LirInst *));
      if (!g_promote_mode) spec_add = sp_xcalloc((size_t)fn->nvals, 1);
      for (int bi = 0; bi < fn->nblocks; bi++) {
        const LirBlock *bb = &fn->blocks[bi];
        for (int ii = 0; ii < bb->ninsts; ii++) {
          const LirInst *in = &bb->insts[ii];
          if (in->op != LIR_ARRAY_GET || in->a < 0 || in->a >= fn->nvals) continue;
          TyKind at = fn->vals[in->a].repr.as_ty;
          if ((at != TY_INT_ARRAY && at != TY_FLOAT_ARRAY) || lir_find_hc_idx(&ec, in->a) < 0) continue;
          if (spec_add && ii > 0) {
            int idx_v = in->b;
            const LirInst *prev = &bb->insts[ii - 1];
            if (idx_v >= 0 && uc[idx_v] == 1 &&
                prev->dst == idx_v && prev->op == LIR_BINOP && prev->u.binop == LBIN_ADD &&
                prev->a >= 0 && prev->b >= 0 &&
                fn->vals[prev->a].repr.as_ty == TY_INT && fn->vals[prev->a].repr.kind == RK_SCALAR) {
              const LirInst *kdef = plan.def_inst[prev->b];
              if (kdef && kdef->op == LIR_CONST_INT && kdef->u.i >= -1024 && kdef->u.i <= 1024)
                spec_add[idx_v] = 1;
            }
          }
          if (in->u.get.opt && in->dst >= 0 && uc[in->dst] == 1 &&
              !plan.inlined[in->dst] && !fn->vals[in->dst].needs_root &&
              ii + 1 < bb->ninsts) {
            const LirInst *next = &bb->insts[ii + 1];
            if (next->op == LIR_OPT_UNWRAP && next->a == in->dst &&
                next->dst >= 0 && !plan.inlined[next->dst] &&
                fn->vals[next->dst].alias_kind == LIR_ALIAS_NONE)
              fused_uw[in->dst] = next;
          }
        }
      }
      free(hc_uc);
      free(uc);
      ec.spec_add = spec_add;
      ec.dead_hc_load = dead_hc_load;
      ec.fused_uw = fused_uw;
    }
  }

  /* 1. Declare non-aliased, non-inlined, surviving physical homes once at function top. */
  unsigned char *home_live = NULL;
  if ((spec_add || dead_hc_load || fused_uw) && fn->nvals > 0) {
    home_live = sp_xcalloc((size_t)fn->nvals, 1);
    for (int i = 0; i < fn->nvals; i++) {
      const LirVal *v = &fn->vals[i];
      if (!plan.defined[i] || v->alias_kind != LIR_ALIAS_NONE || plan.inlined[i]) continue;
      if ((spec_add && spec_add[i]) || (dead_hc_load && dead_hc_load[i]) || (fused_uw && fused_uw[i]))
        continue;
      int h = plan.home[i];
      if (h >= 0 && h < fn->nvals) home_live[h] = 1;
    }
  }
  for (int i = 0; i < fn->nvals; i++) {
    const LirVal *v = &fn->vals[i];
    if (plan.home[i] != i || !plan.defined[i] || v->alias_kind != LIR_ALIAS_NONE || plan.inlined[i])
      continue;
    if (home_live && !home_live[i]) continue;
    buf_puts(b, "  ");
    emit_lir_val_ctype(c, v, b);
    buf_printf(b, " _lt%d = ", i);
    emit_lir_val_zero(c, v, b);
    buf_puts(b, ";\n");
  }
  free(home_live);
  /* 1b. Declare ensure-region unwind/cause save slots at function top. */
  for (int es = 0; es < fn->n_ensure_slots; es++) {
    buf_printf(b, "  sp_unwind_state _luw%d = {0}; void *_lic%d = NULL; int _lrsp%d = 0;\n", es, es, es);
    buf_printf(b, "  SP_GC_ROOT_RBVAL(_luw%d.value);\n", es);
  }
  if (has_chunked_poll) buf_puts(b, "  unsigned _sp_lp = 0;\n");
  for (int k = 0; k < ec.nhc; k++) {
    const LirSlotDesc *sl = &fn->slots[ec.hc_slot[k]];
    if (ec.hc_ty[k] == TY_FLOAT_ARRAY) {
      buf_printf(b, "  sp_FloatArray *_hca%d = %s; sp_float *_hcd%d = _hca%d ? _hca%d->data : NULL; sp_int _hcn%d = _hca%d ? SP_FLOAT_NILFREE_LEN(_hca%d) : 0;\n",
                 k, sl->c_name, k, k, k, k, k, k);
    }
    else {
      buf_printf(b, "  sp_IntArray *_hca%d = %s; sp_int *_hcd%d = _hca%d ? (_hca%d->data + _hca%d->start) : NULL; sp_int _hcn%d = _hca%d ? SP_INT_NILFREE_LEN(_hca%d) : 0;\n",
                 k, sl->c_name, k, k, k, k, k, k, k);
    }
  }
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
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      const LirInst *uw = (fused_uw && in->op == LIR_ARRAY_GET && in->dst >= 0) ? fused_uw[in->dst] : NULL;
      emit_lir_inst(&ec, in, uw, b);
      if (uw) ii++;
    }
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
        if (fn->is_toplevel) {
          buf_puts(b, "  goto _bb_lir_exit;\n");
          emitted_toplevel_exit = 1;
        }
        else {
          buf_puts(b, "  return;\n");
        }
        break;
      case LIR_TERM_RAISE:
        if (bb->term.raise_site)
          buf_printf(b, "  sp_raise_site = %s;\n", bb->term.raise_site);
        if (bb->term.ret_val >= 0) {
          const char *ec_name = bb->term.exc_cls ? bb->term.exc_cls : "RuntimeError";
          char *rv = lir_expr_str(&ec, bb->term.ret_val);
          if (!fn->vals[bb->term.ret_val].non_null) {
            if (bb->term.exc_cls)
              buf_printf(b, "  if (SP_UNLIKELY(!%s)) sp_raise_cls_u(\"%s\", (&(\"\\xff\")[1]));\n", rv, ec_name);
            else
              buf_printf(b, "  if (SP_UNLIKELY(!%s)) sp_raise_cls(\"TypeError\", \"exception class/object expected\");\n", rv);
          }
          buf_printf(b, "  sp_raise_cls_handle(\"%s\", %s);\n", ec_name, rv);
          free(rv);
        }
        else {
          buf_puts(b, "  (sp_cur_handled() ? sp_raise_exc((volatile sp_Exception *)sp_cur_handled()) : sp_raise(sp_exc_no_msg));\n");
        }
        break;
      case LIR_TERM_RAISE_NOMETHOD: {
        g_cgp.tu_poly_values = 1;
        char *rv = lir_expr_str(&ec, bb->term.ret_val);
        if (bb->term.is_private) {
          if (bb->term.nargs > 0) {
            buf_printf(b, "  sp_raise_nomethod(sp_priv_nomethod_msg_args(\"%s\", %s, %d, (sp_RbVal[]){",
                       bb->term.exc_cls, rv, bb->term.nargs);
            for (int k = 0; k < bb->term.nargs; k++) {
              if (k) buf_puts(b, ", ");
              emit_lir_expr(&ec, bb->term.args[k], b);
            }
            buf_puts(b, "}));\n");
          }
          else {
            buf_printf(b, "  sp_raise_nomethod(sp_priv_nomethod_msg_args(\"%s\", %s, 0, NULL));\n",
                       bb->term.exc_cls, rv);
          }
        }
        else if (bb->term.nargs > 0) {
          buf_printf(b, "  sp_raise_nomethod(sp_nomethod_msg_args(\"%s\", %s, %d, (sp_RbVal[]){",
                     bb->term.exc_cls, rv, bb->term.nargs);
          for (int k = 0; k < bb->term.nargs; k++) {
            if (k) buf_puts(b, ", ");
            emit_lir_expr(&ec, bb->term.args[k], b);
          }
          buf_puts(b, "}));\n");
        }
        else {
          buf_printf(b, "  sp_raise_nomethod(sp_nomethod_msg(\"%s\", %s));\n", bb->term.exc_cls, rv);
        }
        free(rv);
        break;
      }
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
      case LIR_TERM_ABORT:
        if (bb->term.ret_val >= 0) {
          char *rv = lir_expr_str(&ec, bb->term.ret_val);
          if (fn->vals[bb->term.ret_val].non_null)
            buf_printf(b, "  sp_abort_raise(sp_String_cstr(%s));\n", rv);
          else
            buf_printf(b, "  sp_abort_raise(%s ? sp_String_cstr(%s) : NULL);\n", rv, rv);
          free(rv);
        }
        else {
          buf_puts(b, "  sp_abort_raise((const char *)0);\n");
        }
        break;
      case LIR_TERM_UNREACHABLE:
      case LIR_TERM_NONE:
        buf_puts(b, "  SP_UNREACHABLE();\n");
        break;
    }
    if (bi == shrink_bb) buf_puts(b, "  }\n");
  }
  if (emitted_toplevel_exit) buf_puts(b, "_bb_lir_exit: ;\n");

  free(fused_uw);
  free(dead_hc_load);
  free(spec_add);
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
  buf_printf(b, "fn %s(", fn->is_toplevel ? "_sp_main_body" : ((c && s) ? mc_method((Compiler *)c, s) : "<anon>"));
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
        case LIR_CONST_STR: {
          buf_printf(b, "const_str%s \"", in->u.str.frozen ? "_frozen" : "");
          const unsigned char *sp = (const unsigned char *)(in->u.str.bytes ? in->u.str.bytes : "");
          for (int si = 0; si < in->u.str.len; si++) {
            if (sp[si] == '\0') buf_puts(b, "\\x00");
            else if (sp[si] == '\n') buf_puts(b, "\\n");
            else if (sp[si] == '"') buf_puts(b, "\\\"");
            else buf_printf(b, "%c", (char)sp[si]);
          }
          buf_puts(b, "\"");
          break;
        }
        case LIR_CONST_SYM:     buf_printf(b, "const_sym :%s", in->u.sym.name ? in->u.sym.name : ""); break;
        case LIR_CONST_CLASS:
          if (in->u.cls.name) buf_printf(b, "const_class %d(%s)", in->u.cls.id, in->u.cls.name);
          else buf_printf(b, "const_class %d", in->u.cls.id);
          break;
        case LIR_LOAD_SELF:     buf_puts(b, "load_self"); break;
        case LIR_LOAD_SLOT:     buf_puts(b, "load_slot "); lir_dump_slot(fn, in->u.slot_id, b); break;
        case LIR_STORE_SLOT:    buf_puts(b, "store_slot "); lir_dump_slot(fn, in->u.slot_id, b); buf_printf(b, ", v%d", in->a); break;
        case LIR_BINOP:         buf_printf(b, "binop %s v%d, v%d", lir_binop_name(in->u.binop), in->a, in->b); break;
        case LIR_UNOP:          buf_printf(b, "unop %s v%d", lir_unop_name(in->u.unop), in->a); break;
        case LIR_BOX:           buf_printf(b, "box v%d", in->a); break;
        case LIR_UNBOX:
          if (in->u.unbox.arg_int_chk) buf_printf(b, "unbox_arg_int v%d", in->a);
          else if (in->u.unbox.slot_ck) buf_printf(b, "unbox_slot_ck(%s, %s) v%d", ty_name(in->u.unbox.ty), in->u.unbox.slot_name ? in->u.unbox.slot_name : "?", in->a);
          else buf_printf(b, "unbox(%s) v%d", ty_name(in->u.unbox.ty), in->a);
          break;
        case LIR_INT_TO_FLOAT:  buf_printf(b, "int_to_float v%d", in->a); break;
        case LIR_OPT_WRAP:      buf_printf(b, "opt_wrap v%d", in->a); break;
        case LIR_OPT_UNWRAP:    buf_printf(b, "opt_unwrap%s v%d",
                                           in->u.unwrap.kind == 4 ? "_bitrecv" :
                                           in->u.unwrap.kind == 5 ? "_arg_of" :
                                           in->u.unwrap.kind == 6 ? "_opnd_in" : "", in->a); break;
        case LIR_IS_NIL:        buf_printf(b, "is_nil v%d", in->a); break;
        case LIR_TRUTHY:        buf_printf(b, "truthy v%d", in->a); break;
        case LIR_IS_A_CORE:     buf_printf(b, "is_a_core(%d) v%d", (int)in->u.core_cls, in->a); break;
        case LIR_TO_S:          buf_printf(b, "%s v%d", in->u.i ? "to_s_box" : "to_s", in->a); break;
        case LIR_STR_APPEND:    buf_printf(b, "str_append%s v%d, v%d",
                                           in->u.str_append_allow_nil == 2 ? "_enc" :
                                           in->u.str_append_allow_nil == 1 ? "_nil" : "", in->a, in->b); break;
        case LIR_ARRAY_ALLOC:   buf_printf(b, "array_alloc(%s, cap=%d)", ty_name(in->u.alloc.ty), in->u.alloc.cap); break;
        case LIR_ARRAY_FILL:
          if (in->b >= 0) buf_printf(b, "array_fill(%s, len=v%d, val=v%d)", ty_name(in->u.ty), in->a, in->b);
          else buf_printf(b, "array_fill(%s, len=v%d, nil)", ty_name(in->u.ty), in->a);
          break;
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
        case LIR_PROC_CALL:
          buf_printf(b, "%s v%d(", in->u.proc_call.is_yield ? "proc_yield" : "proc_call", in->a);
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
          if (in->c_op >= 0) buf_printf(b, ", v%d", in->c_op);
          buf_puts(b, ")");
          break;
        }
        case LIR_CALL_MATH:
          if (in->b >= 0) buf_printf(b, "call_math %s(v%d, v%d)", bop_math_c_fn(in->u.math.op), in->a, in->b);
          else buf_printf(b, "call_math %s(v%d)", bop_math_c_fn(in->u.math.op), in->a);
          break;
        case LIR_RT_CALL: {
          const LirRtOpSpec *sp = lir_rt_op_spec(in->u.rt_op);
          buf_printf(b, "rt_call %s(", sp ? sp->dump_name : "?");
          int n = sp ? sp->nargs : 0;
          for (int k = 0; k < n; k++) {
            int vid = (k == 0) ? in->a : (k == 1) ? in->b : (k == 2) ? in->c_op : (in->nargs > 0 ? in->args[0] : -1);
            buf_printf(b, "%sv%d", k ? ", " : "", vid);
          }
          buf_puts(b, ")");
          break;
        }
        case LIR_CLASS_OF:
          buf_printf(b, "class_of v%d", in->a);
          break;
        case LIR_POLY_SLICE2:
          buf_printf(b, "poly_slice2%s v%d, v%d, v%d", in->u.i ? "_poly" : "", in->a, in->b, in->c_op);
          break;
        case LIR_POLY_CASE_INT:
          buf_printf(b, "poly_case_int v%d [%d keys, miss=%lld]", in->a, in->u.poly_case.nkeys, in->u.poly_case.miss);
          break;
        case LIR_RANGE_NEW:
          buf_printf(b, "range_new v%d%s v%d", in->a, in->u.i ? "..." : "..", in->b);
          break;
        case LIR_ARRAY_WIDEN:
          buf_printf(b, "array_widen(%s -> PolyArray) v%d", ty_name(fn->vals[in->a].repr.as_ty), in->a);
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
        case LIR_CLASS_PRESENT_CHK:
          buf_printf(b, "class_present_chk #%d \"%s\"", in->u.cls.id, in->u.cls.name ? in->u.cls.name : "?");
          break;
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
        case LIR_EXC_MATCH_STD:
          if (in->u.exc_cls) buf_printf(b, "exc_match(%s)", in->u.exc_cls);
          else buf_puts(b, "exc_match_std");
          break;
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
      case LIR_TERM_RAISE:
        if (bb->term.ret_val >= 0) buf_printf(b, "raise(%s) v%d", bb->term.exc_cls ? bb->term.exc_cls : "RuntimeError", bb->term.ret_val);
        else buf_puts(b, "raise");
        break;
      case LIR_TERM_RAISE_NOMETHOD:
        buf_printf(b, "%s(%s) v%d",
                   bb->term.is_private ? "raise_private_nomethod" : "raise_nomethod",
                   bb->term.exc_cls ? bb->term.exc_cls : "?", bb->term.ret_val);
        if (bb->term.nargs > 0) {
          buf_puts(b, "(");
          for (int k = 0; k < bb->term.nargs; k++) buf_printf(b, "%sv%d", k ? ", " : "", bb->term.args[k]);
          buf_puts(b, ")");
        }
        break;
      case LIR_TERM_RERAISE:
        if (bb->term.ret_val >= 0) buf_printf(b, "reraise v%d", bb->term.ret_val);
        else buf_puts(b, "reraise");
        break;
      case LIR_TERM_ABORT:
        if (bb->term.ret_val >= 0) buf_printf(b, "abort v%d", bb->term.ret_val);
        else buf_puts(b, "abort");
        break;
      case LIR_TERM_UNREACHABLE: buf_puts(b, "unreachable"); break;
      case LIR_TERM_NONE:        buf_puts(b, "<unterminated>"); break;
    }
    buf_puts(b, "\n");
  }
}
