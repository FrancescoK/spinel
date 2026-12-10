/* lir.c -- Flat typed CFG LIR construction, backward-liveness GC rooting,
   and textual dumper (--dump-lir). See docs/internals/lir-design.md. */
#include "codegen_internal.h"
#include "lir.h"
#include <stdint.h>

int g_opt_lir = 0;
int g_dump_lir = 0;

LirFunc *lir_func_new(Scope *s, TyKind ret_ty, int ret_handle, int is_void) {
  LirFunc *fn = sp_xcalloc(1, sizeof *fn);
  fn->scope = s;
  fn->ret_ty = ret_ty;
  fn->ret_handle = (unsigned char)(ret_handle != 0);
  fn->is_void = (unsigned char)(is_void != 0);
  return fn;
}

void lir_func_free(LirFunc *fn) {
  if (!fn) return;
  for (int i = 0; i < fn->nblocks; i++) {
    LirBlock *bb = &fn->blocks[i];
    for (int j = 0; j < bb->ninsts; j++) free(bb->insts[j].args);
    free(bb->insts);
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
  bb->term.kind = LIR_TERM_NONE;
  bb->term.cond = -1;
  bb->term.target = -1;
  bb->term.else_target = -1;
  bb->term.ret_val = -1;
  bb->term.node = -1;
  return id;
}

static LirGcKind lir_gc_kind_for(Compiler *c, TyKind ty, ReprKind rk, int handle) {
  if (rk == RK_BOXED || ty == TY_POLY) return LIR_GC_RBVAL;
  if (rk == RK_OPT || rk == RK_SCALAR || rk == RK_NONE) return LIR_GC_NONE;
  if (ty == TY_STRING) return handle ? LIR_GC_PTR : LIR_GC_STR;
  if (ty == TY_STR_RANGE) return LIR_GC_SRANGE;
  if (comp_ty_value_obj(c, ty)) return ty_gc_holds_refs(c, ty) ? LIR_GC_VOBJ : LIR_GC_NONE;
  if (needs_root(ty)) return LIR_GC_PTR;
  return LIR_GC_NONE;
}

int lir_new_val(Compiler *c, LirFunc *fn, TyKind ty, ReprKind rk, int handle) {
  SP_VEC_ENSURE(fn->vals, fn->cap_vals, fn->nvals + 1, 16);
  int id = fn->nvals++;
  LirVal *v = &fn->vals[id];
  memset(v, 0, sizeof *v);
  v->id = id;
  v->ty = ty;
  v->rk = (unsigned char)rk;
  v->handle = (unsigned char)(handle != 0);
  v->gc_kind = (unsigned char)lir_gc_kind_for(c, ty, rk, handle);
  return id;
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
  in->aux_i = -1;
  in->node = node;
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

/* Structural safepoint predicate: can executing `in` allocate or invoke code
   that may trigger GC? Conservative by construction: anything not proved
   allocation-free returns 1. */
int lir_inst_may_gc(const LirFunc *fn, const LirInst *in) {
  switch (in->op) {
    case LIR_NOP:
    case LIR_MOV:
    case LIR_CONST_INT:
    case LIR_CONST_FLOAT:
    case LIR_CONST_BOOL:
    case LIR_CONST_NIL:
    case LIR_CONST_SYM:
    case LIR_LOAD_SELF:
    case LIR_LOAD_LOCAL:
    case LIR_STORE_LOCAL:
    case LIR_LOAD_IVAR:
    case LIR_INT_TO_FLOAT:
    case LIR_OPT_WRAP:
    case LIR_OPT_IS_NIL:
    case LIR_IS_NULL:
    case LIR_TRUTHY:
    case LIR_ARRAY_LEN:
    case LIR_HASH_LEN:
    case LIR_STR_LEN:
      return 0;
    case LIR_BINOP:
      return in->imm_i == LBIN_STR_ADD;
    case LIR_UNOP:
      return 0;
    case LIR_OPT_UNWRAP:
      /* Phase 0 methods have no in-frame rescue handlers, so raising unwinds
         out of the frame and no live temp continues. Phase 2 must treat
         raising ops as safepoints once begin/rescue edges exist in the CFG. */
      return 0;
    case LIR_BOX: {
      /* Boxing scalar/bool/nil/ptr/handle does not allocate; boxing a struct
         or raw bytes string may allocate. */
      if (in->a < 0 || in->a >= fn->nvals) return 1;
      const LirVal *sv = &fn->vals[in->a];
      if (sv->rk == RK_SCALAR || sv->rk == RK_OPT || sv->rk == RK_BOXED ||
          (sv->rk == RK_PTR && (sv->ty != TY_STRING || sv->handle)))
        return 0;
      return 1;
    }
    case LIR_UNBOX:
      /* Unboxing to String/Array/Hash can allocate (e.g. sp_poly_as_strbuf). */
      return 1;
    case LIR_CONST_STR:
    case LIR_STORE_IVAR:
    case LIR_ARRAY_NEW:
    case LIR_ARRAY_GET:
    case LIR_ARRAY_SET:
    case LIR_ARRAY_PUSH:
    case LIR_ARRAY_FIRST:
    case LIR_ARRAY_LAST:
    case LIR_HASH_NEW:
    case LIR_HASH_GET:
    case LIR_HASH_SET:
    case LIR_CALL_DIRECT:
    case LIR_OBJ_NEW:
    case LIR_LOOP_POLL:
      return 1;
  }
  return 1;
}

/* ---- Mechanical GC rooting via backward CFG liveness ---- */

static inline void bs_set(uint64_t *bs, int id) { bs[id >> 6] |= (uint64_t)1 << (id & 63); }
static inline void bs_clr(uint64_t *bs, int id) { bs[id >> 6] &= ~((uint64_t)1 << (id & 63)); }
static inline int  bs_get(const uint64_t *bs, int id) { return (int)((bs[id >> 6] >> (id & 63)) & 1); }

static void lir_mark_use(const LirFunc *fn, uint64_t *use, const uint64_t *def, int id) {
  if (id < 0 || id >= fn->nvals) return;
  if (fn->vals[id].gc_kind == LIR_GC_NONE) return;
  if (!def || !bs_get(def, id)) bs_set(use, id);
}

static void lir_inst_uses(const LirFunc *fn, const LirInst *in, uint64_t *use, const uint64_t *def) {
  lir_mark_use(fn, use, def, in->a);
  lir_mark_use(fn, use, def, in->b);
  lir_mark_use(fn, use, def, in->c_op);
  for (int i = 0; i < in->nargs; i++) lir_mark_use(fn, use, def, in->args[i]);
}

static int lir_local_is_written(const LirFunc *fn, const char *name) {
  for (int b = 0; b < fn->nblocks; b++) {
    const LirBlock *bb = &fn->blocks[b];
    for (int i = 0; i < bb->ninsts; i++) {
      const LirInst *in = &bb->insts[i];
      if (in->op == LIR_STORE_LOCAL && in->imm_s && sp_streq(in->imm_s, name))
        return 1;
    }
  }
  return 0;
}

/* Alias single-def temps loaded from `self` or an immutable local/param
   directly to `self` / `lv_<name>`. `emit_scope_decls` already declares and
   GC-roots every GC-typed local/param, and callers keep `self` rooted across
   instance method calls (as `LIR_CALL_DIRECT` does below, matching legacy
   Spinel's contract), so aliased temps need neither a copy nor a duplicate
   `_gcf` slot. */
static void lir_mark_readonly_aliases(LirFunc *fn) {
  int nv = fn->nvals;
  if (nv == 0) return;
  int *def_cnt = sp_xcalloc((size_t)nv, sizeof(int));
  const LirInst **def_in = sp_xcalloc((size_t)nv, sizeof(const LirInst *));
  for (int b = 0; b < fn->nblocks; b++) {
    const LirBlock *bb = &fn->blocks[b];
    for (int i = 0; i < bb->ninsts; i++) {
      const LirInst *in = &bb->insts[i];
      if (in->dst >= 0 && in->dst < nv) {
        def_cnt[in->dst]++;
        def_in[in->dst] = in;
      }
    }
  }
  for (int i = 0; i < nv; i++) {
    fn->vals[i].alias_name = NULL;
    fn->vals[i].alias_local = 0;
    if (def_cnt[i] != 1) continue;
    const LirInst *in = def_in[i];
    if (in->op == LIR_LOAD_SELF) {
      fn->vals[i].alias_name = "self";
    }
    else if (in->op == LIR_LOAD_LOCAL && in->imm_s && !lir_local_is_written(fn, in->imm_s)) {
      fn->vals[i].alias_name = in->imm_s;
      fn->vals[i].alias_local = 1;
    }
  }
  free(def_cnt);
  free(def_in);
}

void lir_compute_gc_roots(LirFunc *fn) {
  int nv = fn->nvals, nb = fn->nblocks;
  for (int i = 0; i < nv; i++) fn->vals[i].needs_root = 0;
  if (nv == 0 || nb == 0) return;

  lir_mark_readonly_aliases(fn);

  int any_gc = 0;
  for (int i = 0; i < nv; i++)
    if (fn->vals[i].gc_kind != LIR_GC_NONE && !fn->vals[i].alias_name) { any_gc = 1; break; }
  if (!any_gc) return;

  int nw = (nv + 63) / 64;
  size_t bsz = (size_t)nb * (size_t)nw;
  uint64_t *use_b = sp_xcalloc(bsz, sizeof(uint64_t));
  uint64_t *def_b = sp_xcalloc(bsz, sizeof(uint64_t));
  uint64_t *lin   = sp_xcalloc(bsz, sizeof(uint64_t));
  uint64_t *lout  = sp_xcalloc(bsz, sizeof(uint64_t));
  uint64_t *cur   = sp_xcalloc((size_t)nw, sizeof(uint64_t));

  /* 1. Compute per-block use and def sets (forward within each block). */
  for (int b = 0; b < nb; b++) {
    const LirBlock *bb = &fn->blocks[b];
    uint64_t *u = use_b + (size_t)b * (size_t)nw;
    uint64_t *d = def_b + (size_t)b * (size_t)nw;
    for (int i = 0; i < bb->ninsts; i++) {
      const LirInst *in = &bb->insts[i];
      lir_inst_uses(fn, in, u, d);
      if (in->dst >= 0 && in->dst < nv && fn->vals[in->dst].gc_kind != LIR_GC_NONE)
        bs_set(d, in->dst);
    }
    if (bb->term.kind == LIR_TERM_BRANCH) lir_mark_use(fn, u, d, bb->term.cond);
    else if (bb->term.kind == LIR_TERM_RET) lir_mark_use(fn, u, d, bb->term.ret_val);
  }

  /* 2. Backward liveness fixpoint across CFG edges. */
  int changed = 1;
  while (changed) {
    changed = 0;
    for (int b = nb - 1; b >= 0; b--) {
      const LirBlock *bb = &fn->blocks[b];
      uint64_t *lo = lout + (size_t)b * (size_t)nw;
      uint64_t *li = lin  + (size_t)b * (size_t)nw;
      const uint64_t *u = use_b + (size_t)b * (size_t)nw;
      const uint64_t *d = def_b + (size_t)b * (size_t)nw;
      int succs[2], ns = 0;
      if (bb->term.kind == LIR_TERM_JMP && bb->term.target >= 0) succs[ns++] = bb->term.target;
      else if (bb->term.kind == LIR_TERM_BRANCH) {
        if (bb->term.target >= 0) succs[ns++] = bb->term.target;
        if (bb->term.else_target >= 0) succs[ns++] = bb->term.else_target;
      }
      for (int w = 0; w < nw; w++) {
        uint64_t new_out = 0;
        for (int s = 0; s < ns; s++) new_out |= lin[(size_t)succs[s] * (size_t)nw + (size_t)w];
        uint64_t new_in = u[w] | (new_out & ~d[w]);
        if (new_out != lo[w] || new_in != li[w]) {
          lo[w] = new_out;
          li[w] = new_in;
          changed = 1;
        }
      }
    }
  }

  /* 3. Walk each block backward: any GC temp live across a safepoint gets needs_root = 1. */
  for (int b = 0; b < nb; b++) {
    const LirBlock *bb = &fn->blocks[b];
    memcpy(cur, lout + (size_t)b * (size_t)nw, (size_t)nw * sizeof(uint64_t));
    if (bb->term.kind == LIR_TERM_BRANCH) lir_mark_use(fn, cur, NULL, bb->term.cond);
    else if (bb->term.kind == LIR_TERM_RET) lir_mark_use(fn, cur, NULL, bb->term.ret_val);
    for (int i = bb->ninsts - 1; i >= 0; i--) {
      const LirInst *in = &bb->insts[i];
      /* A temp defined by `in` is not yet live before `in` completes. */
      if (in->dst >= 0 && in->dst < nv) bs_clr(cur, in->dst);
      if (lir_inst_may_gc(fn, in)) {
        for (int w = 0; w < nw; w++) {
          uint64_t bits = cur[w];
          while (bits) {
            int bit = __builtin_ctzll(bits);
            int vid = (w << 6) + bit;
            if (vid < nv) fn->vals[vid].needs_root = 1;
            bits &= bits - 1;
          }
        }
        /* LIR_ARRAY_NEW / LIR_HASH_NEW allocate dst and then execute a loop of
           push/set calls that can trigger GC before dst is read by any later
           instruction; keep dst rooted whenever it is populated in-place. */
        if ((in->op == LIR_ARRAY_NEW || in->op == LIR_HASH_NEW) && in->nargs > 0 &&
            in->dst >= 0 && in->dst < nv && fn->vals[in->dst].gc_kind != LIR_GC_NONE)
          fn->vals[in->dst].needs_root = 1;
        /* Operands passed into a safepoint that may allocate before reading all
           operands (e.g., HASH_SET / ARRAY_NEW / CALL_DIRECT / UNBOX) must also
           stay rooted when another operand or allocation inside the instruction
           can trigger GC. */
        if (in->op == LIR_CALL_DIRECT || in->op == LIR_OBJ_NEW ||
            in->op == LIR_ARRAY_NEW || in->op == LIR_HASH_NEW ||
            in->op == LIR_ARRAY_GET || in->op == LIR_ARRAY_FIRST ||
            in->op == LIR_ARRAY_LAST || in->op == LIR_HASH_GET ||
            in->op == LIR_HASH_SET || in->op == LIR_ARRAY_SET ||
            in->op == LIR_ARRAY_PUSH || in->op == LIR_STORE_IVAR ||
            in->op == LIR_BOX || in->op == LIR_UNBOX ||
            (in->op == LIR_BINOP && in->imm_i == LBIN_STR_ADD)) {
          if (in->a >= 0 && fn->vals[in->a].gc_kind != LIR_GC_NONE) fn->vals[in->a].needs_root = 1;
          if (in->b >= 0 && fn->vals[in->b].gc_kind != LIR_GC_NONE) fn->vals[in->b].needs_root = 1;
          if (in->c_op >= 0 && fn->vals[in->c_op].gc_kind != LIR_GC_NONE) fn->vals[in->c_op].needs_root = 1;
          for (int k = 0; k < in->nargs; k++) {
            int ak = in->args[k];
            if (ak >= 0 && ak < nv && fn->vals[ak].gc_kind != LIR_GC_NONE) fn->vals[ak].needs_root = 1;
          }
        }
      }
      lir_inst_uses(fn, in, cur, NULL);
    }
  }

  /* Aliased temps are already rooted via `self` / `lv_<name>` in emit_method. */
  for (int i = 0; i < nv; i++)
    if (fn->vals[i].alias_name) fn->vals[i].needs_root = 0;

  free(use_b); free(def_b); free(lin); free(lout); free(cur);
}

/* ---- Human-readable --dump-lir printer ---- */

static const char *lir_binop_name(LirBinOp op) {
  switch (op) {
    case LBIN_ADD: return "+"; case LBIN_SUB: return "-"; case LBIN_MUL: return "*";
    case LBIN_DIV: return "/"; case LBIN_MOD: return "%";
    case LBIN_EQ: return "=="; case LBIN_NE: return "!=";
    case LBIN_LT: return "<";  case LBIN_LE: return "<=";
    case LBIN_GT: return ">";  case LBIN_GE: return ">=";
    case LBIN_BAND: return "&"; case LBIN_BOR: return "|"; case LBIN_BXOR: return "^";
    case LBIN_SHL: return "<<"; case LBIN_SHR: return ">>";
    case LBIN_STR_ADD: return "str.+";
  }
  return "?";
}

static const char *lir_unop_name(LirUnOp op) {
  switch (op) {
    case LUN_NEG: return "-"; case LUN_NOT: return "!"; case LUN_BNOT: return "~";
  }
  return "?";
}

static void lir_dump_ty_name(const Compiler *c, TyKind ty, Buf *b) {
  if (ty_is_object(ty)) {
    int cid = ty_object_class(ty);
    if (cid >= 0 && cid < c->nclasses && c->classes[cid].name) {
      buf_printf(b, "obj:%s", c->classes[cid].name);
      return;
    }
    buf_puts(b, "obj");
    return;
  }
  buf_puts(b, ty_name(ty));
}

static void lir_dump_val_ty(const Compiler *c, const LirVal *v, Buf *b) {
  if (v->rk == RK_OPT) buf_puts(b, "opt ");
  lir_dump_ty_name(c, v->ty, b);
  if (v->ty == TY_STRING && v->handle) buf_puts(b, "*");
  if (v->needs_root) buf_puts(b, " [root]");
}

void lir_dump_func(const Compiler *c, const LirFunc *fn, Buf *b) {
  const Scope *s = fn->scope;
  buf_printf(b, "func %s(", mc_method((Compiler *)c, s));
  for (int i = 0; i < s->nparams; i++)
    buf_printf(b, "%s%s", i ? ", " : "", s->pnames[i] ? s->pnames[i] : "_");
  buf_puts(b, ") -> ");
  if (fn->is_void) buf_puts(b, "void\n");
  else { lir_dump_ty_name(c, fn->ret_ty, b); buf_puts(b, "\n"); }
  buf_puts(b, "  temps:\n");
  for (int i = 0; i < fn->nvals; i++) {
    buf_printf(b, "    v%d: ", i);
    lir_dump_val_ty(c, &fn->vals[i], b);
    buf_puts(b, "\n");
  }
  for (int bi = 0; bi < fn->nblocks; bi++) {
    const LirBlock *bb = &fn->blocks[bi];
    buf_printf(b, "  bb%d:\n", bb->id);
    for (int ii = 0; ii < bb->ninsts; ii++) {
      const LirInst *in = &bb->insts[ii];
      buf_puts(b, "    ");
      if (in->dst >= 0) buf_printf(b, "v%d = ", in->dst);
      switch (in->op) {
        case LIR_NOP:           buf_puts(b, "nop"); break;
        case LIR_MOV:           buf_printf(b, "mov v%d", in->a); break;
        case LIR_CONST_INT:     buf_printf(b, "const_int %lld", in->imm_i); break;
        case LIR_CONST_FLOAT:   buf_printf(b, "const_float %.17g", in->imm_f); break;
        case LIR_CONST_BOOL:    buf_printf(b, "const_bool %s", in->imm_i ? "true" : "false"); break;
        case LIR_CONST_NIL:     buf_puts(b, "const_nil"); break;
        case LIR_CONST_STR:     buf_printf(b, "const_str%s \"%s\"", in->aux_flag ? "_frozen" : "", in->imm_s ? in->imm_s : ""); break;
        case LIR_CONST_SYM:     buf_printf(b, "const_sym :%s", in->imm_s ? in->imm_s : ""); break;
        case LIR_LOAD_SELF:     buf_puts(b, "load_self"); break;
        case LIR_LOAD_LOCAL:    buf_printf(b, "load_local %s", in->imm_s ? in->imm_s : "?"); break;
        case LIR_STORE_LOCAL:   buf_printf(b, "store_local %s, v%d", in->imm_s ? in->imm_s : "?", in->a); break;
        case LIR_LOAD_IVAR:     buf_printf(b, "load_ivar %s", in->imm_s ? in->imm_s : "?"); break;
        case LIR_STORE_IVAR:    buf_printf(b, "store_ivar %s, v%d", in->imm_s ? in->imm_s : "?", in->a); break;
        case LIR_BINOP:         buf_printf(b, "binop %s v%d, v%d", lir_binop_name((LirBinOp)in->imm_i), in->a, in->b); break;
        case LIR_UNOP:          buf_printf(b, "unop %s v%d", lir_unop_name((LirUnOp)in->imm_i), in->a); break;
        case LIR_BOX:           buf_printf(b, "box v%d", in->a); break;
        case LIR_UNBOX:         buf_printf(b, "unbox(%s) v%d", ty_name(in->aux_ty), in->a); break;
        case LIR_INT_TO_FLOAT:  buf_printf(b, "int_to_float v%d", in->a); break;
        case LIR_OPT_WRAP:      buf_printf(b, "opt_wrap v%d", in->a); break;
        case LIR_OPT_UNWRAP:    buf_printf(b, "opt_unwrap v%d", in->a); break;
        case LIR_OPT_IS_NIL:    buf_printf(b, "opt_is_nil v%d", in->a); break;
        case LIR_IS_NULL:       buf_printf(b, "is_null v%d", in->a); break;
        case LIR_TRUTHY:        buf_printf(b, "truthy v%d", in->a); break;
        case LIR_ARRAY_NEW:
          buf_printf(b, "array_new(%s) [", ty_name(in->aux_ty));
          for (int k = 0; k < in->nargs; k++) buf_printf(b, "%sv%d", k ? ", " : "", in->args[k]);
          buf_puts(b, "]");
          break;
        case LIR_ARRAY_GET:     buf_printf(b, "array_get%s v%d, v%d", in->aux_flag ? "_opt" : "", in->a, in->b); break;
        case LIR_ARRAY_SET:     buf_printf(b, "array_set v%d, v%d, v%d", in->a, in->b, in->c_op); break;
        case LIR_ARRAY_PUSH:    buf_printf(b, "array_push v%d, v%d", in->a, in->b); break;
        case LIR_ARRAY_LEN:     buf_printf(b, "array_len v%d", in->a); break;
        case LIR_ARRAY_FIRST:   buf_printf(b, "array_first%s v%d", in->aux_flag ? "_opt" : "", in->a); break;
        case LIR_ARRAY_LAST:    buf_printf(b, "array_last%s v%d", in->aux_flag ? "_opt" : "", in->a); break;
        case LIR_HASH_NEW:
          buf_printf(b, "hash_new(%s) {", ty_name(in->aux_ty));
          for (int k = 0; k + 1 < in->nargs; k += 2)
            buf_printf(b, "%sv%d => v%d", k ? ", " : "", in->args[k], in->args[k + 1]);
          buf_puts(b, "}");
          break;
        case LIR_HASH_GET:      buf_printf(b, "hash_get%s v%d, v%d", in->aux_flag ? "_opt" : "", in->a, in->b); break;
        case LIR_HASH_SET:      buf_printf(b, "hash_set v%d, v%d, v%d", in->a, in->b, in->c_op); break;
        case LIR_HASH_LEN:      buf_printf(b, "hash_len v%d", in->a); break;
        case LIR_STR_LEN:       buf_printf(b, "str_len v%d", in->a); break;
        case LIR_CALL_DIRECT:
          buf_printf(b, "call %s(", mc_method((Compiler *)c, &c->scopes[in->imm_i]));
          if (in->a >= 0) buf_printf(b, "v%d%s", in->a, in->nargs ? ", " : "");
          for (int k = 0; k < in->nargs; k++) buf_printf(b, "%sv%d", k ? ", " : "", in->args[k]);
          buf_puts(b, ")");
          break;
        case LIR_OBJ_NEW:
          buf_printf(b, "obj_new %s(", c->classes[in->imm_i].c_name);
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
      case LIR_TERM_JMP:      buf_printf(b, "jmp bb%d\n", bb->term.target); break;
      case LIR_TERM_BRANCH:   buf_printf(b, "br v%d ? bb%d : bb%d\n", bb->term.cond, bb->term.target, bb->term.else_target); break;
      case LIR_TERM_RET:      buf_printf(b, "ret v%d\n", bb->term.ret_val); break;
      case LIR_TERM_RET_VOID: buf_puts(b, "ret\n"); break;
    }
  }
}

char *lir_dump_program(Compiler *c) {
  Buf b; memset(&b, 0, sizeof b);
  for (int i = 1; i < c->nscopes; i++) {
    Scope *s = &c->scopes[i];
    if (!s->reachable || !s->name || s->def_node < 0) continue;
    LirFunc *fn = lir_lower_method(c, s);
    if (!fn) continue;
    lir_compute_gc_roots(fn);
    lir_dump_func(c, fn, &b);
    lir_func_free(fn);
  }
  return b.p ? b.p : sp_xstrdup("");
}
