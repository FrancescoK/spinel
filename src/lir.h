/* lir.h -- Flat, strict-SSA typed CFG low-level IR (LIR).
   See docs/internals/lir-design.md.

   Built directly on Layer 1's settled contracts (Repr, ScopeAbi, HolderRef,
   CallPlan, BuiltinOp) and #11391's single-face sp_String * representation:
   - Strict SSA on virtual values via block parameters (zero LIR_MOV/LIR_NOP).
   - Integer-indexed slots via HolderRef (locals, ivars, globals) with zero
     string comparisons inside LIR passes.
   - Zero second builtin table: LIR_CALL_OP carries Layer 1's `const BuiltinOp *`
     row directly, reading primitive ID, GC class, and operand-survival flags
     from the row.
   - Zero g_pre hoisting, zero GNU statement expressions, managed-only backward
     liveness for GC rooting, Cooper-Harvey-Kennedy dominators, and a strict
     verifier that aborts on invalid graphs under --lir. */
#ifndef SPINEL_LIR_H
#define SPINEL_LIR_H

#include "builtin_ops.h"
#include "compiler.h"
#include "holder.h"
#include "repr.h"

extern int g_opt_lir;          /* --lir: compile eligible methods via LIR */
extern int g_dump_lir;         /* --dump-lir: dump lowered LIR on actual emission path */
extern int g_lir_trace;        /* --lir-trace: report backend + refusal reason per method */
extern int g_check_lir_verify; /* --check-lir-verify: run negative verifier self-tests and exit */

typedef enum {
  LIR_GC_NONE = 0,
  LIR_GC_PTR,     /* heap pointer (sp_String *, sp_*Array *, sp_*Hash *, sp_Obj *) */
  LIR_GC_RBVAL,   /* sp_RbVal */
  LIR_GC_SRANGE,  /* sp_StrRange */
  LIR_GC_VOBJ     /* value object holding heap refs */
} LirGcKind;

typedef enum {
  LIR_ALIAS_NONE = 0,
  LIR_ALIAS_SELF,  /* emitted directly as `self` */
  LIR_ALIAS_LOCAL  /* emitted directly as `lv_<scope->locals[alias_slot].name>` */
} LirAliasKind;

typedef struct {
  int id;
  Repr repr;                  /* settled Layer 1 representation (ty/as_ty/kind/may_nil/...) */
  unsigned char gc_kind;      /* LirGcKind */
  unsigned char needs_root;   /* computed by lir_compute_gc_roots */
  unsigned char non_null;     /* 1: proved non-NULL pointer (fresh alloc / self) */
  unsigned char alias_kind;   /* LirAliasKind */
  int alias_slot;             /* LIR_ALIAS_LOCAL: index in fn->scope->locals */
} LirVal;

/* Integer-indexed storage slot resolved from HolderRef (no strings in IR). */
typedef struct {
  unsigned char kind;     /* HolderKind: HK_LOCAL, HK_IVAR, HK_GVAR, HK_CVAR, HK_CONST */
  unsigned char is_opt;   /* slot stores sp_oint/sp_ofloat (or ivar nil-bit) */
  int cid;                /* HK_IVAR / HK_CVAR: owning class index */
  int idx;                /* slot index in Scope.locals / ClassInfo.ivars / c->gvars / c->consts */
  TyKind ty;              /* slot storage TyKind */
} LirSlot;

typedef enum {
  /* constants */
  LIR_CONST_INT = 0,
  LIR_CONST_FLOAT,
  LIR_CONST_BOOL,
  LIR_CONST_NIL,
  LIR_CONST_STR,    /* frozen or fresh mutable sp_String * literal */
  LIR_CONST_SYM,
  /* self & unified slots (HolderRef-backed) */
  LIR_LOAD_SELF,
  LIR_LOAD_SLOT,
  LIR_STORE_SLOT,
  /* scalar & string primitives */
  LIR_BINOP,
  LIR_UNOP,
  /* explicit coercions & predicates */
  LIR_BOX,
  LIR_UNBOX,
  LIR_INT_TO_FLOAT,
  LIR_OPT_WRAP,     /* sp_int -> sp_oint / sp_float -> sp_ofloat */
  LIR_OPT_UNWRAP,   /* sp_oint -> sp_int / sp_ofloat -> sp_float (raises on nil) */
  LIR_IS_NIL,       /* unified nil test over Repr (RK_OPT, RK_PTR, RK_BOXED, TY_NIL, RK_SCALAR) */
  LIR_TRUTHY,       /* any LirVal -> sp_bool */
  /* containers (atomic alloc + element ops; no macro-instructions) */
  LIR_ARRAY_ALLOC,  /* allocate empty typed or poly Array (u.alloc.ty, u.alloc.cap) */
  LIR_ARRAY_GET,    /* a[b] (u.get.opt=1 -> RK_OPT for Int/Float) */
  LIR_ARRAY_SET,    /* a[b] = c_op */
  LIR_ARRAY_PUSH,   /* physical one-value append a << b (u.nil_msg selector, NULL for literal init) */
  LIR_HASH_ALLOC,   /* allocate empty typed or poly Hash (u.ty) */
  LIR_HASH_GET,     /* a[b] (u.opt=1 -> RK_OPT for Int/Float) */
  LIR_HASH_SET,     /* a[b] = c_op (u.skip_frozen for fresh literal init) */
  /* calls & safepoints */
  LIR_CALL_DIRECT,  /* direct user method call (cplan_user CP_DIRECT or cplan_nil_lookup) */
  LIR_CALL_OP,      /* Layer 1 BuiltinOp row (u.bop.row, zero second table) */
  LIR_OBJ_NEW,      /* Cls.new(args...) via CtorPlan.direct_new */
  LIR_LOOP_POLL     /* safepoint / finalizer / signal poll at loop header/body */
} LirOp;

typedef enum {
  LBIN_ADD, LBIN_SUB, LBIN_MUL, LBIN_DIV, LBIN_MOD,
  LBIN_EQ, LBIN_NE, LBIN_LT, LBIN_LE, LBIN_GT, LBIN_GE,
  LBIN_BAND, LBIN_BOR, LBIN_BXOR, LBIN_SHL, LBIN_SHR
} LirBinOp;

typedef enum {
  LUN_NEG, LUN_NOT, LUN_BNOT
} LirUnOp;

typedef struct {
  LirOp op;
  int dst;                /* destination LirVal id, or -1 for void instructions */
  int a, b, c_op;         /* primary operand LirVal ids (-1 when unused) */
  int *args;              /* variable-length operand LirVal ids (calls, obj_new) */
  int nargs;
  int node;               /* source AST node id (for #line / diagnostics) */
  union {
    long long i;          /* CONST_INT, CONST_BOOL */
    double f;             /* CONST_FLOAT */
    struct { const char *bytes; int len; unsigned char frozen; } str; /* CONST_STR */
    struct { long long id; const char *name; } sym;                   /* CONST_SYM */
    LirSlot slot;         /* LOAD_SLOT, STORE_SLOT */
    LirBinOp binop;       /* BINOP (always non-GC / non-allocating) */
    LirUnOp unop;         /* UNOP */
    TyKind ty;            /* UNBOX target, HASH_ALLOC container type */
    struct { TyKind ty; int cap; } alloc;                             /* ARRAY_ALLOC */
    struct { unsigned char opt; const char *nil_msg; } get;           /* ARRAY_GET, HASH_GET */
    unsigned char skip_frozen; /* HASH_SET (1 => fresh literal init) */
    const char *nil_msg;  /* OPT_UNWRAP method name (NULL => TypeError) */
    struct { int mi; const char *name; } call;                        /* CALL_DIRECT */
    struct {
      const BuiltinOp *row;  /* Layer 1 BuiltinOp row (prim, eff_flags, arg, name) */
      const char *nil_msg;   /* written selector for nil receiver diagnostics */
      unsigned char opt;     /* 1 => RK_OPT element result (arr.first/last) */
    } bop;                                                            /* CALL_OP */
    struct { int cid; int initm; } obj_new;                           /* OBJ_NEW */
  } u;
} LirInst;

/* CFG edge carrying SSA arguments for the target block's parameters. */
typedef struct {
  int target;
  int *args;
  int nargs;
} LirEdge;

typedef struct {
  long long key;
  LirEdge edge;
} LirSwitchCase;

typedef enum {
  LIR_TERM_NONE = 0,
  LIR_TERM_JMP,
  LIR_TERM_BRANCH,
  LIR_TERM_SWITCH,
  LIR_TERM_RET,
  LIR_TERM_RET_VOID,
  LIR_TERM_UNREACHABLE
} LirTermKind;

typedef struct {
  LirTermKind kind;
  int cond;               /* BRANCH condition (TY_BOOL) or SWITCH scrutinee (TY_INT/TY_SYMBOL) */
  LirEdge edge;           /* JMP target, BRANCH then edge, or SWITCH default edge */
  LirEdge else_edge;      /* BRANCH else edge */
  LirSwitchCase *cases;   /* SWITCH case arms */
  int ncases;
  int ret_val;            /* LIR_TERM_RET value id */
  int node;               /* source AST node for #line */
} LirTerm;

typedef struct {
  int id;
  int *params;            /* SSA LirVal ids defined on entry to this block */
  int nparams, cap_params;
  LirInst *insts;
  int ninsts, cap_insts;
  LirTerm term;
  int unwind_bb;          /* Reserved for Phase 2 invoke-style exception edges (-1 when none) */
} LirBlock;

typedef struct {
  Scope *scope;
  ScopeAbi abi;           /* settled Layer 1 method ABI (self, return Repr, void) */
  LirVal *vals;
  int nvals, cap_vals;
  LirBlock *blocks;
  int nblocks, cap_blocks;
} LirFunc;

/* Core IR construction, verification & analysis (src/lir.c) */
LirFunc *lir_func_new(Scope *s, ScopeAbi abi);
void lir_func_free(LirFunc *fn);
int lir_new_block(LirFunc *fn);
int lir_block_add_param(Compiler *c, LirFunc *fn, int bb_id, Repr repr);
int lir_new_val(Compiler *c, LirFunc *fn, Repr repr);
LirInst *lir_emit(LirFunc *fn, int bb_id, LirOp op, int dst, int node);
void lir_inst_set_args(LirInst *in, const int *args, int nargs);
void lir_edge_set(LirEdge *e, int target, const int *args, int nargs);
void lir_term_add_case(LirTerm *t, long long key, int target, const int *args, int nargs);
int lir_inst_may_gc(const LirFunc *fn, const LirInst *in);
void lir_simplify_cfg(LirFunc *fn);
/* Returns NULL when valid, or a static diagnostic string naming the first invariant violation. */
const char *lir_verify(const Compiler *c, const LirFunc *fn);
/* Negative counterexample self-tests for lir_verify(); returns 0 on pass, >0 on failure. */
int lir_verify_self_test(Compiler *c);
void lir_compute_gc_roots(LirFunc *fn);

/* AST -> LIR lowering (src/lir_lower.c).
   On unsupported method, returns NULL and sets *reason_out (if non-NULL).
   On invalid lowered graph, lir_verify() aborts compilation loudly under --lir. */
LirFunc *lir_lower_method(Compiler *c, Scope *s, const char **reason_out);

#ifdef SPINEL_CODEGEN_INTERNAL_H
void lir_dump_func(const Compiler *c, const LirFunc *fn, Buf *b);
/* LIR -> C emission (src/lir_emit.c) */
void lir_emit_c(Compiler *c, const LirFunc *fn, Buf *b);
#endif

#endif
