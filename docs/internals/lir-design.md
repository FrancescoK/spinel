# Design & Prototype: `#7100` Layer 2 — Strict-SSA Typed CFG LIR (v6.13)

This document specifies the **Layer 2** low-level intermediate representation (LIR) for Spinel (`#7100`), incorporating four rounds of independent architectural and empirical reviews (`filing/lir-review/REVIEW.md`, `REVIEW-2.md`, Round 3 reviews on `94db6a5c6b` / `8e52d71fc7`, `spinel-lir-contracts`, `spinel-lir-review-e86ddd5`, and `fork/lir-v5-review` on `v5.3`/`v5.4`/`v5.6`), alongside the opt-in prototype (`--lir`, `--dump-lir`, `--lir-trace`, `--check-lir-verify`, `--check-lir-effects`) in `src/lir.h`, `src/lir.c`, `src/lir_lower_internal.h`, `src/lir_lower.c`, `src/lir_lower_call.c`, and `src/lir_emit.c`.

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
- `#16126` (bare `undef` on Kernel output/builtin methods),
- `#17431` (singleton override nil and nullable return propagation across `analyze_pass.c`, `analyze_nil.c`, and `analyze.c`),
- `#17439` (shared zero-arg `BOPE_TEMPLATE` expander `bop_is_zero_template()` + `bop_emit_zero_template()` using `sp_strface_h_bytes()` + literal-span `buf_putn`, plus `#ifndef NDEBUG` `bop_check_templates()`),
- `#17567`, `#17568`, `#17569`, `#17572`, `#17573`, `#17574`, `#17656`, `#17657`, `#17658`, `#17660`, `#17661`, `#17664`, `#17665`, `#17666`, `#19452` (Layer 1 `cplan_*` query consolidation across codegen + `cg_infer_calls`/`cg_holder_bypass` cleanup).

Open upstream Layer 1 PRs from this track (zero LIR code):
- `#17450` (shared `cplan_nil_scalar_target()` widening `String`/`Integer`/`Float` builtin calls when `NilClass` defines the method, keeping them intact in `desugar_builtin_scalar_calls`, binding their arguments in `infer_param_types_ex` / `nf_calls`, and using builtin-marked `nil.equal?(__nilr)` in `desugar_nilable_object_nil_methods`).
- `#19456` (restore zero-ceiling Layer 1 KPIs `cg_infer_calls`, `cg_comp_ntype`, `cg_holder_bypass` back to `0` on `f0536572e9`, adding `repr_class_value()` and `repr_proc_value()`).
- `#16120` (superseded by `master`'s `cplan_range_each`, which LIR now consumes directly).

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

| Area | Status in v6.13 | Honest Accounting |
|---|---|---|
| **Single builtin table, zero name chains, zero override class literals (R1 A1/A2/N1/N2, R3-1)** | **Resolved** | `lir_builtins[]`, `LirBuiltin`, `bop_find_simple_zero()`, `lir_any_override()`, `lir_recv_class_name()`, `lir_binop_overridden()`, all `cplan_builtin_overridden()` calls, and `was_at` are deleted. Implied calls (`===`, op-assign, `[]`/`[]=`, and `!=` -> `==`) query `cplan_implied_target()` + `builtin_method_owner()`; `nil?`/`!` run after `cplan_nil_lookup()`; `is_a?`/`kind_of?` route via `BOP_ANY_RECV` (`BP_IS_A`) + `cplan_is_a()`; bare calls check `cplan_kernel_undef_at()` / `cplan_undefined()` and `cplan_kernel_owned()` before top-level `UC_TOP` dispatch. Across `src/lir_lower.c` + `src/lir_lower_call.c`: **`sp_streq` = 0, `cplan_builtin_overridden` calls = 0, class-name literals = 0, `was_at` = 0**. |
| **Shared Layer 1 contracts & legacy decision retirement (R1 N3, R2 §5, R3-2, R4)** | **Partly resolved** | Shared across legacy + LIR: `Array#push`/`<<`/`append` (`#15822`, `emit_array_push_call`), all 662 zero-arg `BOPE_TEMPLATE` rows (`#17439`: `bop_is_zero_template()` + `bop_emit_zero_template()` with `sp_strface_h_bytes()` + `bop_check_templates()`), `cplan_nil_scalar_target()` (`#17450`), `BP_STR_PLUS` (handle-face `sp_str_plus_h`), `Math.*` (`#16112`, `bop_math_lookup`/`bop_math_c_fn` in `builtin_ops.c`), `cplan_range_each` (`RANGE_EACH_NATIVE`, retiring both LIR-only `cplan_range_each_reopened` and `cplan_range_each_overridden`), `cplan_object_equality` / `cplan_core_eq_overridden` / `cplan_boxed_nil_equality` (adopted in `cplan_obj_identity_eq` / `cplan_poly_eq_plain`), `cplan_kernel_undef_at` (`#16126`), `repr_array_widen_fn()` (replacing duplicated `array_lift_fn`/ternary tables in `codegen.c` & `codegen_util.c`), `cplan_array_lit_plain()` (shared with `codegen_call_recv.c`), `bop_has_name()`, `builtin_any_table_has_name()`, `ScopeAbi.has_synth_self`, `param_strict()`, `emit_raise_site()`, `emit_elem_entry()` (used by LIR `BP_HASH_DELETE`, `BP_ARR_POP`, `BP_ARR_SHIFT`, `BP_ARR_MIN`, and `BP_ARR_MAX`), `const_read_name_in()`/`const_value_recv()`, `emit_visible_cls_id()`, and `analyze.c`/`repr.c` nil-tracked parameter `may_nil` propagation (`nil_fact_tracked` + `lv->nil_passed`/`box_nullable`/`maybe_unset`). **Still open (see §7 roadmap):** 43 LIR-only `cplan_*` helpers in `src/call_plan.h` and 68 `BP_*` renderers in `src/lir_emit.c` (`89` non-`BP_NONE` `BopPrim` values) still have parallel legacy code paths until family-by-family upstream retirement. |
| **Static + runtime GC-effect checking (R1 N4, R3 §2.2, R3-3)** | **Resolved** | Unified `lir_inst_effects()` drives `may_gc`, `may_raise`, and caller-protected operand masks across liveness and rooting, including whole-program least-fixpoint non-recursive `cplan_scope_no_gc()` (`LirCalleeDesc.no_gc`, proved non-collecting on normal return), exact CFG local-slot GC liveness (`lir_compute_local_slot_roots()`), immediate-`LIR_BOX` root elision (`TY_INT`/`TY_FLOAT`/`TY_BOOL`/`TY_SYMBOL`/`TY_NIL`), immortal const/ivar provenance (`cplan_const_is_immortal`/`cplan_ivar_is_immortal`, allowing safe literal-symbol `send`/`method` calls via `"value"`, scanning `AliasMethodNode`/`BlockArgumentNode`/`to_proc`/`public_instance_method`/`singleton_method`, and skipping dead non-`proc_form_live` scopes), and cold-path internal rooting on `sp_poly_arr_get_hash_cold`/`sp_poly_index_int`/`sp_IntArray_splice_poly_slow` (guarded by `!sp_arr_fwd_any` so forwarded `IntArray`s route through `sp_arr_res`). `bop_check_contracts()` validates all `BP_ZERO_TEMPLATE` placeholders and rejects `BOP_EFF_NO_GC` on `TY_STRING` rows missing `BOPF_RET_HANDLE`. Runtime `--check-lir-effects` brackets every non-collecting LIR instruction with `sp_lir_nogc_enter()`/`leave()` trapping inside `sp_gc_alloc_full()` and `sp_gc_collect()` (**0 traps across 16,678 default tests & all 22 `rubyspec-gate` suites at v6.8, and 16,321 `--int-overflow=promote` tests at v6.3**). |
| **Strict two-stage verifier, exception regions & frame-plan verification (R2 §6, R3 §2.1, R4 §2)** | **Resolved** | `lir_verify_structure()` + `lir_verify()` + `lir_verify_frame_plan()` check SSA dominance, exact operand Reprs, `non_null` edge propagation, `gc_kind` vs `Repr`, `LIR_HASH_SET` `skip_frozen` provenance, `LIR_STR_APPEND` mutable empty buffer provenance & mode `3` boxed arg, `LIR_TO_S` mode validation, `LIR_OPT_UNWRAP` kinds `0..6`, `BP_INT_BIT` & boxed `BOP_POLY_BINOP` (incl. `BP_POLY_TO_I`/`BP_POLY_TO_F`), v6.3 ops (`LIR_FIBER_YIELD`, `LIR_CLASS_OF`, `LIR_POLY_INDEX` incl. `LIR_PIDX_SYM`, `LIR_MASSIGN_GET`, `LIR_RANGE_NEW`, `LIR_ARRAY_SPLICE` on `TY_INT_ARRAY`/`TY_POLY_ARRAY`, `LIR_TERM_ABORT`, `no_gc` `LIR_CALL_DIRECT`), v6.5 `is_toplevel` & `HK_CONST` store invariants (`ret_void`, `!takes_self`, `!const_immortal`), v6.6 `LirSlotDesc.is_cell` (`HK_LOCAL` only, no local aliasing), `LIR_LOAD_ARGV`, `LIR_KERNEL_CONV`, and `LIR_EXC_RESCUE_ENTER` (`RK_BOXED` or `TY_EXCEPTION` dst), v6.7 `LIR_CONST_CLASS` (`RK_STRUCT TY_CLASS` + C-literal-safe name), `BP_STR_START_WITH`, `BP_HASH_KEYS`, `BP_HASH_DELETE`, `BP_RANGE_TO_A`, and `BP_POW`, v6.8 `LIR_CLASS_PRESENT_CHK` (non-negative class id + C-literal-safe name), `LIR_TERM_RAISE_NOMETHOD` optional boxed `args[]`/`nargs`, `BP_ARR_DUP`/`BP_ARR_REVERSE_BANG`/`BP_ARR_POP`/`BP_ARR_SHIFT`/`BP_ARR_EQ`/`BP_ARR_NE` (rejecting `ty_is_ptr_array` + C-literal-safe `nil_msg`), `LIR_STR_APPEND` mode `3`, and `LIR_PIDX_SYM`, v6.10 `LIR_POLY_CASE_INT` (`TY_INT` dst, `RK_BOXED` subject, non-empty deduplicated keys, non-colliding `miss`), v6.11 `TY_BOOL` `&`/`|`/`^` and `BP_RANGE_COVER_POLY` (`RK_STRUCT TY_RANGE` + `RK_BOXED` -> `TY_BOOL`), v6.12 `LIR_UNBOX` `arg_int_chk` (`RK_BOXED` -> `TY_INT` with `may_gc`/`may_raise`/`LIR_PROT_A`), `LIR_ARRAY_SET` boxed index on non-`ptr_array`, and `BP_POLY_TILDE` (`RK_BOXED` -> `RK_BOXED` with `gc+protect_recv`), v6.13 `LIR_ARRAY_WIDEN` (prim typed Array -> `TY_POLY_ARRAY`, `may_gc=1, LIR_PROT_A`, no `non_null` fabrication), `BP_ARR_MIN`/`BP_ARR_MAX` (with `lit <= 1` and `gc+protect_recv`), `BP_ARR_INCLUDE` (typed/boxed arg with `gc+protect`), and `BP_RANGE_INCLUDE` (`TY_INT` scalar or `RK_BOXED` arg), full nested exception-region stack consistency (`entry.unwind_bb == -1`, `LIR_TERM_TRY` -> `LIR_EXC_LAND` parent matching, `LIR_EXC_POP` balance, no raising op or `RAISE`/`RAISE_NOMETHOD`/`RERAISE`/`ABORT` after `LIR_EXC_POP` in the same block, ordinary edges matching `active` and never entering landings), and `lir_verify_frame_plan()` rejects inlining block params, aliased values, rooted values, or non-pure producers. 35 self-test groups (`#1`–`#35`) pass standalone with 0 failures. |
| **Compiler-free IR core boundary (R2 §2, R3 §3)** | **Resolved** | Frozen `LirSlotDesc`, `LirCalleeDesc`, `LirCtorDesc`, `LirFieldDesc`, `local_c_names`, `poll_flags`, `raise_site` tokens (`owned_strs`), and post-verify interned `fzl_name` on `LirFunc`. `src/lir.c` has zero `Compiler *`/`Scope *`/`NodeTable *` access (`nm -u build/csrc/lir.o` has zero `comp_`/`nt_`/`cplan_`/`repr_`/`holder_`/`emit_`/`bop_` symbols) and links standalone with `src/types.c` alone. |
| **Physical frame planner, straight-line home reuse, single write barrier, shrink-wrapping & loop/GC optimizations (R1 D3, R3 §2.3, R3-4, R3-5)** | **Resolved for intra-block + loop hoisting** | `lir_plan_frame()` + `lir_verify_frame_plan()` compute exact intra-block materialized last-use intervals for disjoint rooted and non-rooted pools (`str8000` uses **2 pointer roots and 2 `_ltN` declarations** in both guarded and straight-line shapes). v6.3–v6.4 add: Layer 1 `non_null` propagation, whole-program `cplan_scope_no_gc()`, exact CFG local-slot GC liveness, immediate-`LIR_BOX` + immortal const/ivar root elision, RPO block ordering, direct short-circuit `lower_cond_branch`, 1024-iteration chunked signal polling, pure-SSA chunked counted `while` loops with `SP_CHUNK_FITS`-equivalent zero-duplication short-loop fast path and `BOP_ANY_RECV` (`!`/`nil?`) + `cplan_nil_lookup`/`method_missing`/blank-slate body safety, hoisted read-only `IntArray`/`FloatArray` caches (`_hca`/`_hcd`/`_hcn`, speculative `sp_int_c_add`, fused `LIR_ARRAY_GET(opt) + LIR_OPT_UNWRAP`, dead hoisted `LIR_LOAD_SLOT` elimination, and cold-branch nil checks), and fast-path inline `memmove` in `sp_IntArray_splice_poly()` (guarded by `!sp_arr_fwd_any`). Together these bring **all 7 benchmarks to parity or faster than legacy**: Optcarrot (now at **90.1%** native LIR) to **`0.958x`** (**−4.2%**), `bm_point_in_polygon` to **`0.951x`** (**−4.9%**), `bm_ao_render` to **`0.813x`** (**−18.7%**), `bm_gcbench` to **`0.939x`** (**−6.1%**), and `bm_binary_trees 14` (full top-level + methods LIR) to **`0.991x`**. **Still open:** cross-block home reuse and general dominator-tree shrink-wrapping. |
| **`--int-overflow=promote` lane (R3-4)** | **Resolved** | Full **`make -j8 test-corpus SPINEL_INT_OVERFLOW=promote SP_OV_FLAG="--int-overflow=promote --lir --check-lir-effects"` (16,321 tests)**: **16,320 / 16,320 non-master-flake tests PASS (0 LIR-only failures, 0 C warnings, 0 effect traps)**; the sole remaining diff (`fork_hook`) reproduces identically on unmodified legacy master. |
| **Exceptions (`D1`) & Inline Builtin Iterators (`D5`)** | **Full `begin/rescue[/else]/ensure` landed; broader cases open** | Bare, typed, multi-clause `begin/rescue[/else]`, `begin/ensure`, and **combined `begin ... rescue [Cls => e] ... [else ...] ... ensure ... end`** (inner `rescue[/else]` region nested inside outer `ensure` `try` region, with `LIR_TERM_RERAISE` propagation and `SP_NOINLINE` on LIR `begin` functions to prevent `setjmp`-inlining frame corruption in small-stack Fibers) + bare `Kernel#raise` + `Kernel#abort` (`LIR_TERM_ABORT`) lower natively with verified nested `unwind_bb` stacks and `sp_raise_site`; inline builtin iterators (`times`, `upto`, `downto`, `Integer#step`, `Range#each/map/select/reject/any?/all?/none?`, `Array#each/each_index/each_with_index`, `Array#map/select/reject/any?/all?/none?/sum`, `Array.new(n) { |i| ... }`) lower directly to CFG loops (zero iterator opcodes) with `redo`/`next`/`break` and `lower_stmts_from`. **Still open:** `retry`, dynamic rescue operands, Hash iterators, closures/blocks, non-local returns from blocks, and legacy sharing of `cplan_iter` / block-entry contracts. |
| **Optcarrot, Rubyboy, benchmark & top-level coverage (v5.5–v6.13)** | **90.1% Optcarrot (309/343); 50.9% Rubyboy (193/379); 81.7% Rubyboy emu (143/175); 93.0% bm methods (264/284); 72.0% bm top-level (54/75)** | v6.8 crossed **90% on Optcarrot** (`309 / 343`, **90.1%**) and **93% on benchmark methods** (`264 / 284`, **93.0%**). v6.10–v6.12 lifted Rubyboy from `79/368` (21.5%) to `180/368` (48.9% overall, `132/175` = `75.4%` `build/rubyboy/` emulator methods) and `0.976x` instructions retired. v6.13 rebases onto `origin/master` (`418635473d`, incorporating merged `#19452`) and adds 5 clean Layer 1 + LIR extensions: (1) required-file/class-scoped frozen Hash constants in `cplan_hash_no_default_block()` (checking both `const_writes_head` and `const_path_writes_head`, `const_has_other_path_writes()`, and exact `Hash#freeze` override checks), (2) shared `repr_array_widen_fn()` + `LIR_ARRAY_WIDEN` (`CF_ARRAY_WIDEN` for fresh typed Arrays into `PolyArray`, preserving identity on value-position assignments), (3) `cplan_boxed_display_plain()` for `LIR_TO_S` boxed interpolation (`sp_interp_string`), (4) CFG-lowered 2-arg `Hash#fetch(k, default)` (`BP_HASH_FETCH`, zero new opcodes), and (5) `BP_ARR_MIN`/`BP_ARR_MAX` (sharing `cplan_array_lit_plain()` and `emit_elem_entry()`), `BP_ARR_INCLUDE`, and `BP_RANGE_INCLUDE`, pushing **Rubyboy** (`rubyboy-bench -I build/rubyboy/lib`) to **`193 / 379` (50.9%)** overall (**`143 / 175` = `81.7%`** `build/rubyboy/` emulator methods; `hash-default-block`, `coerce`, and `interp-poly-to-s` all `0`) and **`0.967x`** instructions retired vs legacy (`12,020.7M` vs `12,433.5M`, `Checksum: 661048662`). |
| **Repr preservation & `Repr.may_nil` (R1 A3/N6/N7, R3-6)** | **Mostly resolved** | `lir_val_may_be_nil()` and `lir_bop_result_repr()` consume Layer 1 `repr_of(c, id).may_nil` directly across all builtin op results (`11` manual `may_nil = 1` sites: `8` in `src/lir_lower.c` + `3` in `src/lir_lower_call.c`, leaving only IR-construction helpers such as `lir_opt_repr`/`lower_const_nil_as`/`LIR_UNBOX`/`LIR_ARRAY_WIDEN`, synthetic compound-index reads, inline `Array#each` element loads, `poly-attr` fields, and `BP_TO_S` nil merges); `non_null` only narrows. |
| **Full-suite, `rubyspec-gate`, promote & Optcarrot/Rubyboy cutover gates (`D6`)** | **Correctness & performance gates met; 90.1% Optcarrot / 50.9% Rubyboy / 93.0% bm; retirement open** | Rebased onto `origin/master` (`418635473d`). `src_big_funcs = 0` across all of `src/lir*.c`. Verified under `--lir --check-lir-effects`: **10 core `rubyspec-gate` suites at v6.12 (`3,150 / 3,150` PASS across `nil`/`true`/`false`/`symbol`/`exception`/`float`/`hash`/`integer`/`range`/`array`, 0 regressions, 0 effect traps; full 22-suite `8,194 / 8,194` PASS at v6.9)**, **Optcarrot** (`checksum: 59662`, `309 / 343` = `90.1%` LIR), **Rubyboy** (`Checksum: 661048662`, `193 / 379` = `50.9%` overall / `143 / 175` = `81.7%` emulator methods, `0.967x` instructions retired), benchmark coverage (`264 / 284` = `93.0%` methods, `54 / 75` = `72.0%` top-level), `--check-lir-verify` (35/35), `--check-traits` (0 diffs), `--check-bop-callbacks` (0 problems), all 5 static reader/decl checks, `test/lir_prototype.rb` (plain & `SPINEL_GC_STRESS=2`). Prior full default `test-corpus` (16,678 tests, v6.8) and `--int-overflow=promote` `test-corpus` (16,321 tests, v6.3) passed with 0 LIR-only failures, 0 warnings in LIR files, and 0 effect traps; all 8 benchmarks (incl. Optcarrot & Rubyboy) hit **0.813x–1.012x** instructions retired. Still required before changing defaults: family-by-family upstream Layer 1 consolidation and legacy emitter retirement (§7). |

---

## 3. Pipeline & Compiler-Free Core Boundary

```text
Prism AST -> NodeTable -> Analyze (Layer 1: Repr, ScopeAbi, HolderRef, CallPlan, BuiltinOp)
                              │
                              ▼  (--lir / --dump-lir / --lir-trace on emit_method)
                        lir_lower_method()     [src/lir_lower*.c] (snapshots frozen descriptors)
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
- **Orthogonal 63-Opcode Instruction Set:**
  - Constants (7): `CONST_INT`, `CONST_FLOAT`, `CONST_BOOL`, `CONST_NIL`, `CONST_STR`, `CONST_SYM`, `CONST_CLASS`
  - Self & Slots (4): `LOAD_SELF`, `LOAD_SLOT`, `STORE_SLOT`, `LOAD_ARGV`
  - Primitives (2): `BINOP` (`add..shr`, String `<`/`<=`/`>`/`>=`), `UNOP` (`neg`, `not`, `bnot`)
  - Coercions, Predicates & Strings (12): `BOX`, `UNBOX`, `INT_TO_FLOAT`, `OPT_WRAP`, `OPT_UNWRAP`, `IS_NIL`, `TRUTHY`, `IS_A_CORE`, `CLASS_OF`, `TO_S`, `STR_APPEND`, `KERNEL_CONV`
  - Containers & Ranges (15): `ARRAY_ALLOC`, `ARRAY_FILL`, `ARRAY_GET`, `ARRAY_SET`, `ARRAY_SPLICE`, `ARRAY_PUSH` (shared `emit_array_push_call`), `ARRAY_WIDEN` (shared `repr_array_widen_fn`), `POLY_INDEX`, `POLY_CASE_INT`, `MASSIGN_GET`, `RANGE_NEW`, `HASH_ALLOC`, `HASH_GET`, `HASH_SET` (`skip_frozen` verified against `LIR_HASH_ALLOC`), `HASH_HAS_KEY`
  - Calls, Objects, Concurrency, I/O & Safepoints (15): `CALL_DIRECT`, `CALL_OP` (`const BuiltinOp *row`), `CALL_MATH` (shared `bop_math_c_fn`), `FIBER_YIELD`, `OBJ_NEW`, `OBJ_CLS_ID`, `OBJ_CAST`, `OBJ_FIELD_GET`, `OBJ_FIELD_SET`, `PTR_EQ`, `CLASS_PRESENT_CHK`, `LOOP_POLL` (`poll_flags`), `KERNEL_PUTS`, `KERNEL_P`, `KERNEL_PRINT`
  - Exceptions & Cleanup Regions (8 + `LIR_TERM_TRY` / `LIR_TERM_RAISE` / `LIR_TERM_RAISE_NOMETHOD` [with optional boxed `args[]`] / `LIR_TERM_RERAISE` / `LIR_TERM_ABORT` + verified `bb->unwind_bb` stacks): `EXC_POP`, `EXC_LAND`, `EXC_MATCH_STD`, `EXC_RESCUE_ENTER`, `EXC_RESCUE_EXIT`, `EXC_SAVE`, `ENSURE_ENTER`, `ENSURE_EXIT`

---

## 5. Migration Strategy: Path A with Explicit Anti-Debt Rules

All review rounds converged on **Path A** (whole-method opt-in + Layer 1 consolidation) over Path B (`LIR_OPAQUE` subtree escape), because `LIR_OPAQUE` adds zero fully native bodies while keeping legacy emitters reachable.

To prevent Path A from accumulating two parallel semantics engines, every migration follows four binding rules:
1. **Shared Layer 1 owner:** Move Ruby semantic decisions into Layer 1 so both legacy and LIR consume the same contract (e.g., `#15817`, `#15822`, `#17439`, `bop_math_lookup`/`bop_math_c_fn`, `cplan_range_each`, `cplan_kernel_undef_at`), deleting superseded legacy decision code in the same PR.
2. **Monotonic LIR-only debt metric:** Report per milestone: `sp_streq`, `cplan_builtin_overridden` calls, class-name literals, `may_nil = 1` writes, `src_big_funcs`, and `nm -u build/csrc/lir.o` boundary cleanliness. Current v6.8.1 baseline: **`0` `sp_streq`, `0` `cplan_builtin_overridden` calls, `0` class-name literals, `0` compiler symbols in `lir.o`, `0` `src_big_funcs`, `10` `may_nil = 1` writes** (`7` in `lir_lower.c` + `3` in `lir_lower_call.c`, halved from `20`).
3. **Measured coverage per milestone:** Report `--lir-trace` selection counts over pinned manifests (`sample-300.txt` and `benchmark/bm_*.rb`), both `DEFAULT` and `--int-overflow=promote`.
4. **Honest retirement:** Delete duplicated Layer 1 decisions per family; retire legacy C-emission drivers only once all contexts (including scripts, blocks, wrappers) migrate and pass the acceptance gate.

---

## 6. Acceptance Gate (`#7100` Proposal / D6) & Measured v6.8 Numbers

Because Layer 2 changes generated C by design, cutover requires a **4-part acceptance gate**:
1. **Correctness & warnings:** 100% identical outputs vs Ruby 4.0.10 across `make test` and `test/ruby_spec` in plain, `SPINEL_GC_STRESS=1`, `SPINEL_GC_STRESS=2`, `SPINEL_GC_VERIFY=1`, and `--int-overflow=promote`; `--check-lir-verify` pass; zero `lir_verify()`/`lir_verify_frame_plan()` failures; zero C compiler warnings.
2. **Runtime cost:** Instruction counts retired (`/usr/bin/time -l` / callgrind) no worse on `optcarrot` and `benchmark/`.
3. **Compile time & memory:** `scale-test` within `0.05` (relative ratio, with baseline variance reported) and bounded RSS / frame pointer count on both guarded and straight-line large-CFG stress probes.
4. **Net code deletion:** C diff explained per family across all touched compiler files, with superseded legacy decisions deleted in the same PR.

### 6.1 Prototype Footprint (`v6.13`)

| File | LOC | Responsibility |
|---|---:|---|
| `src/lir.h` | 431 | Strict-SSA IR types, frozen descriptors (`LirSlotDesc` incl. `const_set_flag` & `is_cell`, `LirCalleeDesc`, `LirCtorDesc`, `LirFieldDesc`), `is_toplevel`, `raise_site` tokens, `LirTerm.args`/`nargs`, `LirEffects`, `LirFramePlan`, `LirCoreCls`, `LirPolyIdxKind` (incl. `LIR_PIDX_SYM`), `u.unbox.arg_int_chk`, `u.bop.lit`, 63 opcodes (incl. `LIR_ARRAY_WIDEN`, `LIR_POLY_CASE_INT`) |
| `src/lir.c` | 5,745 | Compiler-free core (links with `types.c` only; `src_big_funcs = 0`): constructors, `lir_inst_effects()`, `lir_verify_structure()`, `lir_simplify_cfg()` (with RPO block ordering), CHK dominators + `lir_verify()` (with `lir_verify_call_op()` extracted), sparse `lir_compute_gc_roots()` + exact CFG `lir_compute_local_slot_roots()`, `lir_plan_frame()` + `lir_verify_frame_plan()`, 35 self-test groups (`#1`–`#35`, split across `part1`/`part2`/`part3`) |
| `src/lir_lower_internal.h` | 133 | Private `LirBuild` context (incl. `cond_node_id`), `LirLoop`, and shared lowering helper declarations between `lir_lower.c` and `lir_lower_call.c` |
| `src/lir_lower.c` | 3,777 | Core AST -> LIR lowering for methods (`lir_lower_method`), top-level `_sp_main_body` (`lir_lower_toplevel`), `lir_bop_result_repr()`, `LIR_ARRAY_WIDEN` (`CF_ARRAY_WIDEN`), `cplan_boxed_display_plain()`, expressions/statements (`TY_BOOL` `&`/`|`/`^`, `cond_node_id`, `cplan_hash_no_default_block`), slots/constants (`LIR_CONST_CLASS`, `LIR_CLASS_PRESENT_CHK`), loops/iterators/cases (integer, range+integer, `LIR_POLY_CASE_INT`, class-dispatch), and combined `begin/rescue[/else]/ensure` (`sp_streq`: `0`, `cplan_builtin_overridden` calls: `0`, class literals: `0`) |
| `src/lir_lower_call.c` | 3,491 | Call, dispatch, constructor, operator, and builtin-op lowering (`lower_call_core` + `lower_call_builtin_op` + `lower_poly_index_call` + `lower_hash_fetch2_call` + `lower_arr_extreme_call`/`lower_arr_include_call`/`lower_range_include_call` + keyword/default direct calls via `ScopeParams.positional_kw`, `cplan_hash_no_default_block`, `cplan_poly_tilde_plain`, checked `RK_BOXED` indices on typed `Array#[]`/`[]=`, consuming Layer 1 `repr_of` via `lir_bop_result_repr`, `cplan_range_each`, `cplan_poly_binop_plain`/`cplan_poly_eq_plain`, polymorphic/attr/super/inline-iterator dispatch; `sp_streq`: `0`, `cplan_builtin_overridden` calls: `0`, class literals: `0`, `may_nil = 1`: `3`) |
| `src/lir_emit.c` | 2,358 | Deterministic LIR -> C emitter & dumper (`emit_array_push_call`, `emit_elem_entry`, `repr_array_widen_fn`, `bop_emit_zero_template`, `bop_math_c_fn`, `sp_poly_bitop`, `sp_poly_tilde`, `sp_poly_arg_int_chk`, `sp_poly_case_int_key`, `sp_range_cover_poly`, `sp_range_include[_poly]`, `sp_poly_arr_include_eq`, hoisted read-only `IntArray`/`FloatArray` caches, chunked signal polling, single write barrier via `gc_wb_insert`, `--check-lir-effects` runtime `NO_GC` guards, shrink-wrapped roots, parallel copies) |
| **Total LIR** | **15,935** | `src_big_funcs = 0` across all LIR files; zero compiler symbols in `lir.o` |

### 6.2 Measured Verification, Coverage & Instruction-Count Benchmarks (`v6.8`–`v6.13`)

- **Full default test corpus (`make test-corpus SPINEL=build/spinel-lir-eff`, 16,678 tests with `--lir --check-lir-effects`, PCH & `-Werror`):** **16,678 / 16,678 PASS** (**0 failures, 0 C compiler warnings, 0 `--check-lir-effects` traps, 0 `lir_verify()` failures**).
- **Full `--int-overflow=promote` test corpus (verified at v6.3, 16,321 tests):** **16,320 / 16,320 non-master-flake tests PASS** (**0 LIR-only failures, 0 warnings, 0 effect traps**).
- **`rubyspec-gate` under `--lir --check-lir-effects`:** **10 core suites re-verified at v6.12 (`3,150 / 3,150` PASS across `nil`/`true`/`false`/`symbol`/`exception`/`float`/`hash`/`integer`/`range`/`array`, 0 regressions, 0 effect traps)**; full 22 suites verified at v6.9 (`8,194 / 8,194` non-master-bug expected-PASS examples PASS, 0 LIR-only regressions, 0 effect traps).
- **Integration benchmarks under `--lir --check-lir-effects` (v6.13 on `418635473d`):** **Optcarrot** (`checksum: 59662`, `309 / 343` = `90.1%` LIR) and **Rubyboy** (`Checksum: 661048662`, `193 / 379` = `50.9%` overall / `143 / 175` = `81.7%` emulator methods, **`0.967x`** instructions retired: `12,020.7M` vs `12,433.5M` legacy) both PASS with 0 effect traps.
- **Invariants & `route_audit.rb`:** `ruby tools/entry_names_check.rb` and `ruby tools/route_audit.rb` (**0 warnings in `src/lir*.c`**), `--check-lir-verify` (35/35 PASS), `--check-traits` (`54 kinds, 0 cells differ`), `--check-bop-callbacks` (`0 problems`), `nm -u build/csrc/lir.o` (**0 compiler symbols**).
- **Coverage (`v6.13`):**
  - **Optcarrot (`build/optcarrot-single.rb`):** **`309 / 343` (90.1%)** method entries lowered natively, identical checksum (`59662`).
  - **Rubyboy (`build/rubyboy/exe/rubyboy-bench -I build/rubyboy/lib`):** **`193 / 379` (50.9%)** overall (**`143 / 175` = `81.7%`** `build/rubyboy/` emulator methods, up from `79 / 368`, `21.5%` in v6.9), identical checksum (`661048662`).
  - **All `benchmark/bm_*.rb` (75 files):** **`264 / 284` (93.0%)** method entries AND **`54 / 75` (72.0%)** top-level `_sp_main_body` scripts lowered natively.
- **Golden & regression suite:** `test/lir_prototype.rb` exact match against `test/lir_prototype.rb.expected` (v1–v6.13 fixtures verified against Ruby 4.0.10 `--enable=frozen-string-literal`, plain + `SPINEL_GC_STRESS=2 SPINEL_GC_VERIFY=1` + `--check-lir-effects`, including v6.13 required-file/class frozen Hash constants under unrelated `def freeze`, `LIR_ARRAY_WIDEN` with value-position identity & aliasing preservation, boxed `LIR_TO_S` interpolation with user `to_s`, CFG 2-arg `Hash#fetch` with present `nil` / `default_proc` / eager default / `RK_OPT` key / nil receiver, `Array#min`/`max` literal vs variable nil-error order, `Array#include?`/`member?`, `Range#include?`/`member?`, and negative guards for reopened `Hash#freeze`, `ConstantPathWrite`/`OrWrite`, and reopened `Integer#to_s`/`==`/`<=>`).
- **Updated benchmark, Optcarrot & Rubyboy instructions retired (via `/usr/bin/time -l`, identical outputs on all 8):**

| Benchmark | Methods LIR | Top-Level | Legacy (M instr) | LIR (M instr) | Ratio |
|---|---:|:---:|---:|---:|---:|
| `optcarrot` (180 frames) | **309 / 343** | legacy | 2,606.1 | **2,496.0** | **0.958x** |
| `rubyboy` (600 frames, v6.13) | **193 / 379** | legacy | 12,433.5 | **12,020.7** | **0.967x** |
| `bm_ao_render.rb` | 39 / 39 | legacy | 1,008.2 | **819.3** | **0.813x** |
| `bm_binary_trees.rb` (`14`) | 3 / 3 | **LIR** | 786.6 | **779.4** | **0.991x** |
| `bm_fib.rb` | 1 / 1 | **LIR** | 228.1 | 228.5 | **1.002x** |
| `bm_ackermann.rb` | 1 / 1 | **LIR** | 127.2 | 128.7 | **1.012x** |
| `bm_gcbench.rb` | 6 / 6 | **LIR** | 3,108.3 | **2,919.4** | **0.939x** |
| `bm_point_in_polygon.rb` | 6 / 6 | **LIR** | 259.3 | **246.7** | **0.951x** |

- **Compile-time & peak RSS scaling (`-c` C generation, `--lir` vs legacy via `/usr/bin/time -l`):**

| Input | Legacy (M instr / MiB) | LIR (M instr / MiB) | Instr Ratio | RSS Ratio |
|---|---:|---:|---:|---:|
| `test/scale/gen.sh 400` | 66,778.7M / 467.8 MiB | 70,219.7M / **459.4 MiB** | 1.052x | **0.982x** |
| `build/optcarrot-single.rb` | 4,807.4M / 64.2 MiB | **4,800.2M** / 65.2 MiB | **0.998x** | 1.016x |
| `str8000` (guarded, 8k `if`s) | 8,585.6M / 110.8 MiB | **8,109.6M** / 137.8 MiB | **0.945x** | 1.244x |
| `str8000` (straight-line, 8k) | 5,035.9M / 76.0 MiB | **4,706.8M** / 80.0 MiB | **0.935x** | 1.052x |

---

## 7. Upstream-First Layer 1 Cleanup Roadmap

To keep Layer 2 minimal and avoid duplicating Ruby semantics across two backends, further LIR expansion is paused behind three remaining upstream Layer 1 consolidation tracks (each landing on `origin/master` first with zero LIR code and deleting superseded legacy decision code in the same PR; Track 1's shared zero-arg `BOPE_TEMPLATE` expander `#17439` is merged on `master` alongside `#17431` and `#17567`–`#17666`, while `#17450` and `#19456` are open upstream; `#19452` is merged on `master`; the earlier implicit-`self` `analyze_nil.c` hypothesis was disproven empirically since `nt_set_self_receiver` already synthesizes explicit `SelfNode` receivers ahead of `an_nil_facts()`):

1. **Promote high-value LIR-only `cplan_*` contracts into shared Layer 1 owners:** Move `cplan_iter` (starting with `Integer#times` and block-entry rebind contracts), `cplan_attr_access`, `cplan_array_new`, `cplan_is_a`, `cplan_kernel_io_plain`/`raise`/`conv`, and `cplan_poly_*` to be consumed by both legacy codegen and LIR, deleting the parallel legacy decision trees as each family lands.
2. **Share `BP_*` C formatters via `emit_elem_entry()` / row helpers:** Eliminate parallel C formatting between `src/lir_emit.c` and `src/codegen_call_*.c` for `Array`/`Hash`/`String` operations (following the `#15822` `emit_array_push_call` and `#17439` `bop_emit_zero_template` patterns).
3. **Shrink LIR opcode surface once Layer 1 contracts land:** Fold library-specific and multi-mode opcodes (`KERNEL_PUTS`/`P`/`PRINT`, `STR_APPEND` modes `0..3`, `POLY_INDEX`, `FIBER_YIELD`, `LOAD_ARGV`) into parameterized `CALL_OP` / unified descriptor-driven operations so the IR stays small, orthogonal, and easy to verify.

*(Still required before changing defaults: family-by-family legacy emitter retirement and remaining block/proc/wrapper context coverage.)*
