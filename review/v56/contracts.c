/* Standalone fault injection for the v5.6 contract checks. */
#include "lir.h"
#include <stdio.h>
#include <stdlib.h>

static Repr integer = {.as_ty=TY_INT,.ty=TY_INT,.kind=RK_SCALAR};
static Repr string = {.as_ty=TY_STRING,.ty=TY_STRING,.kind=RK_PTR,.handle=1};

static void check(const char *test, LirFunc *fn, int probe) {
  const char *why = lir_verify_structure(fn);
  if (!why) { lir_simplify_cfg(fn); why = lir_verify(fn); }
  int rooted = -1;
  if (!why) {
    LirFramePlan plan;
    lir_compute_gc_roots(fn);
    if (probe >= 0) rooted=fn->vals[probe].needs_root;
    lir_plan_frame(fn, &plan);
    why = lir_verify_frame_plan(fn,&plan);
    lir_frame_plan_free(&plan);
  }
  printf("%s: %s",test,why ? why : "ACCEPTED");
  if (rooted >= 0) printf(", held.needs_root=%d",rooted);
  puts("");
  lir_func_free(fn);
}

static void region(BopMathOp op) {
  LirFunc *f=lir_func_new(NULL,(ScopeAbi){.ret=string},0);
  int entry=lir_new_block(f), body=lir_new_block(f), handler=lir_new_block(f);
  int v=lir_new_val(f,string);
  LirInst *s=lir_emit(f,entry,LIR_CONST_STR,v,-1);
  s->u.str.bytes="held"; s->u.str.len=4;
  f->blocks[entry].term.kind=LIR_TERM_TRY;
  lir_edge_set(&f->blocks[entry].term.edge,body,NULL,0);
  lir_edge_set(&f->blocks[entry].term.else_edge,handler,NULL,0);
  f->blocks[body].unwind_bb=handler;
  Repr real = {.as_ty=TY_FLOAT,.ty=TY_FLOAT,.kind=RK_SCALAR};
  int x=lir_new_val(f,real), answer=lir_new_val(f,real);
  lir_emit(f,body,LIR_CONST_FLOAT,x,-1)->u.f=-1.0;
  LirInst *call=lir_emit(f,body,LIR_CALL_MATH,answer,-1);
  call->a=x;
  call->u.math.op=op; /* Leave any duplicate effect flag at its zero default. */
  int ok=lir_new_val(f,string);
  LirInst *out=lir_emit(f,body,LIR_CONST_STR,ok,-1);
  out->u.str.bytes="ok"; out->u.str.len=2; out->u.str.frozen=1;
  lir_emit(f,body,LIR_EXC_POP,-1,-1);
  f->blocks[body].term.kind=LIR_TERM_RET;
  f->blocks[body].term.ret_val=ok;
  lir_emit(f,handler,LIR_EXC_LAND,-1,-1);
  f->blocks[handler].term.kind=LIR_TERM_RET;
  f->blocks[handler].term.ret_val=v;
  check(op==BMATH_SQRT ? "sqrt(-1)" : "sin(-1) control",f,v);
}

static void field(int fault) {
  ScopeAbi abi={.ret=integer,.takes_self=1,.self_kind=SA_SELF_PTR};
  LirFunc *fn=lir_func_new(NULL,abi,0);
  int b=lir_new_block(fn);
  Repr obj={.as_ty=ty_object(0),.ty=ty_object(0),.kind=RK_PTR,.handle=1};
  int self=lir_new_val(fn,obj);
  lir_emit(fn,b,LIR_LOAD_SELF,self,-1);
  if (fault==1) {
    obj.as_ty=obj.ty=ty_object(1);
    int cast=lir_new_val(fn,obj);
    lir_emit(fn,b,LIR_OBJ_CAST,cast,-1)->a=self;
    self=cast;
  }
  LirFieldDesc fd={.recv_cid=fault==1,.ivar_idx=0,.obj_ty=obj.as_ty,
                   .repr=integer,.is_opt=fault==2,.ivar_nilbit_idx=fault==2 ? 0 : -1,
                   .c_field="iv_x"};
  int out=lir_new_val(fn,integer);
  LirInst *get=lir_emit(fn,b,LIR_OBJ_FIELD_GET,out,-1);
  get->a=self;
  get->u.field.field_id=lir_add_field(fn,&fd);
  get->u.field.nil_msg="x";
  fn->blocks[b].term.kind=LIR_TERM_RET;
  fn->blocks[b].term.ret_val=out;
  const char *labels[]={"scalar field control","cast without hierarchy or guard","optional field with scalar Repr"};
  check(labels[fault],fn,-1);
}

int main(void) {
  region(BMATH_SIN);
  region(BMATH_SQRT);
  for (int fault=0;fault<=2;fault++) field(fault);
  return lir_verify_self_test();
}
