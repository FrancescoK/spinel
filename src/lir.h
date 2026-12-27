/* lir.h -- Flat, strict-SSA typed CFG low-level IR (LIR).
   See docs/internals/lir-design.md.

   Built directly on Layer 1's settled contracts (Repr, ScopeAbi, HolderRef,
   CallPlan, BuiltinOp) and #11391's single-face sp_String * representation:
   - Strict SSA on virtual values via block parameters (zero LIR_MOV/LIR_NOP).
   - Method-local frozen descriptors (slots, callees, ctors, local C names,
     poll flags, frozen string literal IDs): lir_verify_structure, lir_verify,
     lir_simplify_cfg, lir_compute_gc_roots, lir_plan_frame, and
     lir_verify_frame_plan operate solely on LirFunc with zero Compiler/Scope
     or AST access and link without compiler/codegen objects.
   - Zero second builtin table: LIR_CALL_OP carries Layer 1's `const BuiltinOp *`
     row directly, reading primitive ID, GC class, and operand-survival flags
     from the row.
   - Zero g_pre hoisting, zero GNU statement expressions, managed-only backward
     liveness for GC rooting, separated physical frame planning with verified
     intra-block home reuse, Cooper-Harvey-Kennedy dominators, and a strict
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
extern int g_check_lir_effects;/* --check-lir-effects: runtime sp_lir_nogc_enter/leave guards */
extern int g_check_lir_verify; /* --check-lir-verify: run verifier/frame/contract self-tests and exit */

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
  LIR_ALIAS_LOCAL  /* emitted directly as `fn->local_c_names[alias_slot]` */
} LirAliasKind;

enum {
  LIR_POLL_THREADS       = 1u << 0,
  LIR_POLL_FINALIZERS    = 1u << 1,
  LIR_POLL_SIGNALS       = 1u << 2,
  LIR_POLL_SIGNALS_EAGER = 1u << 3
};

enum {
  LIR_PROT_A    = 1u << 0,
  LIR_PROT_B    = 1u << 1,
  LIR_PROT_C    = 1u << 2,
  LIR_PROT_ARGS = 1u << 3
};

/* Unified per-instruction effect summary consumed by liveness, rooting,
   frame planning, and future exception edges. */
typedef struct {
  unsigned char may_gc;
  unsigned char may_raise;
  unsigned char protect_mask;  /* bitmask of LIR_PROT_* caller-protected operands */
  unsigned char mutates_array; /* 1 (default-conservative): may resize/mutate an Array */
} LirEffects;

typedef struct {
  int id;
  Repr repr;                  /* settled Layer 1 representation (ty/as_ty/kind/may_nil/...) */
  unsigned char gc_kind;      /* LirGcKind (verified against repr) */
  unsigned char needs_root;   /* computed by lir_compute_gc_roots */
  unsigned char non_null;     /* 1: proved non-NULL pointer (fresh alloc / self) */
  unsigned char alias_kind;   /* LirAliasKind */
  int alias_slot;             /* LIR_ALIAS_LOCAL: index in [0, fn->nlocals) */
} LirVal;

/* Frozen method-local slot descriptor snapshotted from HolderRef during lowering. */
typedef struct {
  unsigned char kind;       /* HolderKind: HK_LOCAL, HK_IVAR, HK_GVAR, HK_CONST */
  unsigned char is_opt;     /* slot stores sp_oint/sp_ofloat (or ivar nil-bit) */
  unsigned char is_cell;    /* HK_LOCAL: captured heap cell (*_cell_<name>), never aliased */
  unsigned char skip_wb;    /* HK_IVAR on stack-allocated value object (&self): no wb/frozen */
  int cid;                  /* HK_IVAR: owning class index (-1 otherwise) */
  int idx;                  /* local / ivar / gvar ordinal */
  int ivar_nilbit_idx;      /* HK_IVAR opt: index in self->iv__nilb[], or -1 */
  TyKind ty;                /* slot storage TyKind */
  Repr repr;                /* settled Layer 1 holder Repr */
  char *c_name;             /* C lvalue: lv_x / self->iv_x / gv_x / cst_X */
  char *frozen_guard;       /* HK_IVAR: pre-rendered frozen guard C stmt, or NULL */
  char *ivar_mark;          /* HK_IVAR: optional ivar-defined mark C stmt, or NULL */
  char *gvar_def_flag;      /* HK_GVAR: optional gvdef_<name> C identifier, or NULL */
  char *const_init_guard;   /* HK_CONST: optional sp_init_in_progress_<name> guard, or NULL */
  char *const_set_flag;     /* HK_CONST: optional cst_<name>__set C identifier for store, or NULL */
  const char *debug_name;   /* Ruby name for --dump-lir / NameError (borrowed) */
} LirSlotDesc;

/* Frozen method-local direct callee signature snapshotted during lowering. */
typedef struct {
  int mi;                   /* callee scope id (dedup key) */
  char *c_name;             /* C function symbol (mc_method) */
  ScopeAbi abi;             /* settled callee ABI */
  TyKind self_ty;           /* expected receiver TyKind when SA_SELF_PTR */
  int self_cls_id;          /* leading sp_Class id when abi.takes_self_cls, else -1 */
  unsigned char no_gc;      /* Layer 1 proved callee never allocates/collects on normal return */
  int nparams;
  Repr *param_reprs;        /* [nparams] expected parameter Reprs */
} LirCalleeDesc;

/* Frozen method-local direct constructor signature snapshotted during lowering. */
typedef struct {
  int cid;                  /* class id (dedup key) */
  int initm;                /* initialize scope id (-1 if none) */
  char *c_name;             /* C constructor symbol (sp_<Cls>_new) */
  TyKind obj_ty;            /* ty_object(cid) */
  int nparams;
  Repr *param_reprs;        /* [nparams] expected initialize parameter Reprs */
} LirCtorDesc;

/* Frozen method-local object field descriptor for plain attr_reader/attr_writer
   and Struct/Data member accesses (snapshotted during lowering). */
typedef struct {
  int recv_cid;               /* receiver class id (dedup key) */
  int ivar_idx;               /* ivar index on owner class (dedup key) */
  TyKind obj_ty;              /* ty_object(recv_cid) */
  Repr repr;                  /* field value Repr (RK_OPT if is_opt) */
  int ivar_nilbit_idx;        /* >= 0 if stored with iv__nilb[idx], else -1 */
  unsigned char is_opt;       /* 1 => RK_OPT with ivar_nilbit_idx */
  unsigned char check_frozen; /* 1 => emit frozen check on store */
  unsigned char has_dyn_cls;  /* 1 => frozen error reads a->cls_id */
  char *c_field;              /* C struct field name, e.g. "iv_left" */
  char *c_mark_field;         /* optional defined-mark field name, e.g. "_sp_set_left", or NULL */
  const char *ruby_cls_name;  /* borrowed class name for static frozen error */
} LirFieldDesc;

typedef enum {
  /* constants */
  LIR_CONST_INT = 0,
  LIR_CONST_FLOAT,
  LIR_CONST_BOOL,
  LIR_CONST_NIL,
  LIR_CONST_STR,    /* frozen (static fzl_name) or fresh mutable sp_String * literal */
  LIR_CONST_SYM,
  LIR_CONST_CLASS,
  /* self & unified slots (method-local LirSlotDesc-backed) */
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
  LIR_IS_A_CORE,    /* dst: TY_BOOL = boxed a.is_a?(u.core_cls) (pure tag/builtin-id check) */
  LIR_TO_S,         /* scalar/boxed/nil -> fresh TY_STRING handle (interpolation / display) */
  LIR_STR_APPEND,   /* append TY_STRING b onto mutable TY_STRING a (u.str_append_allow_nil) */
  /* containers (atomic alloc + element ops; no macro-instructions) */
  LIR_ARRAY_ALLOC,  /* allocate empty typed or poly Array (u.alloc.ty, u.alloc.cap) */
  LIR_ARRAY_FILL,   /* Array.new(a[, b]): a = len (TY_INT), b = fill val or -1 (nil), u.ty */
  LIR_ARRAY_GET,    /* a[b] (u.get.opt=1 -> RK_OPT for Int/Float) */
  LIR_ARRAY_SET,    /* a[b] = c_op */
  LIR_ARRAY_PUSH,   /* physical one-value append a << b (u.nil_msg selector, NULL for literal init) */
  LIR_ARRAY_WIDEN,  /* fresh prim typed Array -> TY_POLY_ARRAY (preserves NULL) */
  LIR_HASH_ALLOC,   /* allocate empty typed or poly Hash (u.ty) */
  LIR_HASH_GET,     /* a[b] (u.get.opt=1 -> RK_OPT for Int/Float) */
  LIR_HASH_SET,     /* a[b] = c_op (u.skip_frozen requires fresh LIR_HASH_ALLOC receiver) */
  LIR_HASH_HAS_KEY, /* dst: TY_BOOL = sp_<Hn>Hash_has_key(a, b) (nil-checked with u.nil_msg) */
  /* calls & safepoints */
  LIR_CALL_DIRECT,  /* direct user method call via fn->callees[u.call.callee_id] */
  LIR_CALL_OP,      /* Layer 1 BuiltinOp row (u.bop.row, zero second table) */
  LIR_CALL_MATH,    /* dst: TY_FLOAT = Math.<op>(a[, b]) (u.math.op, u.math.may_raise) */
  LIR_PROC_CALL,    /* sp_proc_yield / sp_proc_call on TY_PROC a with native-Repr args[0..nargs-1] -> optional RK_BOXED dst */
  LIR_RT_CALL,      /* table-driven typed runtime helper call via lir_rt_op_spec(u.rt_op) */
  LIR_CLASS_OF,     /* dst: TY_CLASS = a.class (u.cls_of nil fallback) */
  LIR_POLY_SLICE2,  /* dst: RK_BOXED = boxed a[b, c_op] (u.i=0 int slice2, u.i=1 poly slice2) */
  LIR_POLY_CASE_INT,/* dst: TY_INT = sp_poly_case_int_key(a: RK_BOXED, u.poly_case) */
  LIR_RANGE_NEW,    /* dst: TY_RANGE = ((sp_Range){ a, b, u.i }) */
  LIR_OBJ_NEW,      /* Cls.new(args...) via fn->ctors[u.ctor_id] */
  LIR_CLASS_PRESENT_CHK, /* if (!sp_class_present_<u.cls.id>) raise NameError("uninitialized constant <u.cls.name>") */
  LIR_OBJ_CLS_ID,   /* dst: TY_INT = ((sp_<Cls>*)a)->cls_id (nil-checked with u.nil_msg if !a.non_null) */
  LIR_OBJ_CAST,     /* dst: TY_OBJ(target) = (sp_<Target>*)a (pure pointer cast, preserves non_null) */
  LIR_OBJ_FIELD_GET,/* dst = a->c_field / a.c_field via fn->fields[u.field.field_id] */
  LIR_OBJ_FIELD_SET,/* a->c_field = b via fn->fields[u.field.field_id] */
  LIR_PTR_EQ,       /* dst: TY_BOOL = ((void *)a == (void *)b) [u.i=0] or != [u.i=1] */
  LIR_LOOP_POLL,    /* safepoint / finalizer / signal poll (u.poll_flags) */
  /* exception & cleanup region primitives */
  LIR_EXC_POP,      /* pop active exception handler frame on normal/return exit */
  LIR_EXC_LAND,     /* catch entry: pop handler frame and restore GC/rescue watermarks */
  LIR_EXC_MATCH_STD,/* dst: TY_BOOL = rescue match (u.exc_cls: NULL=StandardError, "*"=Exception, else class name) */
  LIR_EXC_RESCUE_ENTER, /* materialize/push $! exception, backtrace & cause (optional RK_BOXED dst) */
  LIR_EXC_RESCUE_EXIT,  /* pop $! rescue stack entry */
  LIR_EXC_SAVE,     /* dst: RK_BOXED = caught Exception object (or nil for non-local unwind) */
  LIR_ENSURE_ENTER, /* pause unwind & publish inflight_cause/$! from a (RK_BOXED) using u.ensure_slot */
  LIR_ENSURE_EXIT   /* restore inflight_cause, rescue_sp, unwind state from u.ensure_slot */
} LirOp;

typedef enum {
  LBIN_ADD, LBIN_SUB, LBIN_MUL, LBIN_DIV, LBIN_MOD,
  LBIN_EQ, LBIN_NE, LBIN_LT, LBIN_LE, LBIN_GT, LBIN_GE,
  LBIN_BAND, LBIN_BOR, LBIN_BXOR, LBIN_SHL, LBIN_SHR
} LirBinOp;

typedef enum {
  LUN_NEG, LUN_NOT, LUN_BNOT
} LirUnOp;

/* Maximum positional arguments carried by LIR_PROC_CALL (matches SP_PROC_ARG_SLOTS). */
#define LIR_MAX_PROC_ARGS 64

typedef enum {
  LIR_CORE_INT = 0,
  LIR_CORE_FLOAT,
  LIR_CORE_NUMERIC,
  LIR_CORE_STRING,
  LIR_CORE_SYMBOL,
  LIR_CORE_ARRAY,
  LIR_CORE_HASH,
  LIR_CORE_TRUE,
  LIR_CORE_FALSE,
  LIR_CORE_NIL,
  LIR_CORE_OBJECT
} LirCoreCls;

typedef enum {
  LIR_RT_ARG_NONE = 0,
  LIR_RT_ARG_BOXED,       /* RK_BOXED */
  LIR_RT_ARG_INT,         /* RK_SCALAR TY_INT */
  LIR_RT_ARG_FLOAT,       /* RK_SCALAR TY_FLOAT */
  LIR_RT_ARG_SYM_NN,      /* RK_SCALAR TY_SYMBOL, non_null */
  LIR_RT_ARG_STR_CSTR,    /* RK_PTR TY_STRING handle=1 -> sp_String_cstr[_nil](arg) */
  LIR_RT_ARG_INT_ARRAY,   /* RK_PTR TY_INT_ARRAY */
  LIR_RT_ARG_POLY_ARRAY,  /* RK_PTR TY_POLY_ARRAY */
  LIR_RT_ARG_STR_ARRAY,   /* RK_PTR TY_STR_ARRAY */
  LIR_RT_ARG_OINT,        /* RK_OPT TY_INT */
  LIR_RT_ARG_BOOL         /* RK_SCALAR TY_BOOL */
} LirRtType;

typedef enum {
  LIR_RT_NONE = 0,
  LIR_RT_PUTCHAR,           /* void = putchar(int) */
  LIR_RT_PUTS_POLY,         /* void = sp_poly_puts(boxed) */
  LIR_RT_P_POLY,            /* void = sp_p_line(sp_poly_inspect(boxed)) */
  LIR_RT_P_POLY_FLUSH,      /* void = sp_p_line(sp_poly_inspect(boxed)); fflush(stdout) */
  LIR_RT_PRINT_POLY,        /* void = sp_poly_print(boxed) */
  LIR_RT_FIBER_YIELD,       /* boxed (or void) = sp_Fiber_yield(boxed) */
  LIR_RT_ARGV_STR,          /* StrArray = sp_get_ARGV() */
  LIR_RT_ARGV_POLY,         /* PolyArray = sp_get_ARGV_poly() */
  LIR_RT_MASSIGN_GET,       /* boxed = sp_poly_massign_get(boxed, int) */
  LIR_RT_INT_ARR_SPLICE,    /* void = sp_IntArray_splice_poly(IntArray, int, int, boxed) */
  LIR_RT_POLY_ARR_SPLICE,   /* void = sp_PolyArray_splice(PolyArray, int, int, boxed) */
  LIR_RT_POLY_IDX_INT,      /* int = sp_poly_index_int(boxed, int) */
  LIR_RT_POLY_IDX_OINT,     /* oint = sp_poly_index_oint(boxed, int) */
  LIR_RT_POLY_ARR_GET_AON,  /* boxed = sp_poly_arr_get_aon(boxed, int) */
  LIR_RT_POLY_ARR_GET_HASH, /* boxed = sp_poly_arr_get_hash(boxed, int) */
  LIR_RT_POLY_GET_SYM,      /* boxed = sp_poly_get_sym(boxed, sym_nn) */
  LIR_RT_POLY_IDX_POLY,     /* boxed = sp_poly_index_poly(boxed, boxed) */
  LIR_RT_POLY_ASET_INT,     /* boxed = sp_poly_arr_widen_and_set(boxed, int, boxed) */
  LIR_RT_POLY_ASET_POLY,    /* boxed = sp_poly_aset_back(boxed, boxed, boxed) */
  LIR_RT_POLY_SET_POLY,     /* boxed (or void) = sp_poly_set_poly(boxed, boxed, boxed) */
  LIR_RT_POLY_INTEGER,      /* int = sp_poly_Integer(boxed) */
  LIR_RT_POLY_FLOAT,        /* float = sp_poly_Float(boxed) */
  LIR_RT_STR_TO_I_STRICT,   /* int = sp_str_to_i_strict(sp_String_cstr[_nil](str)) */
  LIR_RT_STR_TO_F_STRICT,   /* float = sp_str_to_f_strict(sp_String_cstr[_nil](str)) */
  LIR_RT_FLO_DOMAIN_CK,     /* void = sp_poly_flo_domain_ck(float) */
  LIR_RT_FLOAT_FIT_I,       /* int = sp_float_fit_i(float) */
  LIR_RT_EXC_RESULT,        /* boxed = sp_poly_exc_result(boxed) (StopIteration#result) */
  LIR_RT_IS_CLASS_VAL,      /* bool = (boxed.tag == SP_TAG_CLASS) */
  LIR_RT_CLASS_VAL_ID,      /* int = class_val_id(boxed) (handles SP_CLASS_BY_NAME + sp_rtclass_site) */
  LIR_RT_BUILTIN_HASH_AREF1,/* boxed = sp_builtin_class_aref('H', 1, (sp_RbVal[]){boxed}) */
  LIR_RT_COUNT
} LirRtOp;

typedef struct {
  const char *dump_name;
  const char *c_fn;
  unsigned char nargs;
  unsigned char args[4];      /* LirRtType */
  unsigned char ret;          /* LirRtType */
  unsigned char allow_void;
  unsigned char may_gc;
  unsigned char may_raise;
  unsigned char protect_mask; /* LIR_PROT_A/B/C/ARGS */
  unsigned char tu_poly;
  unsigned char mutates_arr;
  unsigned char clobbers_h;
} LirRtOpSpec;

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
    struct { const char *bytes; int len; unsigned char frozen; const char *fzl_name; } str; /* CONST_STR */
    struct { long long id; const char *name; } sym;                   /* CONST_SYM */
    struct { int id; const char *name; } cls;                         /* CONST_CLASS */
    int slot_id;          /* LOAD_SLOT, STORE_SLOT: index into fn->slots[] */
    LirBinOp binop;       /* BINOP (always non-GC / non-allocating) */
    LirUnOp unop;         /* UNOP */
    TyKind ty;            /* HASH_ALLOC, ARRAY_FILL container type */
    struct { TyKind ty; unsigned char arg_int_chk; unsigned char slot_ck; const char *slot_name; } unbox; /* UNBOX (arg_int_chk=1 => sp_poly_arg_int_chk; slot_ck=1 => sp_slot_oint_ck/sp_slot_ofloat_ck) */
    struct { TyKind ty; int cap; } alloc;                             /* ARRAY_ALLOC */
    struct { unsigned char opt; const char *nil_msg; } get;           /* ARRAY_GET, HASH_GET */
    unsigned char skip_frozen; /* HASH_SET (1 => fresh LIR_HASH_ALLOC literal init) */
    unsigned char str_append_allow_nil; /* STR_APPEND (0 => String#<< TypeError, 1 => interp nil->"", 2 => interp first-enc nil->"") */
    const char *nil_msg;  /* ARRAY_PUSH / OBJ_CLS_ID selector name */
    struct { const char *nil_msg; unsigned char kind; } unwrap; /* OPT_UNWRAP: 0=recv/coerce, 1=int-ord ArgumentError, 2=flt-ord ArgumentError, 3=idx TypeError, 4=bitrecv, 5=arg_of, 6=strict opnd_in */
    struct { int callee_id; const char *name; } call;                 /* CALL_DIRECT */
    struct {
      const BuiltinOp *row;  /* Layer 1 BuiltinOp row (prim, eff_flags, arg, name) */
      const char *nil_msg;   /* written selector for nil receiver diagnostics */
      unsigned char opt;     /* 1 => RK_OPT element result (arr.first/last) */
      unsigned char lit;     /* 1 => plain Array literal compare order (arr.min/max) */
    } bop;                                                            /* CALL_OP */
    int ctor_id;          /* OBJ_NEW: index into fn->ctors[] */
    struct { int field_id; const char *nil_msg; } field; /* OBJ_FIELD_GET, OBJ_FIELD_SET */
    struct { BopMathOp op; unsigned char may_raise; } math; /* CALL_MATH */
    struct { const char *nil_msg; unsigned char is_yield; } proc_call; /* PROC_CALL */
    struct { int nil_cls_id; const char *nil_cls_name; } cls_of; /* CLASS_OF */
    LirRtOp rt_op; /* RT_CALL */
    struct { long long *keys; int nkeys; long long miss; } poly_case; /* POLY_CASE_INT */
    unsigned char poll_flags; /* LOOP_POLL: bitmask of LIR_POLL_* */
    int ensure_slot;      /* ENSURE_ENTER, ENSURE_EXIT: index in [0, fn->n_ensure_slots) */
    LirCoreCls core_cls;  /* IS_A_CORE: target core class */
    const char *exc_cls;  /* EXC_MATCH_STD: NULL=StandardError, else class name */
  } u;
  const char *raise_site; /* optional SP_RS(...) raise-site token (owned by fn->owned_strs) */
  unsigned char store_skip_frozen; /* STORE_SLOT: 1 => internal widening writeback (skip frozen_guard) */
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
  LIR_TERM_TRY,       /* edge = try_bb (setjmp==0), else_edge = catch_bb (setjmp!=0), 0 args */
  LIR_TERM_RET,
  LIR_TERM_RET_VOID,
  LIR_TERM_RAISE,     /* ret_val = TY_STRING message handle (exc_cls or RuntimeError), or -1 */
  LIR_TERM_RAISE_NOMETHOD, /* ret_val = RK_BOXED recv, exc_cls = selector name */
  LIR_TERM_RERAISE,   /* ret_val = saved RK_BOXED exception (-1 for immediate catch re-raise) */
  LIR_TERM_ABORT,     /* ret_val = TY_STRING message handle, or -1 */
  LIR_TERM_UNREACHABLE
} LirTermKind;

typedef struct {
  LirTermKind kind;
  int cond;               /* BRANCH condition (TY_BOOL) or SWITCH scrutinee (TY_INT/TY_SYMBOL) */
  LirEdge edge;           /* JMP target, BRANCH then edge, or SWITCH default edge */
  LirEdge else_edge;      /* BRANCH else edge */
  LirSwitchCase *cases;   /* SWITCH case arms */
  int ncases;
  int ret_val;            /* LIR_TERM_RET / RAISE / RAISE_NOMETHOD / RERAISE value id */
  int *args;              /* optional boxed args for LIR_TERM_RAISE_NOMETHOD */
  int nargs;
  const char *exc_cls;    /* LIR_TERM_RAISE class name (NULL => RuntimeError) or RAISE_NOMETHOD selector */
  const char *raise_site; /* optional SP_RS(...) raise-site token for LIR_TERM_RAISE (owned by fn->owned_strs) */
  unsigned char is_private; /* LIR_TERM_RAISE_NOMETHOD: 1 => private method NoMethodError */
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
  Scope *scope;           /* borrowed back-reference for lowering/dump only; unused by lir.c core */
  ScopeAbi abi;           /* settled Layer 1 method ABI (self, return Repr, void) */
  unsigned char has_prologue_roots; /* 1 if method prologue already roots self/params/locals */
  unsigned char is_toplevel; /* 1 for top-level _sp_main_body (RET_VOID jumps to exit label) */
  unsigned char promote_mode; /* 1 when --int-overflow=promote is active */
  int n_ensure_slots;     /* count of ensure-state C frame slots (_luwN/_licN/_lrspN) */
  int nlocals;            /* frozen local count for core passes */
  char **local_c_names;   /* [nlocals] frozen C local names (`lv_<renamed>`) */
  unsigned char *local_needs_root; /* [nlocals] exact CFG-live local root mask from lir_compute_gc_roots */
  LirSlotDesc *slots;
  int nslots, cap_slots;
  LirCalleeDesc *callees;
  int ncallees, cap_callees;
  LirCtorDesc *ctors;
  int nctors, cap_ctors;
  LirFieldDesc *fields;
  int nfields, cap_fields;
  LirVal *vals;
  int nvals, cap_vals;
  LirBlock *blocks;
  int nblocks, cap_blocks;
  char **owned_strs;
  int nowned_strs, cap_owned_strs;
} LirFunc;

/* Separated physical frame & expression-inlining plan (computed and verified
   independently of the C printer). */
typedef struct {
  int nvals;
  const LirInst **def_inst; /* [nvals] defining instruction, or NULL for params/dead */
  unsigned char *defined;   /* [nvals] 1 if value is defined in a live block */
  unsigned char *inlined;   /* [nvals] 1 if value is inlined as a C expression */
  int *home;                /* [nvals] physical C variable id (_lt<home[v]>) */
  int *def_bb;              /* [nvals] defining block id (-1 if dead) */
  int *def_ii;              /* [nvals] defining inst index (-1 for block param / dead) */
  int *end_ii;              /* [nvals] exclusive last-use index for intra-block values */
  int n_logical_roots;      /* distinct non-aliased values with needs_root == 1 */
  int n_physical_roots;     /* distinct physical homes emitting SP_GC_ROOT* */
  /* Verified read-only loop array-cache & fused-read plan (computed and
     verified in lir.c; lir_emit.c prints directly without re-analyzing). */
  int nhc;
  int hc_slot[4];
  TyKind hc_ty[4];
  unsigned char *dead_hc_load; /* [nvals] 1 if LIR_LOAD_SLOT is subsumed by _hca/_hcd/_hcn */
  unsigned char *spec_add;     /* [nvals] 1 if LIR_BINOP(ADD, x, small_k) is fused into cached get */
  const LirInst **fused_uw;    /* [nvals] adjacent LIR_OPT_UNWRAP fused into cached opt get */
} LirFramePlan;

/* Compiler-free core IR construction, verification, rooting & frame planning (src/lir.c) */
LirFunc *lir_func_new(Scope *s, ScopeAbi abi, int nlocals);
void lir_func_free(LirFunc *fn);
void lir_set_local_cname(LirFunc *fn, int idx, const char *c_name);
int lir_add_slot(LirFunc *fn, const LirSlotDesc *desc);
int lir_add_callee(LirFunc *fn, const LirCalleeDesc *desc);
int lir_add_ctor(LirFunc *fn, const LirCtorDesc *desc);
int lir_add_field(LirFunc *fn, const LirFieldDesc *desc);
const char *lir_intern_owned_str(LirFunc *fn, const char *s, size_t len);
int lir_new_block(LirFunc *fn);
int lir_block_add_param(LirFunc *fn, int bb_id, Repr repr);
int lir_new_val(LirFunc *fn, Repr repr);
LirInst *lir_emit(LirFunc *fn, int bb_id, LirOp op, int dst, int node);
void lir_inst_set_args(LirInst *in, const int *args, int nargs);
void lir_term_set_args(LirTerm *t, const int *args, int nargs);
void lir_edge_set(LirEdge *e, int target, const int *args, int nargs);
void lir_term_add_case(LirTerm *t, long long key, int target, const int *args, int nargs);
LirGcKind lir_gc_kind_for(Repr r);
const LirRtOpSpec *lir_rt_op_spec(LirRtOp op);
LirEffects lir_inst_effects(const LirFunc *fn, const LirInst *in);
int lir_inst_may_gc(const LirFunc *fn, const LirInst *in);
void lir_simplify_cfg(LirFunc *fn);
/* Lightweight structural check (IDs, counts, edge targets/arity) safe before CFG simplification. */
const char *lir_verify_structure(const LirFunc *fn);
/* Full SSA, dominance, Repr, non_null, GC-kind, slot, callee, and ctor verifier. */
const char *lir_verify(const LirFunc *fn);
void lir_compute_gc_roots(LirFunc *fn);
/* Pure inlining & physical frame home planner + overlap verifier. */
int lir_inst_is_pure_const(const LirInst *in);
int lir_inst_is_pure_inline_op(const LirFunc *fn, const LirInst *in);
void lir_plan_frame(const LirFunc *fn, LirFramePlan *plan);
const char *lir_verify_frame_plan(const LirFunc *fn, const LirFramePlan *plan);
void lir_frame_plan_free(LirFramePlan *plan);
/* Compiler-free verifier & frame-planner self-tests; returns 0 on pass, >0 on failure. */
int lir_verify_self_test(void);

/* AST -> LIR lowering (src/lir_lower.c).
   On unsupported method, returns NULL and sets *reason_out (if non-NULL).
   On invalid lowered graph, lir_verify_structure()/lir_verify() aborts compilation loudly under --lir. */
LirFunc *lir_lower_method(Compiler *c, Scope *s, const char **reason_out);
LirFunc *lir_lower_toplevel(Compiler *c, Scope *s, int body_id, const char **reason_out);

#ifdef SPINEL_CODEGEN_INTERNAL_H
void lir_dump_func(const Compiler *c, const LirFunc *fn, Buf *b);
/* LIR -> C emission (src/lir_emit.c) */
void lir_emit_c(Compiler *c, const LirFunc *fn, Buf *b);
#endif

#endif
