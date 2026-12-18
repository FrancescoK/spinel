# Design & Prototype: `#7100` Layer 2 — Strict-SSA Typed CFG LIR (v6.4)

This document specifies the **Layer 2** low-level intermediate representation (LIR) for Spinel (`#7100`), incorporating four rounds of independent architectural and empirical reviews (`filing/lir-review/REVIEW.md`, `REVIEW-2.md`, Round 3 reviews on `94db6a5c6b` / `8e52d71fc7`, `spinel-lir-contracts`, `spinel-lir-review-e86ddd5`, and `fork/lir-v5-review` on `v5.3`/`v5.4`/`v5.6`), alongside the opt-in prototype (`--lir`, `--dump-lir`, `--lir-trace`, `--check-lir-verify`, `--check-lir-effects`) in `src/lir.h`, `src/lir.c`, `src/lir_lower.c`, and `src/lir_emit.c`.

---

## 1. Context: Why Layer 2 Exists

Layer 1 (`#7100`) and `#11391` settled Spinel's representation, slot, and calling-convention contracts (`Repr`, `ScopeAbi`, `HolderRef`, `CallPlan`, `BuiltinOp`, `IterRow`). Prior Layer 1 prerequisites **merged on `master`**:
- `#15681` (`HK_GVAR` `RK_OPT` in `repr_of_holder`),
- `#15684` (`cg_infer_calls` / `cg_comp_ntype` reduced to `0 / 0`),
- `#15758` (shared `cplan_nil_lookup()` and `HolderRef.runtime_owned` / `gvar_name_runtime_owned`),
- `#15777` (`TY_SYMBOL` tracked in `nil_fact_tracked` and `Repr.may_nil`),
- `#15783` (holding reassigned String local receivers ahead of argument evaluation in `codegen_call_nil.c`),
- `#15817` (`CplanVisRefusal.protected_guard` populated by `cplan_call_vis()`),
- `#15822` (`Array#push` / `<<` / `append` Layer 1 consolidation: `cplan_array_push` + `repr_array_push` + `emit_array_push_call`, **−32 net lines** across all 12 compiler files, **−108 net lines** in `src/codegen*`),
- `#15830` (legacy Hash literal evaluation order for contiguous assoc runs with mutable String keys),
- `#16112` (shared float `Math.*` catalog in `builtin_ops.c`),
- `#16126` (bare `undef` on Kernel output/builtin methods).

Upstream Layer 1 PR still open from this track (zero LIR code): `#16120` (reopened `Range#each` Enumerable dispatch).

Yet direct AST-to-C emission still accumulates structural debt (`g_pre` hoisting, GNU statement expressions `({ ... })`, manual `SP_GC_ROOT*` sites, and functions exceeding 1,000 LOC) because nested C expression printing conflates evaluation order, storage identity, control-flow merges, and GC lifetimes.

Layer 2 inserts a flat, typed, strict-SSA CFG between Layer 1 and C emission so that:
1. **Evaluation order is structural:** linear 3-address instructions in explicit basic blocks — zero `g_pre` hoisting, zero GNU statement expressions `({ ... })`.
2. **Control-flow merges are strict SSA:** block parameters (`bbK(vN: repr)` / `jmp bbK(vM)`) — zero mutable merge temps and zero `LIR_MOV`.
3. **Storage identity is explicit:** mutable locals, ivars, and globals remain memory slots (`LIR_LOAD_SLOT` / `LIR_STORE_SLOT` via frozen `LirSlotDesc`) until legacy retirement, separating value identity (`s = a[0]; s + (s = a[1]; replace(a))` -> `"old!"`, `(copy = i).abs`) from slot mutation while sharing identical `lv_*`/`iv_*`/`gv_*` storage with legacy methods.
4. **Core passes are compiler-free:** `src/lir.c` operates solely on `LirFunc` and its frozen method-local descriptors (`LirSlotDesc`, `LirCalleeDesc`, `LirCtorDesc`, `LirFieldDesc`, `local_c_names`, `poll_flags`, pre-interned frozen string IDs), linking standalone with `src/types.c` alone (zero compiler, AST, analyzer, or codegen objects).
5. **GC rooting and frame planning are separate, verifiable passes:** managed-only backward CFG liveness + unified `lir_inst_effects()` computes logical roots; `lir_plan_frame()` assigns physical `_ltN` homes with intra-block materialized last-use intervals (verified for zero interval overlap and valid inline producers by `lir_verify_frame_plan()`), and `lir_emit_c()` shrink-wraps root registration on non-entry terminal blocks when the prologue has no depth-1 roots.
6. **Verification is two-stage and fatal:** `lir_verify_structure()` checks structural indices/arity before `lir_simplify_cfg()`; `lir_verify()` checks single-def SSA, Cooper–Harvey–Kennedy dominance, operand roles/arities/Reprs, `non_null` edge propagation, `gc_kind` vs `Repr`, `skip_frozen` and `LIR_STR_APPEND` mutable-buffer provenance, structured exception-region stacks (`unwind_bb` / `LIR_TERM_TRY` / `LIR_EXC_LAND` / `LIR_EXC_POP` / no raising op after `LIR_EXC_POP`), slot/field descriptors, and target ABIs, aborting fatally under `--lir` on any invalid graph.

---

## 2. Status Accounting (Resolved vs Partly Resolved vs Open)

| Area | Status in v6.4 | Honest Accounting |
|---|---|---|
| **Single builtin table, zero name chains, zero override class literals (R1 A1/A2/N1/N2, R3-1)** | **Resolved** | `lir_builtins[]`, `LirBuiltin`, `bop_find_simple_zero()`, `lir_any_override()`, `lir_recv_class_name()`, `lir_binop_overridden()`, all `cplan_builtin_overridden()` calls, and `was_at` are deleted. Implied calls (`===`, op-assign, `[]`/`[]=`, and `!=` -> `==`) query `cplan_implied_target()` + `builtin_method_owner()`; `nil?`/`!` run after `cplan_nil_lookup()`; `is_a?`/`kind_of?` route via `BOP_ANY_RECV` (`BP_IS_A`) + `cplan_is_a()`; bare calls check `cplan_kernel_undef_at()` / `cplan_undefined()` and `cplan_kernel_owned()` before top-level `UC_TOP` dispatch. In `src/lir_lower.c`: **`sp_streq` = 0, `cplan_builtin_overridden` calls = 0, class-name literals = 0, `was_at` = 0**. |
| **Shared Layer 1 contracts & legacy decision retirement (R1 N3, R2 §5, R3-2, R4)** | **Partly resolved** | Shared across legacy + LIR: `Array#push`/`<<`/`append` (`#15822`, `emit_array_push_call`), `BP_ZERO_TEMPLATE` (`bop_emit_zero_template()`), `BP_STR_PLUS` (handle-face `sp_str_plus_h`), `Math.*` (`#16112`, `bop_math_lookup`/`bop_math_c_fn` in `builtin_ops.c`), `cplan_range_each_reopened` (`#16120`), `cplan_kernel_undef_at` (`#16126`), `bop_has_name()`, `ScopeAbi.has_synth_self`, `param_strict()`, `emit_raise_site()`, `const_read_name()`/`const_value_recv()`, `emit_visible_cls_id()`, and `analyze.c`/`repr.c` nil-tracked parameter `may_nil` propagation (`nil_fact_tracked` + `lv->nil_passed`/`box_nullable`/`maybe_unset`). **Still open:** `BP_STR_*`, `BP_ARR_*`, `BP_HASH_*`, `BP_INT_BIT`, `BOP_POLY_BINOP`, `cplan_array_new`, `cplan_case_class_arm`, `cplan_poly_eq_plain`, `cplan_poly_binop_plain`, `cplan_poly_to_s_plain`, `cplan_const_path_plain_slot`, `cplan_is_a`, `cplan_poly_attr_dispatch`, `cplan_poly_index`, `cplan_kernel_io_plain`, `cplan_kernel_raise_plain`/`cls`, `cplan_iter`, `cplan_inst_switch`, `cplan_attr_access`, `cplan_obj_identity_eq`, `cplan_scope_no_gc`, `cplan_while_counted_chunk` still have legacy emitters consuming parallel logic until family-by-family retirement. |
| **Static + runtime GC-effect checking (R1 N4, R3 §2.2, R3-3)** | **Resolved** | Unified `lir_inst_effects()` drives `may_gc`, `may_raise`, and caller-protected operand masks across liveness and rooting, including whole-program least-fixpoint non-recursive `cplan_scope_no_gc()` (`LirCalleeDesc.no_gc`, proved non-collecting on normal return), exact CFG local-slot GC liveness (`lir_compute_local_slot_roots()`), immediate-`LIR_BOX` root elision (`TY_INT`/`TY_FLOAT`/`TY_BOOL`/`TY_SYMBOL`/`TY_NIL`), immortal const/ivar provenance (`cplan_const_is_immortal`/`cplan_ivar_is_immortal`, allowing safe literal-symbol `send`/`method` calls via `"value"`, scanning `AliasMethodNode`/`BlockArgumentNode`/`to_proc`/`public_instance_method`/`singleton_method`, and skipping dead non-`proc_form_live` scopes), and cold-path internal rooting on `sp_poly_arr_get_hash_cold`/`sp_poly_index_int`/`sp_IntArray_splice_poly_slow` (guarded by `!sp_arr_fwd_any` so forwarded `IntArray`s route through `sp_arr_res`). `bop_check_contracts()` validates all `BP_ZERO_TEMPLATE` placeholders and rejects `BOP_EFF_NO_GC` on `TY_STRING` rows missing `BOPF_RET_HANDLE`. Runtime `--check-lir-effects` brackets every non-collecting LIR instruction with `sp_lir_nogc_enter()`/`leave()` trapping inside `sp_gc_alloc_full()` and `sp_gc_collect()` (**0 traps across 16,277 default tests & 8,105 `rubyspec-gate` examples at v6.4, and 16,321 `--int-overflow=promote` tests at v6.3**). |
| **Strict two-stage verifier, exception regions & frame-plan verification (R2 §6, R3 §2.1, R4 §2)** | **Resolved** | `lir_verify_structure()` + `lir_verify()` + `lir_verify_frame_plan()` check SSA dominance, exact operand Reprs, `non_null` edge propagation, `gc_kind` vs `Repr`, `LIR_HASH_SET` `skip_frozen` provenance, `LIR_STR_APPEND` mutable empty buffer provenance, `LIR_TO_S` mode validation, `LIR_OPT_UNWRAP` kinds `0..6`, `BP_INT_BIT` & boxed `BOP_POLY_BINOP`, v6.3 ops (`LIR_FIBER_YIELD`, `LIR_CLASS_OF`, `LIR_POLY_INDEX`, `LIR_MASSIGN_GET`, `LIR_RANGE_NEW`, `LIR_ARRAY_SPLICE`, `LIR_TERM_ABORT`, `no_gc` `LIR_CALL_DIRECT`), full exception-region stack consistency (`entry.unwind_bb == -1`, `LIR_TERM_TRY` -> `LIR_EXC_LAND` parent matching, `LIR_EXC_POP` balance, no raising op or `RAISE`/`RAISE_NOMETHOD`/`RERAISE`/`ABORT` after `LIR_EXC_POP` in the same block, ordinary edges matching `active` and never entering landings), and `lir_verify_frame_plan()` rejects inlining block params, aliased values, rooted values, or non-pure producers. 27 self-test groups (`#1`–`#27`) pass standalone with 0 failures. |
| **Compiler-free IR core boundary (R2 §2, R3 §3)** | **Resolved** | Frozen `LirSlotDesc`, `LirCalleeDesc`, `LirCtorDesc`, `LirFieldDesc`, `local_c_names`, `poll_flags`, `raise_site` tokens (`owned_strs`), and post-verify interned `fzl_name` on `LirFunc`. `src/lir.c` has zero `Compiler *`/`Scope *`/`NodeTable *` access (`nm -u build/csrc/lir.o` has zero `comp_`/`nt_`/`cplan_`/`repr_`/`holder_`/`emit_`/`bop_` symbols) and links standalone with `src/types.c` alone. |
| **Physical frame planner, straight-line home reuse, single write barrier, shrink-wrapping & loop/GC optimizations (R1 D3, R3 §2.3, R3-4, R3-5)** | **Resolved for intra-block + loop hoisting** | `lir_plan_frame()` + `lir_verify_frame_plan()` compute exact intra-block materialized last-use intervals for disjoint rooted and non-rooted pools (`str8000` uses **2 pointer roots and 2 `_ltN` declarations** in both guarded and straight-line shapes). v6.3–v6.4 add: Layer 1 `non_null` propagation, whole-program `cplan_scope_no_gc()`, exact CFG local-slot GC liveness, immediate-`LIR_BOX` + immortal const/ivar root elision, RPO block ordering, direct short-circuit `lower_cond_branch`, 1024-iteration chunked signal polling, pure-SSA chunked counted `while` loops with `SP_CHUNK_FITS`-equivalent zero-duplication short-loop fast path and `BOP_ANY_RECV` (`!`/`nil?`) + `cplan_nil_lookup`/`method_missing`/blank-slate body safety, hoisted read-only `IntArray`/`FloatArray` caches (`_hca`/`_hcd`/`_hcn`, speculative `sp_int_c_add`, fused `LIR_ARRAY_GET(opt) + LIR_OPT_UNWRAP`, dead hoisted `LIR_LOAD_SLOT` elimination, and cold-branch nil checks), and fast-path inline `memmove` in `sp_IntArray_splice_poly()` (guarded by `!sp_arr_fwd_any`). Together these bring **all 7 benchmarks to parity or faster than legacy**: Optcarrot (at **89.2%** native LIR) to **`0.9571x`** (**−4.3%**), `bm_point_in_polygon` to **`0.9529x`** (**−4.7%**), `bm_ao_render` to **`0.8130x`** (**−18.7%**), `bm_gcbench` to **`0.9389x`** (**−6.1%**), and `bm_binary_trees 14` to **`0.9897x`**. **Still open:** cross-block home reuse and general dominator-tree shrink-wrapping. |
| **`--int-overflow=promote` lane (R3-4)** | **Resolved** | Full **`make -j8 test-corpus SPINEL_INT_OVERFLOW=promote SP_OV_FLAG="--int-overflow=promote --lir --check-lir-effects"` (16,321 tests)**: **16,320 / 16,320 non-master-flake tests PASS (0 LIR-only failures, 0 C warnings, 0 effect traps)**; the sole remaining diff (`fork_hook`) reproduces identically on unmodified legacy master. |
| **Exceptions (`D1`) & Inline Builtin Iterators (`D5`)** | **Initial slices landed; broader cases open** | Bare `StandardError` `begin/rescue` and `begin/ensure` (with `SP_NOINLINE` on LIR `begin` functions to prevent `setjmp`-inlining frame corruption in small-stack Fibers) + bare `Kernel#raise` + `Kernel#abort` (`LIR_TERM_ABORT`) lower natively with verified `unwind_bb` stacks and `sp_raise_site`; inline builtin iterators (`times`, `upto`, `downto`, `Integer#step`, `Range#each/map/select/reject/any?/all?/none?`, `Array#each/each_index/each_with_index`, `Array#map/select/reject/any?/all?/none?/sum`, `Array.new(n) { |i| ... }`) lower directly to CFG loops (zero iterator opcodes) with `redo`/`next`/`break` and `lower_stmts_from`. **Still open:** typed rescue class filters, `retry`, captured cells across blocks, non-local returns from blocks, and legacy sharing of `cplan_iter` / block-entry contracts. |
| **Optcarrot & language surface coverage (v5.5–v6.3)** | **89.2% Optcarrot (306/343)** | v6.3 adds: `Fiber.yield`/`Fiber#resume`, `Integer#step`, `Array#clear`/`rotate!`/`fill`/`*`/`join`/`concat`/`slice!(s,l)`/`[]=(s,l,v)` (`LIR_ARRAY_SPLICE`), `poly#[i]`/`#[i,l]` (`LIR_POLY_INDEX`), `MultiWriteNode` + `CallTargetNode` (with `cplan_subclass_overrides`, `to_ary`, and typed-ivar guards), multi-arg `return`, optional positional defaults reading `@ivar`, `Object#class` (`LIR_CLASS_OF` via `emit_visible_cls_id`) + `Class#to_s`, `TY_SYM_POLY_HASH`, `RangeNode` (`LIR_RANGE_NEW` with `nt_range_excl` + `RK_STRUCT` truthiness), `String#%`, `Kernel#abort`, `TY_METHOD`, and flagged constants (`const_read_name`/`const_value_recv`), on top of v5.5–v6.2 dispatch/attrs/iterators/narrowing/String/Math/exceptions. |
| **Repr preservation & `Repr.may_nil` (R1 A3/N6/N7, R3-6)** | **Mostly resolved** | `lir_val_may_be_nil()` consumes Layer 1 `Repr.may_nil` (strengthened in v6.3 by fixing `analyze.c` `nil_fact_tracked` parameter marking and `repr.c` `repr_of_slot` `nil_passed`/`box_nullable`/`maybe_unset` propagation); `non_null` only narrows. **Still open:** 17 conservative `may_nil = 1` writes in `src/lir_lower.c` to retire once Layer 1 `Repr.may_nil` covers those nodes directly. |
| **Full-suite, `rubyspec-gate`, promote, `scale-test` & Optcarrot cutover gates (`D6`)** | **Correctness, performance & scaling gates met; retirement open** | Default `test-corpus` (16,277 tests, v6.4), `--int-overflow=promote` `test-corpus` (16,321 tests, v6.3), **`rubyspec-gate` (all 22 suites, 8,105 expected-PASS examples, v6.4)**, and **`make scale-test` (v6.4)** all pass under `--lir --check-lir-effects` with **0 LIR-only failures, 0 warnings, 0 effect traps, and 0 `route_audit.rb` warnings**; all 7 benchmarks hit **0.8130x–1.0001x** instructions retired (Optcarrot **0.9571x**). Still required before changing defaults: family-by-family legacy emitter retirement and top-level/script/block context coverage. |

---

## 3. Pipeline & Compiler-Free Core Boundary

```text
Prism AST -> NodeTable -> Analyze (Layer 1: Repr, ScopeAbi, HolderRef, CallPlan, BuiltinOp)
                              │
                              ▼  (--lir / --dump-lir / --lir-trace on emit_method)
                        lir_lower_method()     [src/lir_lower.c]  (snapshots frozen descriptors)
                              │
                              ▼
                        lir_verify_structure() [src/lir.c]        (compiler-free — FATAL)
                              │
                              ▼
                        lir_simplify_cfg()     [src/lir.c]        (jump-thread, return-join fold)
                              │
                              ▼
                        lir_verify()           [src/lir.c]        (CHK idom, SSA, roles/proofs/handlers — FATAL)
                              │
                              ▼
                        lir_compute_gc_roots() [src/lir.c]        (compiler-free alias + sparse liveness)
                              │
                              ▼
                        lir_plan_frame()       [src/lir.c]        (inlining + interval home reuse)
                        lir_verify_frame_plan()[src/lir.c]        (inline + overlap check — FATAL)
                              │
                              ▼
                        lir_emit_c()           [src/lir_emit.c]   (shrink-wrap, shared formatters, parallel copies)
```

- `src/lir.c` includes no `codegen_internal.h` and links standalone with `src/types.c` alone (`cc -Wl,-dead_strip src/lir.c src/types.c ...`).
- Frozen string literal interning (`fzl_intern_raw`) runs once at the end of `lir_lower_method()` only after verification succeeds, so declined methods have zero side effects and `lir_emit_c()` is pure/deterministic.

---

## 4. IR Data Model (`src/lir.h`)

- **Strict-SSA Virtual Values (`LirVal`):** Every virtual value `v0, v1, ...` has at most one definition (block parameter or `in->dst`), with `gc_kind` verified against `lir_gc_kind_for(repr)` and `non_null` verified across all incoming CFG edges.
- **Frozen Method-Local Descriptors:** `LirSlotDesc` (`slot_id`), `LirCalleeDesc` (`callee_id`), `LirCtorDesc` (`ctor_id`), `LirFieldDesc` (`field_id`), `local_c_names`, `poll_flags`, and `fzl_name` insulate all core passes from `Compiler *` and `Scope *`.
- **Orthogonal 57-Opcode Instruction Set:**
  - Constants (6): `CONST_INT`, `CONST_FLOAT`, `CONST_BOOL`, `CONST_NIL`, `CONST_STR`, `CONST_SYM`
  - Self & Slots (3): `LOAD_SELF`, `LOAD_SLOT`, `STORE_SLOT`
  - Primitives (2): `BINOP` (`add..shr`, String `<`/`<=`/`>`/`>=`), `UNOP` (`neg`, `not`, `bnot`)
  - Coercions, Predicates & Strings (11): `BOX`, `UNBOX`, `INT_TO_FLOAT`, `OPT_WRAP`, `OPT_UNWRAP`, `IS_NIL`, `TRUTHY`, `IS_A_CORE`, `CLASS_OF`, `TO_S`, `STR_APPEND`
  - Containers & Ranges (13): `ARRAY_ALLOC`, `ARRAY_FILL`, `ARRAY_GET`, `ARRAY_SET`, `ARRAY_SPLICE`, `ARRAY_PUSH` (shared `emit_array_push_call`), `POLY_INDEX`, `MASSIGN_GET`, `RANGE_NEW`, `HASH_ALLOC`, `HASH_GET`, `HASH_SET` (`skip_frozen` verified against `LIR_HASH_ALLOC`), `HASH_HAS_KEY`
  - Calls, Objects, Concurrency, I/O & Safepoints (14): `CALL_DIRECT`, `CALL_OP` (`const BuiltinOp *row`), `CALL_MATH` (shared `bop_math_c_fn`), `FIBER_YIELD`, `OBJ_NEW`, `OBJ_CLS_ID`, `OBJ_CAST`, `OBJ_FIELD_GET`, `OBJ_FIELD_SET`, `PTR_EQ`, `LOOP_POLL` (`poll_flags`), `KERNEL_PUTS`, `KERNEL_P`, `KERNEL_PRINT`
  - Exceptions & Cleanup Regions (8 + `LIR_TERM_TRY` / `LIR_TERM_RAISE` / `LIR_TERM_RAISE_NOMETHOD` / `LIR_TERM_RERAISE` / `LIR_TERM_ABORT` + verified `bb->unwind_bb` stacks): `EXC_POP`, `EXC_LAND`, `EXC_MATCH_STD`, `EXC_RESCUE_ENTER`, `EXC_RESCUE_EXIT`, `EXC_SAVE`, `ENSURE_ENTER`, `ENSURE_EXIT`

---

## 5. Migration Strategy: Path A with Explicit Anti-Debt Rules

All review rounds converged on **Path A** (whole-method opt-in + Layer 1 consolidation) over Path B (`LIR_OPAQUE` subtree escape), because `LIR_OPAQUE` adds zero fully native bodies while keeping legacy emitters reachable.

To prevent Path A from accumulating two parallel semantics engines, every migration follows four binding rules:
1. **Shared Layer 1 owner:** Move Ruby semantic decisions into Layer 1 so both legacy and LIR consume the same contract (e.g., `#15817`, `#15822`, `bop_math_lookup`/`bop_math_c_fn`, `cplan_range_each_reopened`, `cplan_kernel_undef_at`), deleting superseded legacy decision code in the same PR.
2. **Monotonic LIR-only debt metric:** Report per milestone: `sp_streq`, `cplan_builtin_overridden` calls, class-name literals, `may_nil = 1` writes, `route_audit.rb` warnings, and `nm -u build/csrc/lir.o` boundary cleanliness. Current v6.4 baseline: **`0` `sp_streq`, `0` `cplan_builtin_overridden` calls, `0` class-name literals, `0` compiler symbols in `lir.o`, `0` `route_audit.rb` warnings, `17` `may_nil = 1` writes** (down from `21` in v5.9).
3. **Measured coverage per milestone:** Report `--lir-trace` selection counts over pinned manifests (`sample-300.txt` and `benchmark/bm_*.rb`), both `DEFAULT` and `--int-overflow=promote`.
4. **Honest retirement:** Delete duplicated Layer 1 decisions per family; retire legacy C-emission drivers only once all contexts (including scripts, blocks, wrappers) migrate and pass the acceptance gate.

---

## 6. Acceptance Gate (`#7100` Proposal / D6) & Measured v6.4 Numbers

Because Layer 2 changes generated C by design, cutover requires a **4-part acceptance gate**:
1. **Correctness & warnings:** 100% identical outputs vs Ruby 4.0.10 across `make test` and `test/ruby_spec` in plain, `SPINEL_GC_STRESS=1`, `SPINEL_GC_STRESS=2`, `SPINEL_GC_VERIFY=1`, and `--int-overflow=promote`; `--check-lir-verify` pass; zero `lir_verify()`/`lir_verify_frame_plan()` failures; zero C compiler warnings.
2. **Runtime cost:** Instruction counts retired (`/usr/bin/time -l` / callgrind) no worse on `optcarrot` and `benchmark/`.
3. **Compile time & memory:** `scale-test` within `0.05` (relative ratio, with baseline variance reported) and bounded RSS / frame pointer count on both guarded and straight-line large-CFG stress probes.
4. **Net code deletion:** C diff explained per family across all touched compiler files, with superseded legacy decisions deleted in the same PR.

### 6.1 Prototype Footprint (`v6.4`)

| File | LOC | Responsibility |
|---|---:|---|
| `src/lir.h` | 412 | Strict-SSA IR types, frozen descriptors (`LirSlotDesc`/`LirCalleeDesc`/`LirCtorDesc`/`LirFieldDesc`), `raise_site` tokens, `LirEffects`, `LirFramePlan`, `LirCoreCls`, `LirPolyIdxKind`, 57 opcodes |
| `src/lir.c` | 4,404 | Compiler-free core (links with `types.c` only): constructors, `lir_inst_effects()`, `lir_verify_structure()`, `lir_simplify_cfg()` (with RPO block ordering), CHK dominators + `lir_verify()` (incl. handler stacks, buffer provenance, v6.3 ops/terminators), sparse `lir_compute_gc_roots()` (incl. immediate-`LIR_BOX` + immortal const/ivar elision) + exact CFG `lir_compute_local_slot_roots()`, `lir_plan_frame()` + `lir_verify_frame_plan()`, 27 self-test groups |
| `src/lir_lower.c` | 5,980 | AST -> LIR lowering consuming Layer 1 contracts (`sp_streq`: `0`, `cplan_builtin_overridden` calls: `0`, class literals: `0`), Layer 1 `non_null` propagation, direct short-circuit `lower_cond_branch`, pure-SSA chunked counted `while` loops with `SP_CHUNK_FITS`-equivalent short-loop fast path (`cplan_while_counted_chunk`), `Fiber.yield`/`resume`, `Integer#step`, `Array#clear`/`rotate!`/`fill`/`*`/`join`/`concat`/`slice!`/`[]=(s,l,v)`, `poly#[i]`/`#[i,l]`, `MultiWriteNode` + `CallTargetNode`, multi-arg `return`, optional `@ivar` defaults, `Object#class`/`Class#to_s`, `TY_SYM_POLY_HASH`, `RangeNode`, `String#%`, `Kernel#abort`, flagged constants, plus all v5.5–v6.2 lowering |
| `src/lir_emit.c` | 2,001 | Deterministic LIR -> C emitter & dumper (shared `emit_array_push_call`, `bop_emit_zero_template`, `sp_str_plus_h`, `bop_math_c_fn`, `emit_visible_cls_id`, hoisted read-only `IntArray`/`FloatArray` caches + speculative `sp_int_c_add` + fused `LIR_ARRAY_GET(opt) + LIR_OPT_UNWRAP` + dead hoisted load elision + cold-branch nil checks, chunked signal polling, single write barrier via `gc_wb_insert`, `--check-lir-effects` runtime `NO_GC` guards, shrink-wrapped roots, parallel copies) |
| **Total LIR** | **12,797** | Plus shared Layer 1 consolidations (`Array#push`, `BP_ZERO_TEMPLATE`, `sp_str_plus_h`, `Math.*` catalog, `bop_has_name`, `ScopeAbi.has_synth_self`, `Range#each`, bare `undef` Kernel calls, `cplan_exc_cls_modified`, `ScopeParams.positional_opt`, `const_read_name`/`const_value_recv`, `cplan_subclass_overrides` via `call_target`, `analyze.c`/`repr.c` nil-tracked param `may_nil`) and fast-path inline `sp_IntArray_splice_poly()` |

### 6.2 Measured Verification, Coverage & Instruction-Count Benchmarks (`v6.4`)

- **Full default test corpus (`make test-corpus SPINEL=build/spinel-lir-eff`, 16,277 tests with `--lir --check-lir-effects`, PCH & `-Werror`):** **16,276 / 16,276 non-master-flake tests PASS** (**0 LIR-only failures, 0 C compiler warnings, 0 `--check-lir-effects` traps, 0 `lir_verify()` failures**; the sole baseline diff `test/fork_hook.rb` reproduces identically under unmodified legacy master).
- **Full `--int-overflow=promote` test corpus (verified at v6.3, 16,321 tests):** **16,320 / 16,320 non-master-flake tests PASS** (**0 LIR-only failures, 0 warnings, 0 effect traps**).
- **`rubyspec-gate` under `--lir --check-lir-effects`:** **All 22 suites, 8,105 / 8,105 expected-PASS examples PASS (0 regressions, 0 effect traps)**.
- **Signal, chunked-poll, header-cache, `route_audit.rb` & `scale-test` gates:** `test/iter_chunked_polls.rb`, `test/signal_*.rb`, `test/header_cache_*.rb`, `test/masgn_typed_receiver_subclass_writer.rb`, `ruby tools/route_audit.rb` (**0 warnings**), and **`make scale-test` (all scaling assertions PASS)**.
- **Standalone compiler-free link test:** `lir.o` + `types.o` (`0` compiler symbols in `nm -u build/csrc/lir.o`) -> **PASS** (`0` failures across all 27 built-in self-test groups); `--check-traits`: `54 kinds, 0 cells differ`.
- **Optcarrot (`build/optcarrot-single.rb`, real-world NES emulator):** **`306 / 343` (89.2%)** method entries lowered natively, executing cleanly with identical checksum (`59662`, **`2,181.8 fps`** even under `--lir --check-lir-effects` + `SPINEL_GC_VERIFY=1`).
- **Golden & regression suite:** `test/lir_prototype.rb` exact match against `test/lir_prototype.rb.expected` (v1–v6.4 fixtures verified against Ruby 4.0.10 `--enable=frozen-string-literal`, plain + `SPINEL_GC_STRESS=2 SPINEL_GC_VERIFY=1` + `--check-lir-effects`, including v6.4 C-level checks for fused hoisted unwrap, dead load elision, short-loop chunked `while`, immortal ivar root elision with `method(:sym)`/`method(:[]=)`, `send(:initialize)` / `unbind.bind_call` / `alias` / `instance_method` negative guards, forwarded `IntArray` `sp_IntArray_splice_poly`, subclass `attr_writer` masgn override, and blank-slate `BasicObject#method_missing` inside counted `while`).
- **Updated benchmark & Optcarrot instructions retired (5-run median via `/usr/bin/time -l`, measured at v6.4 on final binary, identical outputs on all 7):**

| Benchmark | Legacy (M instr) | LIR (M instr) | v6.4 Ratio | v6.3 Ratio |
|---|---:|---:|---:|---:|
| `optcarrot` (180 frames, 89.2% LIR) | 2,606.18 | **2,494.36** | **0.9571x** | 1.0218x |
| `bm_point_in_polygon.rb` (6/6 LIR) | 258.45 | **246.28** | **0.9529x** | 1.1750x |
| `bm_ao_render.rb` | 1,006.70 | **818.49** | **0.8130x** | 0.8121x |
| `bm_binary_trees.rb` (`14`) | 786.88 | **778.76** | **0.9897x** | 0.9920x |
| `bm_fib.rb` | 227.79 | 227.81 | **1.0001x** | 0.9982x |
| `bm_ackermann.rb` | 126.55 | **126.52** | **0.9998x** | 1.0023x |
| `bm_gcbench.rb` | 3,109.17 | **2,919.12** | **0.9389x** | 0.9363x |

- **Compile-time & peak RSS scaling (`-c` C generation, `--lir` vs legacy via `/usr/bin/time -l`):**

| Input | Legacy (M instr / MiB) | LIR (M instr / MiB) | Instr Ratio | RSS Ratio |
|---|---:|---:|---:|---:|
| `test/scale/gen.sh 400` | 66,778.7M / 467.8 MiB | 70,219.7M / **459.4 MiB** | 1.052x | **0.982x** |
| `build/optcarrot-single.rb` | 4,807.4M / 64.2 MiB | **4,800.2M** / 65.2 MiB | **0.998x** | 1.016x |
| `str8000` (guarded, 8k `if`s) | 8,585.6M / 110.8 MiB | **8,109.6M** / 137.8 MiB | **0.945x** | 1.244x |
| `str8000` (straight-line, 8k) | 5,035.9M / 76.0 MiB | **4,706.8M** / 80.0 MiB | **0.935x** | 1.052x |

*(Still required before changing defaults: family-by-family legacy emitter retirement and top-level/script/block context coverage.)*
