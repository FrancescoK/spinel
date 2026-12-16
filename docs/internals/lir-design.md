# Design & Prototype: `#7100` Layer 2 — Strict-SSA Typed CFG LIR (v5)

This document specifies the **Layer 2** low-level intermediate representation (LIR) for Spinel (`#7100`), incorporating three rounds of independent architectural and empirical reviews (`filing/lir-review/REVIEW.md`, `REVIEW-2.md`, Round 3 reviews on `94db6a5c6b` / `8e52d71fc7`, `spinel-lir-contracts`, and `spinel-lir-review-e86ddd5`), alongside the opt-in prototype (`--lir`, `--dump-lir`, `--lir-trace`, `--check-lir-verify`) in `src/lir.h`, `src/lir.c`, `src/lir_lower.c`, and `src/lir_emit.c`.

---

## 1. Context: Why Layer 2 Exists

Layer 1 (`#7100`) and `#11391` settled Spinel's representation, slot, and calling-convention contracts (`Repr`, `ScopeAbi`, `HolderRef`, `CallPlan`, `BuiltinOp`, `IterRow`). Prior Layer 1 prerequisites **merged on `master`**:
- `#15681` (`HK_GVAR` `RK_OPT` in `repr_of_holder`),
- `#15684` (`cg_infer_calls` / `cg_comp_ntype` reduced to `0 / 0`),
- `#15758` (shared `cplan_nil_lookup()` and `HolderRef.runtime_owned` / `gvar_name_runtime_owned`),
- `#15777` (`TY_SYMBOL` tracked in `nil_fact_tracked` and `Repr.may_nil`),
- `#15783` (holding reassigned String local receivers ahead of argument evaluation in `codegen_call_nil.c`).

Standalone Layer 1 / correctness PRs opened from this work (independently reviewable, no LIR code):
- `#15817` (`CplanVisRefusal.protected_guard` populated by `cplan_call_vis()`, simplifying `protected_self_closed()`),
- `#15822` (`Array#push` / `<<` / `append` Layer 1 consolidation: `cplan_array_push` + `repr_array_push` + `emit_array_push_call`, **−32 net lines** across all 12 compiler files, **−108 net lines** in `src/codegen*`),
- `#15830` (legacy Hash literal evaluation order for contiguous assoc runs with mutable String keys).

Yet direct AST-to-C emission still accumulates structural debt (`g_pre` hoisting, GNU statement expressions `({ ... })`, manual `SP_GC_ROOT*` sites, and functions exceeding 1,000 LOC) because nested C expression printing conflates evaluation order, storage identity, control-flow merges, and GC lifetimes.

Layer 2 inserts a flat, typed, strict-SSA CFG between Layer 1 and C emission so that:
1. **Evaluation order is structural:** linear 3-address instructions in explicit basic blocks — zero `g_pre` hoisting, zero GNU statement expressions `({ ... })`.
2. **Control-flow merges are strict SSA:** block parameters (`bbK(vN: repr)` / `jmp bbK(vM)`) — zero mutable merge temps and zero `LIR_MOV`.
3. **Storage identity is explicit:** mutable locals, ivars, and globals remain memory slots (`LIR_LOAD_SLOT` / `LIR_STORE_SLOT` via frozen `LirSlotDesc`) until legacy retirement, separating value identity (`s = a[0]; s + (s = a[1]; replace(a))` -> `"old!"`, `(copy = i).abs`) from slot mutation while sharing identical `lv_*`/`iv_*`/`gv_*` storage with legacy methods.
4. **Core passes are compiler-free:** `src/lir.c` operates solely on `LirFunc` and its frozen method-local descriptors (`LirSlotDesc`, `LirCalleeDesc`, `LirCtorDesc`, `local_c_names`, `poll_flags`, pre-interned frozen string IDs), linking standalone with `src/types.c` alone (zero compiler, AST, analyzer, or codegen objects).
5. **GC rooting and frame planning are separate, verifiable passes:** managed-only backward CFG liveness + unified `lir_inst_effects()` computes logical roots; `lir_plan_frame()` assigns physical `_ltN` homes with intra-block materialized last-use intervals (verified for zero interval overlap by `lir_verify_frame_plan()`), and `lir_emit_c()` shrink-wraps root registration on non-entry terminal blocks when the prologue has no depth-1 roots.
6. **Verification is two-stage and fatal:** `lir_verify_structure()` checks structural indices/arity before `lir_simplify_cfg()`; `lir_verify()` checks single-def SSA, Cooper–Harvey–Kennedy dominance, operand roles/arities/Reprs, `non_null` edge propagation, `gc_kind` vs `Repr`, `skip_frozen` allocation provenance, slot descriptors, and target ABIs, aborting fatally under `--lir` on any invalid graph.

---

## 2. Status Accounting (Resolved vs Partly Resolved vs Open)

| Area | Status in v5 | Honest Accounting |
|---|---|---|
| **Single builtin table, zero name chains, zero override class literals (R1 A1/A2/N1/N2, R3-1)** | **Resolved** | `lir_builtins[]`, `LirBuiltin`, `bop_find_simple_zero()`, `lir_any_override()`, `lir_recv_class_name()`, `lir_binop_overridden()`, all `cplan_builtin_overridden()` calls, and the `was_at` check are deleted. Implied calls (`===`, op-assign, `[]`/`[]=`, and `!=` -> `==`) query `cplan_implied_target()` + `builtin_method_owner()`; `nil?`/`!` run after `cplan_nil_lookup()`. In `src/lir_lower.c`: **`sp_streq` = 0, `cplan_builtin_overridden` = 0, class-name literals = 0, `was_at` = 0**. |
| **Shared `Array#push`/`<<`/`append` & `BP_ZERO_TEMPLATE` renderers (R1 N3, R2 §5, R3-2)** | **Partly resolved** | `Array#push`/`<<`/`append` share `cplan_array_push`, `repr_array_push`, and `emit_array_push_call` (`BOPE_ARRAY_PUSH` / `emit_op_array_push` / 2 `entry_names.allow` rows deleted; standalone PR `#15822` is **−32 net lines** across all 12 files, **−108 net lines** in `src/codegen*`). Legacy `emit_op_template()` now genuinely calls `bop_emit_zero_template()` for zero-arg `BP_ZERO_TEMPLATE` rows alongside LIR. **Still open:** `BP_STR_PLUS` (still uses bytes-face `sp_str_concat` instead of a shared handle helper), `BP_STR_LEN`, `BP_ARR_*`, `BP_HASH_*` still hand-rendered in `src/lir_emit.c`. |
| **Effect flags & contract checking (R1 N4, R3 §2.2, R3-3)** | **Partly resolved** | Unified `lir_inst_effects()` drives `may_gc`, `may_raise`, and caller-protected operand masks across liveness and rooting. `bop_check_contracts()` checks all `BP_ZERO_TEMPLATE` placeholders (`$r` vs `$S` vs `BOP_EFF_RECV_CSTR`, rejecting placeholder-less rows), rejects `BOP_EFF_NO_GC` whenever `TY_STRING` lacks `BOPF_RET_HANDLE` (closing the `sp_String_new_fresh` hole), and checks the 43 `NO_GC` template rows against the helper allowlist. **Still open:** runtime `--check-lir-effects` guard (`sp_nogc_depth`) to dynamically audit the remaining 60 non-template `NO_GC` rows and 9 `PROTECT` rows under GC stress. |
| **Strict two-stage verifier & synthetic holes (R2 §6, R3 §2.1)** | **Resolved** | Added pre-simplify `lir_verify_structure()` and hardened `lir_verify()` to reject: `LIR_UNOP` on `RK_OPT` / extra operands / unknown unop, `non_null` block params not established by every incoming edge, `gc_kind` disagreeing with `Repr`, `LIR_HASH_SET` `skip_frozen` without a fresh `LIR_HASH_ALLOC` receiver, plus all unused operands on every opcode. 15 compiler-free verifier & frame-planner self-tests + `bop_check_contracts()` run under `--check-lir-verify`. |
| **Compiler-free IR core boundary (R2 §2, R3 §3)** | **Resolved** | Frozen `LirSlotDesc`, `LirCalleeDesc`, `LirCtorDesc`, `local_c_names`, `poll_flags`, and post-verify interned `fzl_name` on `LirFunc`. `src/lir.c` has zero `Compiler *`/`Scope *`/`NodeTable *` access and links standalone with `src/types.c` alone (`PASS`, 0 failures). Calling `lir_emit_c()` twice is deterministic and mutates no compiler tables. |
| **Physical frame planner, straight-line home reuse & shrink-wrapping (R1 D3, R3 §2.3, R3-4, R3-5)** | **Resolved for intra-block** | Extracted `lir_plan_frame()` + `lir_verify_frame_plan()` into `src/lir.c` with exact intra-block materialized last-use intervals for both rooted and non-rooted pools (disjoint pools, overlap-verified): both guarded and straight-line `str8000` drop to **2 pointer roots and 2 `_ltN` declarations** (down from `16,001`/`8,001` roots and `16,001` decls). Shrink-wrapping terminal non-entry blocks drops `bm_binary_trees` instructions retired from `1.048x` to **`1.0044x`**. **Still open:** cross-block home reuse and general dominator-tree frame shrink-wrapping. |
| **Repr preservation & `Repr.may_nil` (R1 A3/N6/N7, R3-6)** | **Mostly resolved** | `lir_val_may_be_nil()` consumes Layer 1 `Repr.may_nil`; `non_null` only narrows. **Still open:** 8 conservative `may_nil = 1` writes in `src/lir_lower.c` (element reads, hash reads, unboxes, nil constants) to retire once Layer 1 `Repr.may_nil` covers those nodes directly. |
| **Eligibility gates & Layer 1 single-consumer helpers (R1 A4/N5, R3-7)** | **Partly resolved** | `comp_class_is_plain_heap_obj()` is shared with `CtorPlan.direct_new`. **Still open:** `cplan_is_plain_direct()` and `ScopeAbi.plain_positional` currently have only LIR as consumer (either wire a legacy consumer or keep private to lowering until one exists); method-level gates still refuse ~48% of fallbacks (`entry-abi`, `class-kind`). |
| **`--int-overflow=promote` lane (R3-4)** | **Open** | `lir_lower_method()` currently declines under `g_promote_mode` (`0%` LIR coverage in the promote lane). Integer ops already check `repr_of(id).big`, so enabling promote-mode lowering for non-overflowing/typed methods is a bounded follow-up. |
| **Exceptions (`D1`) & Iterators (`D5`)** | **Open** | Per-instruction `invoke` edges, `volatile` live-ins, root-stack cutback (`D1`), and Layer 1 `IterPlan`/`FoldPlan` (`D5`) remain prerequisites before lowering `rescue`/`ensure` and block-taking iterators. |
| **Full-suite & Optcarrot cutover gates (`D6`)** | **Open** | Full `make test` + `test/ruby_spec` (all 5 lanes including `--int-overflow=promote`), Optcarrot callgrind, and `make scale-test` remain required before changing defaults. |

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
                        lir_verify()           [src/lir.c]        (CHK idom, SSA, roles/proofs — FATAL)
                              │
                              ▼
                        lir_compute_gc_roots() [src/lir.c]        (compiler-free alias + sparse liveness)
                              │
                              ▼
                        lir_plan_frame()       [src/lir.c]        (inlining + interval home reuse)
                        lir_verify_frame_plan()[src/lir.c]        (overlap check — FATAL)
                              │
                              ▼
                        lir_emit_c()           [src/lir_emit.c]   (shrink-wrap, shared formatters, parallel copies)
```

- `src/lir.c` includes no `codegen_internal.h` and links standalone with `src/types.c` alone (`cc -Wl,-dead_strip src/lir.c src/types.c ...`).
- Frozen string literal interning (`fzl_intern_raw`) runs once at the end of `lir_lower_method()` only after verification succeeds, so declined methods have zero side effects and `lir_emit_c()` is pure/deterministic.

---

## 4. IR Data Model (`src/lir.h`)

- **Strict-SSA Virtual Values (`LirVal`):** Every virtual value `v0, v1, ...` has at most one definition (block parameter or `in->dst`), with `gc_kind` verified against `lir_gc_kind_for(repr)` and `non_null` verified across all incoming CFG edges.
- **Frozen Method-Local Descriptors:** `LirSlotDesc` (indexed by `slot_id`), `LirCalleeDesc` (indexed by `callee_id`), `LirCtorDesc` (indexed by `ctor_id`), `local_c_names`, `poll_flags`, and `fzl_name` insulate all core passes from `Compiler *` and `Scope *`.
- **Orthogonal 37-Opcode Instruction Set:**
  - Constants (6): `CONST_INT`, `CONST_FLOAT`, `CONST_BOOL`, `CONST_NIL`, `CONST_STR`, `CONST_SYM`
  - Self & Slots (3): `LOAD_SELF`, `LOAD_SLOT`, `STORE_SLOT`
  - Primitives (2): `BINOP` (`add..shr`), `UNOP` (`neg`, `not`, `bnot`)
  - Coercions & Predicates (7): `BOX`, `UNBOX`, `INT_TO_FLOAT`, `OPT_WRAP`, `OPT_UNWRAP`, `IS_NIL`, `TRUTHY`
  - Containers (7): `ARRAY_ALLOC`, `ARRAY_GET`, `ARRAY_SET`, `ARRAY_PUSH` (shared `emit_array_push_call`), `HASH_ALLOC`, `HASH_GET`, `HASH_SET` (`skip_frozen` verified against `LIR_HASH_ALLOC`)
  - Calls & Safepoints (4): `CALL_DIRECT`, `CALL_OP` (`const BuiltinOp *row`; `BP_STR_PLUS` uses shared handle-face `sp_String_plus`), `OBJ_NEW`, `LOOP_POLL` (`poll_flags`)
  - Exceptions & Cleanup Regions (8 + `LIR_TERM_TRY` / `LIR_TERM_RERAISE` + `bb->unwind_bb`): `EXC_POP`, `EXC_LAND`, `EXC_MATCH_STD`, `EXC_RESCUE_ENTER`, `EXC_RESCUE_EXIT`, `EXC_SAVE`, `ENSURE_ENTER`, `ENSURE_EXIT` — bare `StandardError` rescue, GC root preservation across raising ops via `unwind_bb`, and deferred `return` carried via SSA block parameters on `ensure_bb` with zero C flag boilerplate.

---

## 5. Migration Strategy: Path A with Explicit Anti-Debt Rules

All three review rounds converged on **Path A** (whole-method opt-in + Layer 1 consolidation) over Path B (`LIR_OPAQUE` subtree escape), because `LIR_OPAQUE` cannot delete legacy code while top-level scripts, blocks, wrappers, method-gated methods, and outer-opaque subtrees keep legacy emitters reachable.

To prevent Path A from quietly accumulating two parallel semantics engines, every PR follows four binding rules:
1. **Shared Layer 1 owner:** Every new contract or formatter added to Layer 1 is consumed by legacy codegen in the same PR (with LIR-off C diff explained), as demonstrated by `#15817` and `#15822`. No Layer 1 helper or renderer may exist for LIR alone.
2. **Monotonic LIR-only debt metric:** Report per PR: `sp_streq`, `cplan_builtin_overridden`, class-name literals, hand-rendered prims, `may_nil` overrides, and method-gate conditions in `src/lir*.c`. Current v5 baseline: **`0` `sp_streq`, `0` `cplan_builtin_overridden`, `0` class-name literals, `0` `was_at`, `8` hand-rendered `BopPrim`s (6 switch arms), `8` `may_nil` overrides, `16`-condition method gate**.
3. **Measured coverage per PR:** Report `--lir-trace` selection counts over a pinned manifest (`sample-300.txt` / 285-file manifest), prioritizing method-level gates (`entry-abi`, `class-kind`) ahead of narrow expression families.
4. **Honest retirement:** Delete duplicated Layer 1 decisions immediately per family PR; delete legacy C-emission drivers once all contexts (including scripts, blocks, wrappers) migrate and pass the acceptance gate.

---

## 6. Acceptance Gate (`#7100` Proposal / D6) & Measured v5 Numbers

Because Layer 2 changes generated C by design, every cutover milestone replaces `#7100` Layer 1's byte-identical C rule with a **4-part acceptance gate**:
1. **Correctness & warnings:** 100% identical outputs vs Ruby 4.0.10 across `make test` and `test/ruby_spec` in plain, `SPINEL_GC_STRESS=1`, `SPINEL_GC_STRESS=2`, `SPINEL_GC_VERIFY=1`, and `--int-overflow=promote`; `--check-lir-verify` pass; zero `lir_verify()`/`lir_verify_frame_plan()` failures; zero C compiler warnings.
2. **Runtime cost:** Instruction counts retired (`/usr/bin/time -l` / callgrind) no worse on `optcarrot` and `benchmark/`.
3. **Compile time & memory:** `scale-test` within `0.05` (relative ratio, with baseline variance reported) and bounded RSS / frame pointer count on both guarded and straight-line large-CFG stress probes.
4. **Net code deletion:** C diff explained per family across all touched compiler files, with superseded legacy decisions deleted in the same PR.

### 6.1 Prototype Footprint (`v5`)

| File | LOC | Responsibility |
|---|---:|---|
| `src/lir.h` | 325 | Strict-SSA IR types, frozen descriptors (`LirSlotDesc`/`LirCalleeDesc`/`LirCtorDesc`), `LirEffects`, `LirFramePlan`, exception/cleanup region ops & terminators |
| `src/lir.c` | 2,399 | Compiler-free core (links with `types.c` only): constructors, `lir_inst_effects()`, `lir_verify_structure()`, `lir_simplify_cfg()`, CHK dominators + `lir_verify()`, sparse `lir_compute_gc_roots()` with `unwind_bb` liveness, `lir_plan_frame()` + `lir_verify_frame_plan()`, 16 self-tests |
| `src/lir_lower.c` | 2,113 | AST -> LIR lowering consuming Layer 1 contracts (`sp_streq`: `0`, `cplan_builtin_overridden`: `0`, class literals: `0`, `was_at`: `0`), per-site `--int-overflow=promote`, split `entry-*` refusal tracing, `begin/rescue` & `begin/ensure` spike |
| `src/lir_emit.c` | 1,007 | Deterministic LIR -> C emitter & dumper (shared `emit_array_push_call`, `bop_emit_zero_template`, `sp_String_plus`, `--check-lir-effects` runtime `NO_GC` guards, shrink-wrapped roots, parallel copies) |
| **Total LIR** | **5,844** | Plus standalone Layer 1 PRs (`#15817`: `+8/-8`, `#15822`: `+160/-192` = **−32 net**, `#15830`: Hash literal order, all 3 CI green) |

### 6.2 Measured Verification, Scale & Instruction-Count Benchmarks (`v5`)

- **Standalone compiler-free link test:** `cc -O2 -ffunction-sections -fdata-sections -Wl,-dead_strip src/lir.c src/types.c` (zero compiler/AST/codegen/analyzer objects) -> **PASS (0 failures across all 16 verifier, frame-planner, and `try`/`unwind_bb` self-tests)**.
- **Static & runtime GC-effect verification:**
  - Static (`bop_check_contracts()`): mutating `Symbol#id2name` (`effects.py`) to byte-returning `sp_sym_to_s($r)` without `BOPF_RET_HANDLE` + `BOP_EFF_NO_GC` -> **REJECTED**.
  - Runtime (`--check-lir-effects` via `sp_lir_nogc_enter()`/`leave()` trapping in `sp_gc_alloc_full()` and `sp_gc_collect()`): negative test injecting `sp_String_new_unfrozen` inside a `NO_GC` bracket immediately aborts (`LIR NO_GC effect violation`); **300 / 300** sample programs (`127` lowered, `743` pre-spike methods across both single-threaded and multi-threaded runtimes) + **564 / 564** `test/*{rescue,ensure,begin,exc}*.rb` programs (`104` lowered, `379` methods) -> **0 violations, 0 output diffs** in plain and `SPINEL_GC_STRESS=2 SPINEL_GC_VERIFY=1`.
- **`--int-overflow=promote` lane (`sample-300.txt`):** Lifting the blanket `g_promote_mode` refusal in favor of per-site `nr.big`/`RK_BOXED` and per-slot `repr_of_slot.big` checks lowered **610 methods across 119 / 300 programs** with **0 failures** vs legacy promote in plain and `SPINEL_GC_STRESS=2 SPINEL_GC_VERIFY=1`.
- **300-program sample corpus (`sample-300.txt`, seed 7) & exact `entry-*` refusal breakdown:** **744 / 2,274** methods lowered (`32.7%`, `0` failures); top refusals: `builtin-row=305`, `entry-params=245`, `class-kind=167`, `syntax=128`, `entry-yield=100`, `call-block=91`, `entry-self=81`, `no-recv=67`, `array-kind=67`, `local-slot=57`, `slot-read=46`, `ret-repr=41`, `entry-synth=29`.
- **Golden & probe suites:** `test/lir_prototype.rb` exact match (50/50 + 9/9 exception spike methods lowered under `--check-lir-effects` + GC stress/verify), all 55 Round 3 `v4-probes` -> **0 diffs vs legacy**.
- **Scale probes (`str8000` guarded + straight-line, and 1-held-SSA-handle across 8,000 guarded String updates):**
  - `str8000` (10 / 1,000 / 8,000 updates): **2 pointer roots / 2 `_ltN` decls** in **both** guarded and straight-line shapes.
  - 1 held SSA handle live across 8,000 guarded String updates (`("hello" + tag) + (8000 guarded updates; s)`): **138.0 MiB peak footprint**, **0.91s user time**, **`2` `SP_GC_ROOT`s**.
- **Benchmark instructions retired (7-run median via `/usr/bin/time -l`, identical output on all 6):**

| Benchmark | Legacy (M instr) | LIR v5 (M instr) | Ratio (v5 / leg) | Prior v4 ratio |
|---|---:|---:|---:|---:|
| `bm_ao_render.rb` | 1,009.1 | **1,008.0** | **0.9989x** | 1.009x |
| `bm_binary_trees.rb` (`14`) | 789.9 | **793.4** | **1.0044x** | 1.048x |
| `bm_fib.rb` | 228.0 | **228.0** | **1.0002x** | 1.003x |
| `bm_ackermann.rb` | 127.2 | **127.3** | **1.0003x** | 0.998x |
| `bm_gcbench.rb` | 3,120.5 | **3,118.5** | **0.9994x** | 0.999x |
| `bm_point_in_polygon.rb` | 259.6 | 263.9 | 1.0164x | 1.016x |

*(C diff of `bm_point_in_polygon#inside?` confirmed the `+1.64%` is legacy's loop-hoisted array pointer cache `_SP_HCR` + `SP_CHUNK_RUN` chunked signal poll, not an LIR codegen defect. Still required before changing defaults: Optcarrot callgrind, `make scale-test`, and full `make test` + `test/ruby_spec`.)*
