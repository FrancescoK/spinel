/* Standalone fault injection for the v5 contract checks. */
#include "lir.h"
#include <stdio.h>
#include <stdlib.h>

static Repr integer = {.as_ty=TY_INT,.ty=TY_INT,.kind=RK_SCALAR};
static Repr string = {.as_ty=TY_STRING,.ty=TY_STRING,.kind=RK_PTR,.handle=1};

static void check(const char *test, LirFunc *fn, int probe, int corrupt) {
  const char *why = lir_verify_structure(fn);
  if (!why) { lir_simplify_cfg(fn); why = lir_verify(fn); }
  int rooted = -1;
  if (!why) {
    LirFramePlan plan;
    lir_compute_gc_roots(fn);
    if (probe >= 0) rooted=fn->vals[probe].needs_root;
    lir_plan_frame(fn, &plan);
    if (corrupt) plan.inlined[probe] = 1;
    why = lir_verify_frame_plan(fn,&plan);
    lir_frame_plan_free(&plan);
  }
  printf("%s: %s",test,why ? why : "ACCEPTED");
  if (rooted >= 0) printf(", held.needs_root=%d",rooted);
  puts("");
  lir_func_free(fn);
}

static void region(int fault) {
  LirFunc *f=lir_func_new(NULL,(ScopeAbi){.ret=string},0);
  int entry=lir_new_block(f), body=lir_new_block(f), handler=lir_new_block(f);
  int v=lir_new_val(f,string);
  LirInst *s=lir_emit(f,entry,LIR_CONST_STR,v,-1);
  s->u.str.bytes="held"; s->u.str.len=4;
  f->blocks[entry].term.kind=LIR_TERM_TRY;
  lir_edge_set(&f->blocks[entry].term.edge,body,NULL,0);
  lir_edge_set(&f->blocks[entry].term.else_edge,handler,NULL,0);
  if (fault!=1) f->blocks[body].unwind_bb=handler;
  int i=lir_new_val(f,integer), j=lir_new_val(f,integer), q=lir_new_val(f,integer);
  lir_emit(f,body,LIR_CONST_INT,i,-1)->u.i=1;
  lir_emit(f,body,LIR_CONST_INT,j,-1)->u.i=0;
  LirInst *div=lir_emit(f,body,LIR_BINOP,q,-1);
  div->u.binop=LBIN_DIV; div->a=i; div->b=j;
  int ok=lir_new_val(f,string);
  LirInst *out=lir_emit(f,body,LIR_CONST_STR,ok,-1);
  out->u.str.bytes="ok"; out->u.str.len=2;
  if (fault!=2) lir_emit(f,body,LIR_EXC_POP,-1,-1);
  f->blocks[body].term.kind=LIR_TERM_RET;
  f->blocks[body].term.ret_val=ok;
  if (fault!=3) lir_emit(f,handler,LIR_EXC_LAND,-1,-1);
  f->blocks[handler].term.kind=LIR_TERM_RET;
  f->blocks[handler].term.ret_val=v;
  const char *cases[]={"protected (control)","unwind missing","pop missing","landing missing","force-inline collecting producer"};
  check(cases[fault],f,v,fault==4);
}

static void builder(int frozen) {
  LirFunc *f=lir_func_new(NULL,(ScopeAbi){.ret=string},0);
  int b=lir_new_block(f);
  int x=lir_new_val(f,string), y=lir_new_val(f,string);
  LirInst *dst=lir_emit(f,b,LIR_CONST_STR,x,-1);
  dst->u.str.bytes=""; dst->u.str.frozen=frozen;
  f->vals[x].non_null=1;
  LirInst *src=lir_emit(f,b,LIR_CONST_STR,y,-1);
  src->u.str.bytes="a"; src->u.str.len=1;
  LirInst *ap=lir_emit(f,b,LIR_STR_APPEND,-1,-1);
  ap->a=x; ap->b=y; ap->u.str_append_allow_nil=1;
  f->blocks[b].term.kind=LIR_TERM_RET;
  f->blocks[b].term.ret_val=x;
  check(frozen ? "frozen interpolation destination" : "builder (control)",f,-1,0);
}

int main(void) {
  int rc=lir_verify_self_test();
  printf("built-in failures: %d\n",rc);
  for(int fault=0;fault<=4;fault++) region(fault);
  builder(0); builder(1);
  return rc;
}
