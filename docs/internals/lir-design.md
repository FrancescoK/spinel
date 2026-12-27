# `#7100` Layer 2 — Strict-SSA Typed CFG LIR (v6.22)

This document describes the **Layer 2** low-level intermediate representation (LIR) prototype for Spinel (`#7100`), kept opt-in behind `--lir` (`--dump-lir`, `--lir-trace`, `--check-lir-verify`, `--check-lir-effects`, `make lir-test`) while Layer 1 contracts are consolidated upstream on `master`.

---

## 1. Motivation & Architecture

Direct AST-to-C emission in `src/codegen*.c` couples evaluation order, storage identity, control-flow merges, and GC rooting (`g_pre` hoisting, GNU statement expressions `({ ... })`, manual `SP_GC_ROOT*` sites). Layer 2 inserts a flat, typed, strict-SSA CFG between Layer 1 (`Repr`, `ScopeAbi`, `HolderRef`, `CallPlan`, `BuiltinOp`, `IterRow`, `poll_plan`) and C emission:

```text
Prism AST -> NodeTable -> Layer 1 (Repr, ScopeAbi, HolderRef, CallPlan, BuiltinOp, IterRow, poll_plan)
                              │
                              ▼  (--lir on emit_method / emit_toplevel)
                        lir_lower_method()     [src/lir_lower*.c] (snapshots frozen descriptors; whole-method opt-in)
                              │
                              ▼
                        lir_verify_structure() [src/lir.c]        (compiler-free — FATAL)
                              │
                              ▼
                        lir_simplify_cfg()     [src/lir.c]        (jump-thread, RPO, return-join fold)
                              │
                              ▼
                        lir_verify()           [src/lir.c]        (CHK idom, SSA, roles/proofs/handlers — FATAL)
                              │
                              ▼
                        lir_compute_gc_roots() [src/lir.c]        (compiler-free alias + sparse liveness)
                              │
                              ▼
                        lir_plan_frame()       [src/lir.c]        (inlining, interval home reuse, ro-array cache)
                        lir_verify_frame_plan()[src/lir.c]        (overlap, inline purity, mutates_array — FATAL)
                              │
                              ▼
                        lir_emit_c()           [src/lir_emit.c]   (pure/deterministic C print, shrink-wrap)
```

Key design invariants:
1. **Structural evaluation order & strict SSA:** Linear 3-address instructions in explicit basic blocks with typed block parameters (`bbK(vN: repr)` / `jmp bbK(vM)`) — zero `g_pre` hoisting, zero `({ ... })`, zero `LIR_MOV`.
2. **Explicit mutable storage:** Locals, ivars, and globals remain memory slots (`LIR_LOAD_SLOT` / `LIR_STORE_SLOT` via frozen `LirSlotDesc`) sharing `lv_*`/`iv_*`/`gv_*` ABI with legacy methods. Prologue roots are controlled via an explicit `root_mask` passed to `emit_scope_decls_full()` (no C-text splicing).
3. **Compiler-free IR core (`src/lir.c`):** Operates solely on `LirFunc` and its frozen method-local descriptors (`LirSlotDesc`, `LirCalleeDesc`, `LirCtorDesc`, `LirFieldDesc`, `local_c_names`, `poll_flags`, `promote_mode`, pre-interned `fzl_name`). `nm -u build/csrc/lir.o` has **0** compiler/analyzer/codegen symbols and links standalone with `src/types.c` alone.
4. **Verified analyses & effects:** `lir_inst_effects()` tracks `may_gc`, `may_raise`, `protect_mask`, and default-conservative `mutates_array = 1` (cleared only for proven array-read-only ops/prims). Read-only loop array caching (`hc_slot`, `dead_hc_load`, `spec_add`, `fused_uw`) is planned in `lir_plan_frame()` and independently verified by `lir_verify_frame_plan()`. Runtime `--check-lir-effects` brackets non-collecting instructions with `sp_lir_nogc_enter()`/`leave()` (and `sp_lir_nogc_clear()` on all raise/fault paths, including `sp_raise_from_fault`).
5. **Single Layer 1 owners for shared decisions:** No-collection (`scope_cannot_collect`) and counted-while chunking (`poll_while_counted`, `poll_chunk_counted_step`, `poll_while_counted_chunk_plan`) live in `src/poll_plan.{h,c}` (0 codegen deps, read by both legacy and LIR); iterator classification (`iter_rows[]` / `IterOp` / `iter_row_of()`) lives in `src/builtin_ops.{h,c}` (read by `types.c`, `codegen_iter.c`, `codegen_fold.c`, and `call_plan.c`).

---

## 2. Operation Surface & Footprint (v6.22)

Total operation surface across all three dispatch enums: **178** (**57** `LirOp` + **31** non-NONE `LirRtOp` + **90** non-NONE `BopPrim`).

| File | LOC | Responsibility |
|---|---:|---|
| `src/lir.h` | 493 | Strict-SSA IR types, frozen descriptors, `LirEffects` (incl. `mutates_array`), `LirFramePlan`, `LirOp` (57), `LirRtOp` (31) |
| `src/lir.c` | 6,643 | Compiler-free core (`nm -u` = 0 compiler symbols, `src_big_funcs` = 0): `lir_rt_ops[]`, `lir_inst_effects()`, `lir_verify_structure()`, `lir_simplify_cfg()`, `lir_verify()`, `lir_compute_gc_roots()`, `lir_plan_frame()` (incl. verified ro-array cache), `lir_verify_frame_plan()`, 41 standalone self-test groups |
| `src/lir_lower_internal.h` | 140 | Private `LirBuild` context, `LirLoop`, shared lowering helpers |
| `src/lir_lower.c` | 4,038 | Core AST -> LIR lowering (methods, top-level, slots, control flow, exceptions) |
| `src/lir_lower_call.c` | 4,419 | Calls, dispatch, constructors, operators, blocks/yield, inline builtin iterators, builtin ops |
| `src/lir_emit.c` | 2,280 | Deterministic LIR -> C emitter & dumper (reads verified `LirFramePlan` directly; no unverified array-cache/fusion passes — only single-block `shrink_bb` root placement remains in `lir_emit_c()`) |
| **Total `src/lir*`** | **18,013** | `src_big_funcs = 0`; `sp_streq = 0` in `src/lir_lower*.c` |

---

## 3. Honest Debt Accounting (A1–A8)

| Metric / Area | v6.21 | v6.22 | Notes |
|---|---:|---:|---|
| **LIR-only functions / LOC / `sp_streq` in `src/call_plan.c`** (vs `46f6509a80`) | 108 / 4,023 / 275 | **97 / 3,391 / 207** | −632 LOC, −68 `sp_streq` via A2 (`poll_plan` consolidation, deleting `cplan_scope_no_gc` + immortal ivar/const + `cplan_while_counted_chunk`) & A3 (`IterOp` catalog in `cplan_iter`) |
| **`src/codegen*` net diff vs `46f6509a80`** | −15 | **−837** | Includes upstream `#19948` (`poll_plan`), `#19969` (`IterOp`), A2 (`poll_while_counted` moved out of `codegen_stmt.c`), and A5 (`root_mask` replacing C-text root splicing) |
| **Duplicate analyses (no-GC, chunked while, ro-array cache)** | 3 | **1** | No-GC and chunked-while now share `src/poll_plan.{h,c}`; ro-array cache is verified in `src/lir.c` (unifying with legacy `HcRegion` remains open) |
| **Unverified array-cache/fusion passes in `src/lir_emit.c`** | 4 | **0** | `arrays_ro`/`hc_slot`/`dead_hc_load`/`spec_add`/`fused_uw` moved into `lir_plan_frame()` + `lir_verify_frame_plan()` with default-conservative `LirEffects.mutates_array`; only single-block `shrink_bb` root placement remains in `lir_emit_c()` |
| **C-text root splicing (`src/codegen.c`)** | 38 LOC | **0** | Replaced by `emit_scope_decls_full(..., root_mask, &decls_rooted)` |
| **CI/test target (`make lir-test`)** | none | **`make lir-test`** | Runs `--check-lir-verify` (41 tests), `test/lir_prototype.rb`, and 16 corpus/benchmark programs under `--lir --check-lir-effects` (plain & `SPINEL_GC_STRESS=2 SPINEL_GC_VERIFY=1`) |
| **Full legacy family deletion (A7)** | **open** | **open** | Under Path A (whole-method opt-in), legacy decision code is deleted per family (`#15822`, `#17439`, `#19948`, `#19969`, etc.), while legacy C loop/call emitters remain until all callers lower or share one emitter. Taking one family (starting with `Integer#times` / `Array#each`) end-to-end is the next prerequisite before upstream LIR submission. |

---

## 4. Current Measurements (v6.22 on `origin/master` `46f6509a80`)

All numbers below are freshly measured at v6.22 using `/usr/bin/time -l` instructions retired (median of 3 runs), with verified identical outputs (and identical Optcarrot checksum `59662`):

| Benchmark | Legacy (M instr) | LIR (M instr) | Ratio | Output Match |
|---|---:|---:|---:|:---:|
| `optcarrot` (180 frames, `--int-overflow=raise`, 314/344 LIR) | 3,460.0 | **3,286.0** | **0.950x** | exact (`59662`) |
| `optcarrot` (180 frames, `--int-overflow=wrap`, 314/344 LIR) | 3,398.8 | **3,243.7** | **0.954x** | exact (`59662`) |
| `bm_ao_render.rb` | 934.4 | **832.8** | **0.891x** | exact |
| `bm_gcbench.rb` | 3,144.8 | **2,946.7** | **0.937x** | exact |
| `bm_point_in_polygon.rb` | 263.2 | **250.8** | **0.953x** | exact |
| `bm_binary_trees.rb` (`14`) | 794.7 | **791.6** | **0.996x** | exact |
| `bm_fib.rb` | 229.1 | 229.7 | 1.003x | exact |
| `bm_ackermann.rb` | 127.9 | 129.7 | 1.014x | exact |

*Optcarrot bisect note:* Re-measuring the tagged v6.14 commit (`7a6ffd0556`) on the current `optcarrot-single.rb` yields **3,237.1M** (`0.941x`, raise) and **3,188.8M** (`0.938x`, wrap) — not the stale `3,024.0M` (`0.879x`) previously recorded. Actual drift across v6.14 → v6.15 (`3,256.2M`) → v6.16 (`3,257.8M`) → v6.17 (`3,268.6M`) → v6.22 (`3,286.0M`) is +1.5% total (+0.6% in v6.22 from retiring the duplicate no-GC/immortal analyses, matching the round-4 ablation).

### Verified at v6.22
- **`make lir-test`:** PASS (`--check-lir-verify` 41/41, `test/lir_prototype.rb`, and 16 corpus/benchmark programs plain + `SPINEL_GC_STRESS=2 SPINEL_GC_VERIFY=1` + `--check-lir-effects`).
- **Hostile probes (`v6.21-probes/`, 14 programs):** **14 / 14 PASS** plain and `SPINEL_GC_STRESS=2 SPINEL_GC_VERIFY=1` with `--check-lir-effects` (fixing `sp_lir_nogc_clear()` in `sp_raise_from_fault()` caught by `rec.rb`/`flow.rb`).
- **Legacy C parity (LIR off):** **150 / 150** programs (4.37 MB generated C): **0** real diffs vs `46f6509a80` base.
- **Static checks:** `--check-bop-callbacks` (0 problems), `tools/decl_check.sh` (pass), `tools/route_audit.rb` (0 warnings in `lir*`/`call_plan`/`poll_plan`), `nm -u build/csrc/poll_plan.o` (0 codegen symbols), `nm -u build/csrc/lir.o` (0 compiler/codegen symbols).

### Open Gates Before Proposing Upstream Cutover
1. **End-to-end family migration (A7):** Share `cplan_iter` / block-entry contracts with legacy `codegen_iter.c` (starting with `Integer#times` and `Array#each`) and prove net deletion of superseded legacy code, while continuing to drive LIR-only `call_plan.c` lines/helpers down monotonically.
2. **Fresh full-suite gate at submission commit:** Run full `make test-corpus`, `--int-overflow=promote`, `rubyspec-gate`, `rubyboy`, and `scale-test` on the final candidate commit (the last full-suite run was at v6.8, promote at v6.3, and full 22-suite RubySpec at v6.9).
