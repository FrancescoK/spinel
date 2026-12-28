/* lir.h -- a method as typed steps in basic blocks, between the plans and
   the C text.

   Each step does one thing and has at most one value, which is defined once
   and keeps one type. A block ends in one terminator, whose edges pass
   values to the parameters of the block they lead to. The method's locals
   stay storage of their own, which steps load and store, so the value a
   local had is told apart from the local.

   The layer decides order, storage and garbage collection roots. It makes no
   decision about Ruby: which method a call runs, what an operator means for
   its operands and where a loop polls are answered before a step is built.

   A method goes through it in this order (each function says more):

     lir_func_new, the builders     src/lir.c
     lir_verify_structure
     lir_simplify
     lir_verify
     lir_set_text, where text is due
     lir_plan, lir_check_plan
     lir_print                      src/lir_emit.c */
#ifndef SPINEL_LIR_H
#define SPINEL_LIR_H

#include "codegen_internal.h"
#include "repr.h"

/* ---- types ----
   A type is an index into LirFunc.types. The three scalars are always there;
   lir_type adds a type for each kind of managed pointer the method holds. */
enum {
  LIR_INT, LIR_FLOAT, LIR_BOOL,
  LIR_FIRST_POINTER,     /* this and every later one is a managed pointer */
  LIR_VOID = -1,         /* what a function without a value returns */
  LIR_NO_TYPE = -2       /* lir_type's answer for a representation not held here */
};
typedef struct {
  TyKind ty;
  const char *c_name;    /* as a declaration writes it */
} LirType;

/* ---- steps ---- */
typedef enum {
  LIR_CONST_INT, LIR_CONST_FLOAT, LIR_CONST_BOOL,
  LIR_CONST_NIL,         /* the nil of a pointer type */
  LIR_CONST_STR,         /* a frozen String literal: static storage, never allocated */
  LIR_LOAD, LIR_STORE,   /* a local */
  LIR_BINOP, LIR_UNOP,
  LIR_INT_TO_FLOAT,
  LIR_IS_NIL,            /* of a pointer */
  LIR_CALL,              /* a function of the program */
  LIR_POLL,              /* a safe point: a delivered signal is taken here */
  LIR_NOPS
} LirOp;
typedef enum {
  LIR_ADD, LIR_SUB, LIR_MUL, LIR_DIV, LIR_MOD,
  LIR_EQ, LIR_NE, LIR_LT, LIR_LE, LIR_GT, LIR_GE,
  LIR_NBINOPS
} LirBinop;
typedef enum { LIR_NEG, LIR_NOT } LirUnop;

/* Where a step may be printed. */
typedef enum {
  LIR_STAYS,             /* where it stands: it has an effect or may raise */
  LIR_PURE,              /* or inside its one reader: it reads its operands alone */
  LIR_READS_LOCAL,       /* or inside its one reader, up to the local's next store */
  LIR_COPIES             /* in each of its readers: a constant */
} LirPlacing;
/* Whether a step may run a collection. */
typedef enum { LIR_NEVER, LIR_ALWAYS, LIR_AS_CALLEE } LirCollects;

/* What the verifier, the planner, its checker and the printer have to agree
   on about a kind of step. */
typedef struct {
  const char *name;
  signed char noperands;     /* -1: one for each parameter of the callee */
  unsigned char has_value;   /* (a call's, where its function returns one) */
  unsigned char placing;     /* LirPlacing; lir_placing is the question to ask of a step */
  unsigned char collects;    /* LirCollects; lir_collects likewise */
} LirOpInfo;
const LirOpInfo *lir_op_info(LirOp op);

typedef struct {
  const char *name;
  const char *c_op;
  const char *int_fn;        /* the runtime function an Integer pair goes through, or NULL */
  const char *float_fn;      /* a Float pair's */
  unsigned char compares;    /* the value is true or false */
} LirBinopInfo;
const LirBinopInfo *lir_binop_info(LirBinop op);

typedef struct {
  LirOp op;
  int value;                 /* the value the step defines, or -1 */
  int first, noperands;      /* its operands, in LirFunc.operands (lir_operands) */
  int node;                  /* the source node its line is taken from, or -1 */
  union {
    long long i;             /* LIR_CONST_INT, LIR_CONST_BOOL */
    double f;                /* LIR_CONST_FLOAT */
    struct { const char *bytes; int len; } str;   /* LIR_CONST_STR: the node table's text */
    int local;               /* LIR_LOAD, LIR_STORE */
    LirBinop binop;
    LirUnop unop;
    int callee;              /* LIR_CALL */
  } u;
  const char *text;          /* C text only the compiler can write (lir_set_text), or NULL */
} LirStep;

/* ---- blocks ---- */
typedef struct {
  int target;
  int first, nargs;          /* in LirFunc.operands */
} LirEdge;
typedef enum {
  LIR_OPEN,                  /* no terminator yet: no finished block has it */
  LIR_JUMP, LIR_BRANCH, LIR_RETURN, LIR_RETURN_VOID
} LirTermKind;
typedef struct {
  LirTermKind kind;
  int value;                 /* LIR_BRANCH's condition, LIR_RETURN's value; else -1 */
  LirEdge edge;              /* LIR_JUMP's edge, LIR_BRANCH's where the condition holds */
  LirEdge other;             /* LIR_BRANCH's where it does not */
  int node;
} LirTerm;
typedef struct {
  int first_param, nparams;  /* its parameters are consecutive values */
  LirStep *steps;
  int nsteps, cap_steps;
  LirTerm term;
} LirBlock;

/* ---- the method ---- */
typedef struct {
  int type;
  const char *c_name;
  unsigned char is_param;    /* the signature declares it */
} LirLocal;
typedef struct {
  const char *c_name;
  int ret;                   /* a type, or LIR_VOID */
  int first_param, nparams;  /* the parameters' types, in LirFunc.operands */
  unsigned char cannot_collect;
} LirCallee;
typedef struct {
  const char *name;          /* for the dump and for messages */
  int ret;                   /* a type, or LIR_VOID */
  LirType *types;     int ntypes, cap_types;
  LirLocal *locals;   int nlocals, cap_locals;
  LirCallee *callees; int ncallees, cap_callees;
  LirBlock *blocks;   int nblocks, cap_blocks;   /* the method starts in block 0 */
  int *value_types;   int nvalues, cap_values;
  int *operands;      int noperands, cap_operands;
  char **strings;     int nstrings, cap_strings; /* every name and text above */
  const char *misuse;        /* the first thing a builder was asked that it cannot do */
} LirFunc;

/* ---- building (src/lir.c) ----
   A builder given something it cannot use records it in LirFunc.misuse and
   goes on, so its caller needs no check of its own: lir_verify_structure
   reports it. Names and texts are copied. */
LirFunc *lir_func_new(const char *name);
void lir_func_free(LirFunc *fn);
void lir_set_ret_type(LirFunc *fn, int type);

/* The type that holds a value of representation r, c_name its C type:
   LIR_NO_TYPE for a representation the layer does not hold. */
int lir_type(LirFunc *fn, Repr r, const char *c_name);
int lir_local(LirFunc *fn, int type, const char *c_name, int is_param);
int lir_callee(LirFunc *fn, const char *c_name, int ret, const int *param_types, int nparams, int cannot_collect);
/* A new block, open, and its parameter i. */
int lir_block(LirFunc *fn, const int *param_types, int nparams);
int lir_block_param(const LirFunc *fn, int block, int i);

/* Each appends a step to a block and answers its value. */
int lir_const_int(LirFunc *fn, int block, long long i, int node);
int lir_const_float(LirFunc *fn, int block, double f, int node);
int lir_const_bool(LirFunc *fn, int block, int truth, int node);
int lir_const_nil(LirFunc *fn, int block, int type, int node);
int lir_const_str(LirFunc *fn, int block, int type, const char *bytes, int len, int node);
int lir_load(LirFunc *fn, int block, int local, int node);
void lir_store(LirFunc *fn, int block, int local, int value, int node);
int lir_binop(LirFunc *fn, int block, LirBinop op, int a, int b, int node);
int lir_unop(LirFunc *fn, int block, LirUnop op, int a, int node);
int lir_int_to_float(LirFunc *fn, int block, int a, int node);
int lir_is_nil(LirFunc *fn, int block, int a, int node);
int lir_call(LirFunc *fn, int block, int callee, const int *args, int nargs, int node);   /* -1 for a function without a value */
void lir_poll(LirFunc *fn, int block, const char *c_stmt, int node);

/* Each ends a block. */
void lir_jump(LirFunc *fn, int block, int target, const int *args, int nargs);
void lir_branch(LirFunc *fn, int block, int cond, int target, int other, int node);
void lir_return(LirFunc *fn, int block, int value, int node);
void lir_return_void(LirFunc *fn, int block, int node);

/* The C text of a step that only the compiler can write: a String literal's
   handle, which has to be there when the method is printed, or the raise
   site of an Integer division whose divisor may be zero. Writing either may
   change the compiler's tables, so it is asked for once the method is sure
   to be printed. A text for a step that takes none is not printed: lir_print
   says so. */
int lir_takes_text(const LirFunc *fn, const LirStep *step);
void lir_set_text(LirFunc *fn, LirStep *step, const char *text);

/* ---- reading ---- */
static inline int lir_is_pointer(int type) { return type >= LIR_FIRST_POINTER; }
/* (a list lies in fn->operands, which a builder may move: none takes one of these) */
static inline const int *lir_operands(const LirFunc *fn, const LirStep *step) { return fn->operands + step->first; }
static inline const int *lir_edge_args(const LirFunc *fn, const LirEdge *edge) { return fn->operands + edge->first; }
/* A terminator's edges, 0 to 2 of them. */
int lir_edges(const LirTerm *term, const LirEdge *edges[2]);
/* The runtime function a BINOP or UNOP is printed as a call of, or NULL
   where a C operator does the work. */
const char *lir_runtime_fn(const LirFunc *fn, const LirStep *step);
LirPlacing lir_placing(const LirFunc *fn, const LirStep *step);
int lir_collects(const LirFunc *fn, const LirStep *step);

/* ---- checking ----
   NULL, or what is wrong, in a few words. An answer means an error in the
   compiler, never in the program compiled. */
/* Whether every number in the method names something, every block is ended
   and every value has one definition: what every other function relies on. */
const char *lir_verify_structure(const LirFunc *fn);

/* lir_verify_structure's answer and, once every block is reached, whether each
   value is computed on every way to where it is read and every step, edge and
   return has the types it needs. */
const char *lir_verify(const LirFunc *fn);

/* ---- simplifying ----
   Of a method lir_verify_structure passed. Blocks that only lead on to
   another are skipped, a jump to a bare return becomes the return, blocks
   nothing reaches are dropped, and the rest are put in the order they are
   printed in: a branch's block for a true condition follows it, so a loop's
   body comes before what is after the loop where it is on that side. Block numbers change. */
void lir_simplify(LirFunc *fn);

/* ---- planning ---- */
typedef enum {
  LIR_UNREAD,                /* it has no reader and is not kept */
  LIR_INLINE,                /* computed inside its reader's expression */
  LIR_HELD                   /* kept in a C local */
} LirPlace;
/* How deep an expression may nest: past it a value is kept in a C local, as a
   C compiler may refuse a text with too many brackets open. */
enum { LIR_MAX_NESTING = 32 };
typedef struct {
  unsigned char *place;      /* by value: a LirPlace */
  int *home;                 /* by value: the C local a LIR_HELD one is kept in, else -1 */
  int *home_types;           /* by C local */
  int nhomes;
  int *frame;                /* what the root frame names: a local by its number, a C local past the locals' */
  int nframe;
  int frame_block;           /* the block that sets the frame up as it starts; every read the frame serves comes after */
} LirPlan;
/* Where the values of a method lir_verify passed are kept, and which locals
   and values the collector has to be told of. */
LirPlan *lir_plan(const LirFunc *fn);
void lir_plan_free(LirPlan *plan);
/* The type of holder h: a local of the method's, or past those a C local the plan adds. */
int lir_holder_type(const LirFunc *fn, const LirPlan *plan, int h);
/* Whether a method printed by the plan reads what its steps say, and no
   pointer a collection may have freed. */
const char *lir_check_plan(const LirFunc *fn, const LirPlan *plan);

/* ---- printing (src/lir_emit.c) ---- */
/* Write a C function's body, from ` {` to its closing brace, by a plan
   lir_check_plan passed. line, where given, is called ahead of each printed
   step and end that has a source node, to write the line it is from. Answers
   NULL, or what the method lacks; the text is of no use then. */
typedef void LirLineFn(void *context, int node, Buf *out);
const char *lir_print(const LirFunc *fn, const LirPlan *plan, LirLineFn *line, void *context, Buf *out);
/* The method for a reader, with where each value is kept if there is a plan. */
void lir_dump(const LirFunc *fn, const LirPlan *plan, Buf *out);

/* ---- a method of the program (src/lir_lower.c) ----
   Write method s's C function, signature and all, through steps, where they
   hold all of it. Answers 0, having written nothing, where they do not.
   in_root_context: the method takes the root stack from its caller if it has
   a frame. */
int lir_emit_method(Compiler *c, Scope *s, int in_root_context, Buf *out);

/* --check-lir: the checks above, against methods built to pass them and
   to fail them (src/lir_test.c). Answers how many went wrong. */
int lir_self_test(void);

#endif
