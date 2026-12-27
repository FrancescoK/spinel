# `#7100` Layer 2 — Strict-SSA Typed CFG LIR (v6.23)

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
5. **Single Layer 1 owners for shared decisions:** No-collection (`scope_cannot_collect`) and counted-while chunking (`poll_while_counted`, `poll_chunk_counted_step`, `poll_while_counted_chunk_plan`) live in `src/poll_plan.{h,c}` (0 codegen deps); iterator classification (`iter_rows[]` / `IterOp` / `iter_row_of()`) lives in `src/builtin_ops.{h,c}`; iterator receiver-return, `Kernel#loop`, and block-parameter binding contracts (`cplan_iter_answers_recv`, `cplan_num_iter_answers_recv`, `cplan_iter_param_bind`, `cplan_block_param_rebind_len`, `cplan_kernel_loop`) live in `src/call_plan.{h,c}` and are read by both legacy codegen and LIR.

---

## 2. Operation Surface & Footprint (v6.23)

Total operation surface across all three dispatch enums: **178** (**57** `LirOp` + **31** non-NONE `LirRtOp` + **90** non-NONE `BopPrim`).

| File | LOC | Responsibility |
|---|---:|---|
| `src/lir.h` | 493 | Strict-SSA IR types, frozen descriptors, `LirEffects` (incl. `mutates_array`), `LirFramePlan`, `LirOp` (57), `LirRtOp` (31) |
| `src/lir.c` | 6,643 | Compiler-free core (`nm -u` = 0 compiler symbols, `src_big_funcs` = 0): `lir_rt_ops[]`, `lir_inst_effects()`, `lir_verify_structure()`, `lir_simplify_cfg()`, `lir_verify()`, `lir_compute_gc_roots()`, `lir_plan_frame()` (incl. verified ro-array cache), `lir_verify_frame_plan()`, 41 standalone self-test groups |
| `src/lir_lower_internal.h` | 140 | Private `LirBuild` context, `LirLoop`, shared lowering helpers |
| `src/lir_lower.c` | 4,038 | Core AST -> LIR lowering (methods, top-level, slots, control flow, exceptions) |
| `src/lir_lower_call.c` | 4,414 | Calls, dispatch, constructors, operators, blocks/yield, inline builtin iterators, builtin ops |
| `src/lir_emit.c` | 2,280 | Deterministic LIR -> C emitter & dumper (reads verified `LirFramePlan` directly; no unverified array-cache/fusion passes — only single-block `shrink_bb` root placement remains in `lir_emit_c()`) |
| **Total `src/lir*`** | **18,008** | `src_big_funcs = 0`; `sp_streq = 0` in `src/lir_lower*.c` |

---

## 3. Honest Debt Accounting (A1–A8)

| Metric / Area | v6.21 | v6.23 | Notes |
|---|---:|---:|---|
| **LIR-only functions / LOC / `sp_streq` in `src/call_plan.c`** (vs `46f6509a80`) | 108 / 4,023 / 275 | **97 / 3,387 / 207** | −636 LOC, −68 `sp_streq`; shared added functions in `call_plan.c` rose `1 → 4` (`cplan_iter_answers_recv`, `cplan_num_iter_answers_recv`, `cplan_iter_param_bind`, `cplan_arm_enum_own_type`) |
| **`src/codegen*` net diff vs `46f6509a80`** | −15 | **−933** | `#19948` (`poll_plan`), `#19969` (`IterOp`), A2 (`poll_while_counted`), A5 (`root_mask`), and A7 (shared iterator receiver-return & block-param binding contracts: −96 net LOC in `codegen_iter.c`/`codegen_stmt.c`) |
| **Duplicate analyses (no-GC, chunked while, ro-array cache)** | 3 | **1** | No-GC and chunked-while share `src/poll_plan.{h,c}`; ro-array cache is verified in `src/lir.c` (unifying with legacy `HcRegion` remains open) |
| **Unverified array-cache/fusion passes in `src/lir_emit.c`** | 4 | **0** | `arrays_ro`/`hc_slot`/`dead_hc_load`/`spec_add`/`fused_uw` moved into `lir_plan_frame()` + `lir_verify_frame_plan()` with default-conservative `LirEffects.mutates_array`; only single-block `shrink_bb` root placement remains in `lir_emit_c()` |
| **C-text root splicing (`src/codegen.c`)** | 38 LOC | **0** | Replaced by `emit_scope_decls_full(..., root_mask, &decls_rooted)` |
| **CI/test target (`make lir-test`)** | none | **`make lir-test`** | Runs `--check-lir-verify` (41 tests), `test/lir_prototype.rb`, and 16 corpus/benchmark programs under `--lir --check-lir-effects` (plain & `SPINEL_GC_STRESS=2 SPINEL_GC_VERIFY=1`) |
| **Legacy retirement boundary (A7)** | **untested** | **empirically measured** | Sharing iterator contracts deleted **−96 net LOC** from `codegen_iter.c`/`codegen_stmt.c` (0 C diffs across 116 files). However, on `test/*times*.rb`, **57.6%** (76/132) of methods still fall back to legacy (`builtin-row`: 26, `call-block`: 17, `nil-builtin`: 8); on `test/*each_with_index*.rb`, **78.0%** (262/336) fall back (`builtin-row`: 96, `call-block`: 53, `nil-builtin`: 26). Under Path A, **decisions and leaf C formatters retire per family**, while **legacy control-flow emitters (`emit_times_walk`, `iter_emit_array_ewi`) cannot be deleted until LIR clears the `builtin-row` (~848 already-shared `BOPE_TEMPLATE` rows) and `call-block` gaps**. |

---

## 4. Current Measurements (v6.22–v6.23 on `origin/master` `46f6509a80`)

All numbers below are freshly measured using `/usr/bin/time -l` instructions retired (median of 3 runs for benchmarks; single run for Rubyboy and `scale-400`), with verified identical outputs:

| Benchmark / Workload | Legacy (M instr) | LIR (M instr) | Ratio | Output / Notes |
|---|---:|---:|---:|---|
| `optcarrot` (180 frames, `--int-overflow=raise`, 314/344 LIR) | 3,460.0 | **3,286.0** | **0.950x** | exact (`checksum: 59662`) |
| `optcarrot` (180 frames, `--int-overflow=wrap`, 314/344 LIR) | 3,398.8 | **3,243.7** | **0.954x** | exact (`checksum: 59662`) |
| `rubyboy` (600 frames, plain `--lir`) | 100,739.4 | 105,757.4 | 1.050x | exact (`Checksum: 3648423459`; +3% vs v6.21 after retiring duplicate no-GC/immortal analyses) |
| `bm_ao_render.rb` | 934.4 | **832.8** | **0.891x** | exact |
| `bm_gcbench.rb` | 3,144.8 | **2,946.7** | **0.937x** | exact |
| `bm_point_in_polygon.rb` | 263.2 | **250.8** | **0.953x** | exact |
| `bm_binary_trees.rb` (`14`) | 794.7 | **791.6** | **0.996x** | exact |
| `bm_fib.rb` | 229.1 | 229.7 | 1.003x | exact |
| `bm_ackermann.rb` | 127.9 | 129.7 | 1.014x | exact |
| `test/scale/gen.sh 400` (`-c` compile) | 54,996.9 / 478.2 MiB | 55,709.7 / **411.9 MiB** | **1.013x** / **0.861x RSS** | within 1.05 compile gate; 14% lower peak RSS |

*Optcarrot bisect note:* Re-measuring the tagged v6.14 commit (`7a6ffd0556`) on current `optcarrot-single.rb` yields **3,237.1M** (`0.941x`, raise) and **3,188.8M** (`0.938x`, wrap) — not the stale `3,024.0M` (`0.879x`) previously recorded. Actual drift across v6.14 → v6.15 (`3,256.2M`) → v6.16 (`3,257.8M`) → v6.17 (`3,268.6M`) → v6.22 (`3,286.0M`) is +1.5% total (+0.6% from retiring the duplicate no-GC/immortal analyses).

### Verified at v6.23
- **`make lir-test`:** PASS (`--check-lir-verify` 41/41, `test/lir_prototype.rb`, and 16 corpus/benchmark programs plain + `SPINEL_GC_STRESS=2 SPINEL_GC_VERIFY=1` + `--check-lir-effects`).
- **`rubyspec-gate[core/array]`:** **1,238 / 1,238** expected-PASS examples PASS under `--lir --check-lir-effects` (0 failures, 0 effect traps).
- **Iterator + random execution suite:** **152 / 152** tests (all `*times*`, `*each_with_index*`, `*array_map*` + 80 random tests; 92 LIR-active) PASS plain and `SPINEL_GC_STRESS=2 SPINEL_GC_VERIFY=1` under `--lir --check-lir-effects`.
- **Hostile probes (`v6.21-probes/`, 14 programs):** **14 / 14 PASS** plain & GC stress 2 under `--lir --check-lir-effects`.
- **Legacy C parity (LIR off):** **116 / 116** iterator/benchmark programs (v6.23) and **150 / 150** general programs (v6.22): **0** real diffs vs `46f6509a80` base.
- **Static checks:** `--check-bop-callbacks` (0 problems), `tools/decl_check.sh` (pass), `tools/route_audit.rb` (0 warnings in `lir*`/`call_plan`/`poll_plan`), `nm -u build/csrc/poll_plan.o` (0 codegen symbols), `nm -u build/csrc/lir.o` (0 compiler/codegen symbols).

### Remaining Gates Before Upstream Proposal / Default Cutover
1. **Path to retiring legacy control-flow emitters:** Either (a) adopt shared `#19732` `bop_emit_plain_template()` (~848 `BOPE_TEMPLATE` rows) + closure/block lowering to eliminate the `builtin-row` and `call-block` fallback buckets so legacy emitters can actually be deleted, or (b) propose LIR explicitly as an opt-in backend for hot numeric/CFG methods until full coverage is reached.
2. **Rubyboy performance (`1.050x`):** Investigate why Rubyboy's `Cpu`/`Bus` leaf calls regressed +3% after removing `cplan_scope_no_gc` / immortal ivars (likely `scope_cannot_collect()` declining a hot leaf helper or extra local-slot roots).
3. **Full-suite gate on submission commit:** Run full `make test-corpus`, `--int-overflow=promote`, and all 22 `rubyspec-gate` suites on the final candidate commit.
