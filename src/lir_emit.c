/* lir_emit.c -- Linear, mechanical strict-SSA LIR -> C emitter.
   Zero g_pre hoisting, zero GNU statement expressions, zero dual-face String
   conversions (TY_STRING uses emit_storage_ctype -> sp_String *), and zero
   manual GC-rooting heuristics: every non-aliased virtual value with
   needs_root == 1 (from lir_compute_gc_roots) is rooted once at function entry,
   SSA block-parameter edges are lowered via cycle-safe parallel copies, and
   pure constants + single-use same-block non-raising expressions are inlined
   directly into C to keep emitted C compact without complicating LIR. */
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
  const LirInst **def_inst;
  unsigned char *inlined;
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
  if (v->alias_kind == LIR_ALIAS_LOCAL && fn->scope && v->alias_slot >= 0 && v->alias_slot < fn->scope->nlocals) {
    buf_printf(b, "lv_%s", rename_local(fn->scope->locals[v->alias_slot].name));
    return;
  }
  buf_printf(b, "_lt%d", ec->home[vid]);
}

static int lir_inst_is_pure_const(const LirInst *in) {
  switch (in->op) {
    case LIR_CONST_INT:
    case LIR_CONST_FLOAT:
    case LIR_CONST_BOOL:
    case LIR_CONST_NIL:
    case LIR_CONST_SYM:
      return 1;
    case LIR_CONST_STR:
      return in->u.str.frozen != 0;
    default:
      return 0;
  }
}

static int lir_inst_is_pure_inline_op(const LirFunc *fn, const LirInst *in) {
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
      if (av->repr.as_ty == TY_FLOAT && bv->repr.as_ty == TY_FLOAT) {
        return bop != LBIN_MOD;
      }
      if (av->repr.as_ty == TY_BOOL || av->repr.as_ty == TY_SYMBOL) {
        return bop == LBIN_EQ || bop == LBIN_NE;
      }
      return 0;
    }
    default:
      return 0;
  }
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
      int fid = fzl_intern_raw(in->u.str.bytes ? in->u.str.bytes : "",
                               in->u.str.bytes ? (size_t)in->u.str.len : 0);
      buf_printf(b, "(&_fzl_%s_o.s)", fzl_id_name(fid));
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

static void lir_mark_use(int vid, int bb_id, int *use_cnt, int *use_bb,
                         unsigned char *multi_print, int is_multi) {
  if (vid < 0) return;
  use_cnt[vid]++;
  if (use_bb[vid] == -1) use_bb[vid] = bb_id;
  else if (use_bb[vid] != bb_id) use_bb[vid] = -2;
  if (is_multi) multi_print[vid] = 1;
}

/* Compute safe pure C expression inlining set:
   - Tier A (pure scalar/nil/sym constants): always inlined (never emit _tN).
   - Tier B (pure non-raising same-block single-use ops, depth <= 3): inlined
     only when the single consumer prints the operand at most once. Every
     operand is an immutable SSA value, block param (constant within the
     block), or read-only local/self alias, so inlining is 100% order- and
     value-preserving. */
static void lir_plan_inlining(const LirFunc *fn, const LirInst **def_inst,
                              unsigned char *defined, unsigned char *inlined, int *home) {
  int nv = fn->nvals;
  if (nv <= 0) return;
  int *def_bb = sp_xmalloc(sizeof(int) * (size_t)nv);
  int *use_cnt = sp_xcalloc((size_t)nv, sizeof(int));
  int *use_bb = sp_xmalloc(sizeof(int) * (size_t)nv);
  unsigned char *multi = sp_xcalloc((size_t)nv, 1);
  for (int i = 0; i < nv; i++) { def_bb[i] = -1; use_bb[i] = -1; }

  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    for (int pi = 0; pi < bb->nparams; pi++) defined[bb->params[pi]] = 1;
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      if (in->dst >= 0) { def_inst[in->dst] = in; def_bb[in->dst] = bi; defined[in->dst] = 1; }
      int ma = 0, mb = 0;
      switch (in->op) {
        case LIR_BINOP:
          if (fn->vals[in->a].repr.kind == RK_OPT || fn->vals[in->b].repr.kind == RK_OPT) { ma = 1; mb = 1; }
          break;
        case LIR_OPT_UNWRAP:
        case LIR_BOX:
        case LIR_UNBOX:
          ma = 1;
          break;
        case LIR_STORE_SLOT:
          if (in->u.slot.kind == HK_IVAR && in->u.slot.is_opt) ma = 1;
          break;
        case LIR_ARRAY_GET:
        case LIR_ARRAY_SET:
        case LIR_ARRAY_PUSH:
        case LIR_HASH_GET:
          if (!fn->vals[in->a].non_null) ma = 1;
          break;
        case LIR_HASH_SET:
          if (!fn->vals[in->a].non_null || !in->u.skip_frozen) ma = 1;
          break;
        case LIR_CALL_DIRECT:
          if (in->a >= 0 && !fn->vals[in->a].non_null) ma = 1;
          break;
        case LIR_CALL_OP: {
          const BuiltinOp *row = in->u.bop.row;
          if (!row || row->prim == BP_ZERO_TEMPLATE || !fn->vals[in->a].non_null) ma = 1;
          if (row && row->prim == BP_STR_PLUS && in->b >= 0 && !fn->vals[in->b].non_null) mb = 1;
          break;
        }
        default:
          break;
      }
      lir_mark_use(in->a, bi, use_cnt, use_bb, multi, ma);
      lir_mark_use(in->b, bi, use_cnt, use_bb, multi, mb);
      lir_mark_use(in->c_op, bi, use_cnt, use_bb, multi, 0);
      for (int k = 0; k < in->nargs; k++)
        lir_mark_use(in->args[k], bi, use_cnt, use_bb, multi, 0);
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
    else if (t->kind == LIR_TERM_RET) {
      lir_mark_use(t->ret_val, bi, use_cnt, use_bb, multi, 0);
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
        inlined[v] = 1;
        depth[v] = 0;
        continue;
      }
      if (use_cnt[v] == 1 && use_bb[v] == bi && !multi[v] && lir_inst_is_pure_inline_op(fn, in)) {
        unsigned char da = (in->a >= 0 && inlined[in->a]) ? depth[in->a] : 0;
        unsigned char db = (in->b >= 0 && inlined[in->b]) ? depth[in->b] : 0;
        unsigned char d = (da > db ? da : db) + 1;
        if (d <= 3) {
          inlined[v] = 1;
          depth[v] = d;
        }
      }
    }
  }

  /* Physical home reuse for intra-block rooted values: instruction-defined
     rooted values whose uses are confined to their defining block never
     interfere across blocks or with block parameters. Match exact C storage
     type (gc_kind, as_ty, kind) and never share two values in the same block. */
  int *pool = sp_xmalloc(sizeof(int) * (size_t)nv);
  unsigned char *used_in_bb = sp_xcalloc((size_t)nv, 1);
  int pool_sz = 0;
  for (int v = 0; v < nv; v++) home[v] = v;
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    int n_used = 0;
    for (int ii = 0; ii < bb->ninsts; ii++) {
      int v = bb->insts[ii].dst;
      if (v < 0 || use_bb[v] != bi || !fn->vals[v].needs_root ||
          fn->vals[v].alias_kind != LIR_ALIAS_NONE || inlined[v])
        continue;
      const LirVal *vv = &fn->vals[v];
      int found = -1;
      for (int p = 0; p < pool_sz; p++) {
        if (used_in_bb[p]) continue;
        const LirVal *pv = &fn->vals[pool[p]];
        if (pv->gc_kind == vv->gc_kind &&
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
      used_in_bb[found] = 1;
      home[v] = pool[found];
      n_used++;
    }
    if (n_used > 0) memset(used_in_bb, 0, (size_t)pool_sz);
  }
  free(used_in_bb);
  free(pool);
  free(depth);
  free(multi);
  free(use_bb);
  free(use_cnt);
  free(def_bb);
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

static void emit_lir_slot_name(const Compiler *c, const LirFunc *fn, const LirSlot *sl, char *out, size_t cap) {
  switch ((HolderKind)sl->kind) {
    case HK_LOCAL:
      snprintf(out, cap, "lv_%s", rename_local(fn->scope->locals[sl->idx].name));
      return;
    case HK_IVAR:
      snprintf(out, cap, "self->iv_%s", iv_c(c->classes[sl->cid].ivars[sl->idx] + 1));
      return;
    case HK_GVAR:
      snprintf(out, cap, "gv_%s", c->gvars[sl->idx].name);
      return;
    default:
      snprintf(out, cap, "/*bad_slot*/0");
      return;
  }
}

static void emit_lir_call_op(const LirEmitCtx *ec, const LirInst *in,
                             const char *rd, const char *ra, const char *rb, Buf *b) {
  const LirFunc *fn = ec->fn;
  const LirVal *av = &fn->vals[in->a];
  const LirVal *bv = in->b >= 0 ? &fn->vals[in->b] : NULL;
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
      const char *k = (at == TY_POLY_ARRAY) ? "Poly" : array_kind(at);
      const char *ix = (row->prim == BP_ARR_FIRST) ? "0LL" : "-1LL";
      if (at == TY_STR_ARRAY) buf_printf(b, "%s = sp_StrArray_get_e(%s, %s);\n", rd, ra, ix);
      else if (in->u.bop.opt) buf_printf(b, "%s = sp_%sArray_oget(%s, %s);\n", rd, k, ra, ix);
      else buf_printf(b, "%s = sp_%sArray_get(%s, %s);\n", rd, k, ra, ix);
      return;
    }
    case BP_STR_PLUS:
      if (!bv->non_null)
        buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_raise_cls(\"TypeError\", \"no implicit conversion of nil into String\");\n  ", rb);
      buf_printf(b, "%s = sp_String_new_fresh(sp_str_concat(sp_String_cstr(%s), sp_String_cstr(%s)));\n", rd, ra, rb);
      return;
    case BP_STR_LEN:
      buf_printf(b, "%s = (sp_int)sp_str_length(sp_String_cstr(%s));\n", rd, ra);
      return;
    case BP_ZERO_TEMPLATE:
      buf_printf(b, "%s = ", rd);
      bop_emit_zero_template(row, ra, b);
      buf_puts(b, ";\n");
      return;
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
    emit_loop_polls(c, in->node, b, 1, 1, 1, 0);
    return;
  }

  if (in->node >= 0) emit_line_directive(c, in->node, b);
  buf_puts(b, "  ");

  if (lir_inst_is_pure_const(in) || lir_inst_is_pure_inline_op(fn, in)) {
    emit_lir_vname(ec, in->dst, b);
    buf_puts(b, " = ");
    emit_lir_pure_rhs(ec, in, b);
    buf_puts(b, ";\n");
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
      char sref[256];
      emit_lir_slot_name(c, fn, &in->u.slot, sref, sizeof sref);
      if (in->u.slot.kind == HK_IVAR && in->u.slot.is_opt) {
        char ntest[256];
        ivar_nilbit_test(c, in->u.slot.cid, in->u.slot.idx, "self->", ntest, sizeof ntest);
        buf_printf(b, "%s = (%s ? %s : %s(%s));\n",
                   rd, ntest, oint_nil(in->u.slot.ty), oint_of(in->u.slot.ty), sref);
      }
      else {
        buf_printf(b, "%s = %s;\n", rd, sref);
      }
      break;
    }
    case LIR_STORE_SLOT: {
      char sref[256];
      emit_lir_slot_name(c, fn, &in->u.slot, sref, sizeof sref);
      if (in->u.slot.kind == HK_IVAR) {
        emit_frozen_obj_guard(c, in->u.slot.cid, "self", b);
        if (in->u.slot.is_opt) {
          char nf[280], ba[280];
          snprintf(nf, sizeof nf, "%s.nil", ra);
          ivar_nilbit_assign(c, in->u.slot.cid, in->u.slot.idx, "self->", nf, ba, sizeof ba);
          buf_printf(b, "%s; %s = %s.v;\n", ba, sref, ra);
        }
        else {
          const LirInst *def_a = (in->a >= 0 && in->a < fn->nvals) ? ec->def_inst[in->a] : NULL;
          int static_val = def_a && (def_a->op == LIR_CONST_NIL ||
                                     (def_a->op == LIR_CONST_STR && def_a->u.str.frozen));
          if (static_val && av->gc_kind != LIR_GC_NONE)
            buf_printf(b, "SP_GC_STORE_STATIC(%s, %s);\n", sref, ra);
          else
            buf_printf(b, "%s = %s;\n", sref, ra);
        }
        const char *ivn = c->classes[in->u.slot.cid].ivars[in->u.slot.idx];
        char mk[320];
        const char *m = ivn ? ivar_set_mark(c, in->u.slot.cid, ivn, "self", "->", mk, sizeof mk) : NULL;
        if (m) {
          buf_printf(b, "  %s\n", m);
          if (m != mk) free((void *)m);
        }
      }
      else if (in->u.slot.kind == HK_GVAR) {
        char gn[256];
        snprintf(gn, sizeof gn, "$%s", c->gvars[in->u.slot.idx].name);
        buf_printf(b, "%s = %s;\n", sref, ra);
        if (gvar_defined_probed(c, gn))
          buf_printf(b, "  gvdef_%s = 1;\n", c->gvars[in->u.slot.idx].name);
      }
      else {
        buf_printf(b, "%s = %s;\n", sref, ra);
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
    case LIR_ARRAY_ALLOC: {
      TyKind at = in->u.alloc.ty;
      const char *k = (at == TY_POLY_ARRAY) ? "Poly" : array_kind(at);
      if (in->u.alloc.cap > 0 && at != TY_STR_ARRAY)
        buf_printf(b, "%s = sp_%sArray_new_cap(%d);\n", rd, k, in->u.alloc.cap);
      else
        buf_printf(b, "%s = sp_%sArray_new();\n", rd, k);
      break;
    }
    case LIR_ARRAY_GET: {
      TyKind at = av->repr.as_ty;
      const char *k = (at == TY_POLY_ARRAY) ? "Poly" : array_kind(at);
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
      const char *k = (at == TY_POLY_ARRAY) ? "Poly" : array_kind(at);
      int is_opt = (at == TY_INT_ARRAY || at == TY_FLOAT_ARRAY) && fn->vals[in->c_op].repr.kind == RK_OPT;
      if (!av->non_null) buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"[]=\");\n  ", ra);
      emit_elem_entry(b, 0, at, k, is_opt ? "oset" : "set", "");
      buf_printf(b, "(%s, %s, %s);\n", ra, rb, rc);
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
    case LIR_CALL_OP:
      emit_lir_call_op(ec, in, rd, ra, rb, b);
      break;
    case LIR_CALL_DIRECT: {
      Scope *cal = &c->scopes[in->u.call.mi];
      ScopeAbi cabi = repr_scope_abi(c, in->u.call.mi);
      if (cabi.takes_self && cabi.self_kind == SA_SELF_PTR && !av->non_null)
        buf_printf(b, "if (SP_UNLIKELY(!%s)) sp_nil_recv(\"%s\");\n  ",
                   ra, in->u.call.name ? in->u.call.name : (cal->name ? cal->name : "call"));
      if (in->dst >= 0 && !cabi.ret_void) buf_printf(b, "%s = ", rd);
      buf_printf(b, "%s(", mc_method(c, cal));
      int first = 1;
      if (cabi.takes_self) {
        buf_puts(b, cabi.self_kind == SA_SELF_NIL ? "0" : ra);
        first = 0;
      }
      for (int i = 0; i < in->nargs; i++) {
        if (!first) buf_puts(b, ", ");
        emit_lir_expr(ec, in->args[i], b);
        first = 0;
      }
      buf_puts(b, ");\n");
      if (in->dst >= 0 && cabi.ret_void) {
        buf_printf(b, "  %s = ", rd);
        emit_lir_val_zero(c, dv, b);
        buf_puts(b, ";\n");
      }
      break;
    }
    case LIR_OBJ_NEW: {
      buf_printf(b, "%s = sp_%s_new(", rd, c->classes[in->u.obj_new.cid].c_name);
      for (int i = 0; i < in->nargs; i++) {
        if (i) buf_puts(b, ", ");
        emit_lir_expr(ec, in->args[i], b);
      }
      buf_puts(b, ");\n");
      break;
    }
    default:
      assert(0 && "unhandled LirOp in emit_lir_inst");
      abort();
  }

  free(rd);
  free(ra);
  free(rb);
  free(rc);
}

void lir_emit_c(Compiler *c, const LirFunc *fn, Buf *b) {
  const LirInst **def_inst = fn->nvals > 0 ? sp_xcalloc((size_t)fn->nvals, sizeof *def_inst) : NULL;
  unsigned char *defined = fn->nvals > 0 ? sp_xcalloc((size_t)fn->nvals, 1) : NULL;
  unsigned char *inlined = fn->nvals > 0 ? sp_xcalloc((size_t)fn->nvals, 1) : NULL;
  int *home = fn->nvals > 0 ? sp_xmalloc(sizeof(int) * (size_t)fn->nvals) : NULL;
  lir_plan_inlining(fn, def_inst, defined, inlined, home);

  LirEmitCtx ec = { c, fn, fn->nvals, def_inst, inlined, home };

  /* 1. Declare non-aliased, non-inlined, surviving SSA virtual values once at function top. */
  for (int i = 0; i < fn->nvals; i++) {
    const LirVal *v = &fn->vals[i];
    if (home[i] != i || !defined[i] || v->alias_kind != LIR_ALIAS_NONE || inlined[i]) continue;
    buf_puts(b, "  ");
    emit_lir_val_ctype(c, v, b);
    buf_printf(b, " _lt%d = ", i);
    emit_lir_val_zero(c, v, b);
    buf_puts(b, ";\n");
  }
  /* 2. Emit GC roots ONLY for non-aliased surviving physical homes proven live across a safepoint. */
  for (int i = 0; i < fn->nvals; i++) {
    const LirVal *v = &fn->vals[i];
    if (home[i] != i || !defined[i] || !v->needs_root || v->alias_kind != LIR_ALIAS_NONE) continue;
    switch ((LirGcKind)v->gc_kind) {
      case LIR_GC_PTR:    buf_printf(b, "  SP_GC_ROOT(_lt%d);\n", i); break;
      case LIR_GC_RBVAL:  buf_printf(b, "  SP_GC_ROOT_RBVAL(_lt%d);\n", i); break;
      case LIR_GC_SRANGE: buf_printf(b, "  SP_GC_ROOT_SRANGE(_lt%d);\n", i); break;
      case LIR_GC_VOBJ:   assert(0 && "RK_VOBJ not yet supported in LIR"); abort();
      case LIR_GC_NONE:   break;
    }
  }
  /* 3. Emit flat basic blocks linearly with parallel-copy edge lowering. */
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    if (bi > 0) buf_printf(b, "_bb%d: ;\n", bb->id);
    for (int ii = 0; ii < bb->ninsts; ii++)
      emit_lir_inst(&ec, &bb->insts[ii], b);
    if (bb->term.node >= 0) emit_line_directive(c, bb->term.node, b);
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
      case LIR_TERM_RET:
        buf_puts(b, "  return ");
        emit_lir_expr(&ec, bb->term.ret_val, b);
        buf_puts(b, ";\n");
        break;
      case LIR_TERM_RET_VOID:
        buf_puts(b, "  return;\n");
        break;
      case LIR_TERM_UNREACHABLE:
        buf_puts(b, "  SP_UNREACHABLE();\n");
        break;
      case LIR_TERM_NONE:
        break;
    }
  }
  if (!fn->abi.ret_void && (fn->nblocks == 0 || fn->blocks[fn->nblocks - 1].term.kind != LIR_TERM_RET))
    buf_printf(b, "  return %s;\n", method_ret_zero(c, fn->scope));

  free(home);
  free(inlined);
  free(defined);
  free(def_inst);
}
