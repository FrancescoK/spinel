/* lir.h -- Flat, typed CFG low-level IR (LIR) prototype.
   See docs/internals/lir-design.md.

   Every expression lowers strictly left-to-right into flat 3-address
   instructions inside explicit basic blocks. There is no g_pre hoisting,
   no GNU statement expressions, and no manual SP_GC_ROOT placement during
   lowering: lir_compute_gc_roots derives the exact set of GC-rooted virtual
   temps by backward dataflow liveness across safepoints. */
#ifndef SPINEL_LIR_H
#define SPINEL_LIR_H

#include "compiler.h"
#include "repr.h"

extern int g_opt_lir;   /* --lir: compile eligible methods via LIR */
extern int g_dump_lir;  /* --dump-lir: dump lowered LIR + [root] info and exit */

typedef enum {
  LIR_GC_NONE = 0,
  LIR_GC_PTR,     /* heap pointer (sp_String *, sp_*Array *, sp_*Hash *, sp_Obj *) */
  LIR_GC_RBVAL,   /* sp_RbVal */
  LIR_GC_STR,     /* const char * (raw byte string, if ever produced) */
  LIR_GC_SRANGE,  /* sp_StrRange */
  LIR_GC_VOBJ     /* value object holding String refs */
} LirGcKind;

typedef struct {
  int id;
  TyKind ty;
  unsigned char rk;        /* ReprKind */
  unsigned char handle;    /* 1: TY_STRING is held as sp_String * */
  unsigned char gc_kind;   /* LirGcKind */
  unsigned char needs_root;/* computed by lir_compute_gc_roots */
  unsigned char non_null;  /* 1: proved non-NULL pointer (fresh alloc / self) */
  unsigned char alias_local; /* 1: alias_name is a read-only local `lv_<name>` */
  const char *alias_name;  /* non-NULL: emit directly as `self` or `lv_<name>` */
} LirVal;

typedef enum {
  LIR_NOP = 0,
  LIR_MOV,
  /* constants */
  LIR_CONST_INT,
  LIR_CONST_FLOAT,
  LIR_CONST_BOOL,
  LIR_CONST_NIL,
  LIR_CONST_STR,    /* immutable or mutable sp_String * literal */
  LIR_CONST_SYM,
  /* slots */
  LIR_LOAD_SELF,
  LIR_LOAD_LOCAL,
  LIR_STORE_LOCAL,
  LIR_LOAD_IVAR,
  LIR_STORE_IVAR,
  /* scalar & string ops */
  LIR_BINOP,
  LIR_UNOP,
  /* explicit coercions & tests */
  LIR_BOX,
  LIR_UNBOX,
  LIR_INT_TO_FLOAT,
  LIR_OPT_WRAP,     /* sp_int -> sp_oint / sp_float -> sp_ofloat */
  LIR_OPT_UNWRAP,   /* sp_oint -> sp_int (raises on nil) / sp_ofloat -> sp_float */
  LIR_OPT_IS_NIL,   /* sp_oint/sp_ofloat -> sp_bool (.nil) */
  LIR_IS_NULL,      /* ptr == NULL -> sp_bool */
  LIR_TRUTHY,       /* any LirVal -> sp_bool */
  /* containers */
  LIR_ARRAY_NEW,    /* args[0..nargs-1] -> typed or poly Array */
  LIR_ARRAY_GET,    /* a[i] (opt for Int/Float, ptr for Str, RbVal for Poly) */
  LIR_ARRAY_SET,    /* a[i] = v */
  LIR_ARRAY_PUSH,   /* a.push(v) */
  LIR_ARRAY_LEN,    /* a.size / a.length */
  LIR_ARRAY_FIRST,  /* a.first */
  LIR_ARRAY_LAST,   /* a.last */
  LIR_HASH_NEW,     /* args[0..2*pairs-1] (k,v pairs) -> typed or poly Hash */
  LIR_HASH_GET,     /* h[k] (opt for Int/Float vals, ptr/RbVal otherwise) */
  LIR_HASH_SET,     /* h[k] = v (with frozen check) */
  LIR_HASH_LEN,     /* h.size / h.length */
  LIR_STR_LEN,      /* s.length / s.size */
  /* calls & loop polling */
  LIR_CALL_DIRECT,  /* direct user method call (cplan_user CP_DIRECT) */
  LIR_OBJ_NEW,      /* Cls.new(args...) */
  LIR_LOOP_POLL     /* safepoint / finalizer / signal poll at loop header/body */
} LirOp;

typedef enum {
  LBIN_ADD, LBIN_SUB, LBIN_MUL, LBIN_DIV, LBIN_MOD,
  LBIN_EQ, LBIN_NE, LBIN_LT, LBIN_LE, LBIN_GT, LBIN_GE,
  LBIN_BAND, LBIN_BOR, LBIN_BXOR, LBIN_SHL, LBIN_SHR,
  LBIN_STR_ADD
} LirBinOp;

typedef enum {
  LUN_NEG, LUN_NOT, LUN_BNOT
} LirUnOp;

typedef struct {
  LirOp op;
  int dst;           /* destination LirVal id, or -1 for void instructions */
  int a, b, c_op;    /* primary operand LirVal ids (-1 when unused) */
  int *args;         /* extra operand LirVal ids (for calls, array/hash new) */
  int nargs;
  int node;          /* source AST node id (for #line / diagnostics) */
  /* op-specific immediate payload */
  long long imm_i;   /* CONST_INT, CONST_BOOL, CONST_SYM, BINOP, UNOP, scope/class idx */
  double imm_f;      /* CONST_FLOAT */
  const char *imm_s; /* CONST_STR, LOCAL name, IVAR name, method name for sp_nil_recv */
  int aux_i;         /* op-specific auxiliary index (e.g. initialize scope idx for OBJ_NEW) */
  TyKind aux_ty;     /* container type, target type, or ivar class type */
  unsigned char aux_flag; /* e.g. frozen flag for CONST_STR, opt flag for GET/FIRST/LAST */
} LirInst;

typedef enum {
  LIR_TERM_NONE = 0,
  LIR_TERM_JMP,
  LIR_TERM_BRANCH,
  LIR_TERM_RET,
  LIR_TERM_RET_VOID
} LirTermKind;

typedef struct {
  LirTermKind kind;
  int cond;          /* LIR_TERM_BRANCH condition temp (TY_BOOL) */
  int target;        /* JMP target or BRANCH then_bb */
  int else_target;   /* BRANCH else_bb */
  int ret_val;       /* LIR_TERM_RET value temp */
  int node;          /* source AST node for #line */
} LirTerm;

typedef struct {
  int id;
  LirInst *insts;
  int ninsts, cap_insts;
  LirTerm term;
} LirBlock;

typedef struct {
  Scope *scope;
  TyKind ret_ty;
  unsigned char ret_handle;
  unsigned char is_void;
  LirVal *vals;
  int nvals, cap_vals;
  LirBlock *blocks;
  int nblocks, cap_blocks;
} LirFunc;

/* Core IR construction & analysis (src/lir.c) */
LirFunc *lir_func_new(Scope *s, TyKind ret_ty, int ret_handle, int is_void);
void lir_func_free(LirFunc *fn);
int lir_new_block(LirFunc *fn);
int lir_new_val(Compiler *c, LirFunc *fn, TyKind ty, ReprKind rk, int handle);
LirInst *lir_emit(LirFunc *fn, int bb, LirOp op, int dst, int node);
void lir_inst_set_args(LirInst *in, const int *args, int nargs);
int lir_inst_may_gc(const LirFunc *fn, const LirInst *in);
void lir_compute_gc_roots(LirFunc *fn);
char *lir_dump_program(Compiler *c);

/* AST -> LIR lowering (src/lir_lower.c) */
LirFunc *lir_lower_method(Compiler *c, Scope *s);

#ifdef SPINEL_CODEGEN_INTERNAL_H
void lir_dump_func(const Compiler *c, const LirFunc *fn, Buf *b);
/* LIR -> C emission (src/lir_emit.c) */
void lir_emit_c(Compiler *c, const LirFunc *fn, Buf *b);
#endif

#endif
