# Design & Prototype: `#7100` Layer 2 — Strict-SSA Typed CFG LIR (v4)

This document specifies the **Layer 2** low-level intermediate representation (LIR) for Spinel (`#7100`), incorporating two rounds of independent architectural and empirical reviews (`filing/lir-review/REVIEW.md`, `REVIEW-2.md`, `spinel-lir-contracts`, and `spinel-lir-review-e86ddd5`), alongside the opt-in prototype (`--lir`, `--dump-lir`, `--lir-trace`, `--check-lir-verify`) in `src/lir.h`, `src/lir.c`, `src/lir_lower.c`, and `src/lir_emit.c`.

---

## 1. Context: Why Layer 2 Exists

Layer 1 (`#7100`) and `#11391` settled Spinel's representation, slot, and calling-convention contracts (`Repr`, `ScopeAbi`, `HolderRef`, `CallPlan`, `BuiltinOp`, `IterRow`). Several prerequisites from earlier reviews are now **merged on `master`**:
- `#15681` (`HK_GVAR` `RK_OPT` in `repr_of_holder`),
- `#15684` (`cg_infer_calls` / `cg_comp_ntype` reduced to `0 / 0`),
- `#15758` (shared `cplan_nil_lookup()` and `HolderRef.runtime_owned` / `gvar_name_runtime_owned`),
- `#15777` (`TY_SYMBOL` tracked in `nil_fact_tracked` and `Repr.may_nil`),
- `#15783` (holding reassigned String local receivers ahead of argument evaluation in `codegen_call_nil.c`).

Yet direct AST-to-C emission still accumulates structural debt (`g_pre` hoisting, GNU statement expressions `({ ... })`, manual `SP_GC_ROOT*` sites, and functions exceeding 1,000 LOC) because nested C expression printing conflates evaluation order, storage identity, control-flow merges, and GC lifetimes.

Layer 2 inserts a flat, typed, strict-SSA CFG between Layer 1 and C emission so that:
1. **Evaluation order is structural:** linear 3-address instructions in explicit basic blocks — zero `g_pre` hoisting, zero GNU statement expressions `({ ... })`.
2. **Control-flow merges are strict SSA:** block parameters (`bbK(vN: repr)` / `jmp bbK(vM)`) — zero mutable merge temps and zero `LIR_MOV`.
3. **Storage identity is explicit:** mutable locals, ivars, and globals remain memory slots (`LIR_LOAD_SLOT` / `LIR_STORE_SLOT` via `HolderRef`) until legacy retirement, separating value identity (`s = a[0]; s + (s = a[1]; replace(a))` -> `"old!"`, `(copy = i).abs`) from slot mutation while sharing identical `lv_*`/`iv_*`/`gv_*` storage with legacy methods.
4. **GC rooting is a single mechanical pass:** managed-only backward CFG liveness + explicit callee/op operand-protection contracts + intra-block physical home reuse replaces ad-hoc manual root placement.
5. **One owner per decision:** Layer 1 owns Ruby dispatch, nil behavior, constructor plans, builtin tables, storage adaptation, and representations; both legacy codegen and LIR consume those shared contracts and formatters.
6. **Verification is strict and fatal:** `lir_verify()` checks single-def SSA, Cooper–Harvey–Kennedy dominance, operand roles/arities/Reprs, slot bounds, and target ABIs, and aborts fatally under `--lir` on any invalid graph.

---

## 2. What Changed Through v4 (Resolved vs Open)

| Area | Status in v4 | Details |
|---|---|---|
| **Single builtin table & zero name chains (R1 A1/A2/N1/N2)** | **Resolved** | `lir_builtins[]`, `LirBuiltin`, `bop_find_simple_zero()`, step-6 `cplan_builtin_overridden`/`lir_any_override` checks, and `nil?`/`!`/Bool-Sym `sp_streq` branches all deleted. `LIR_CALL_OP` carries `const BuiltinOp *row`; `nil?`/`!` use `BOP_ANY_RECV` rows and Bool/Symbol `==`/`!=` use `TY_BOOL`/`TY_SYMBOL` rows. `sp_streq` in `src/lir_lower.c` dropped **42 → 0**. |
| **Shared `Array#push`/`<<`/`append` contract & formatter (R1 N3, R2 §5)** | **Resolved** | Added `cplan_array_push()`, `repr_array_push()`, and shared `emit_array_push_call()` in `src/codegen_util.c`; deleted `BOPE_ARRAY_PUSH`, `emit_op_array_push()`, 2 `tools/entry_names.allow` rows, and duplicate LIR push formatting (**−121 net lines** in `codegen_call_array.c` + `codegen_stmt.c`). Shared `bop_emit_zero_template()` in `src/codegen_ops.c`. |
| **Backend-neutral effect flags & contract checks (R1 N4)** | **Resolved** | Renamed `BOP_LIR_*` to `BOP_EFF_*` (`eff_flags` on `BuiltinOp`). Added `bop_check_contracts()` (run by `--check-lir-verify`) verifying every `BP_ZERO_TEMPLATE` placeholder (`$r`/`$S` only) and auditing every `BOP_EFF_NO_GC` C helper against an explicit allowlist. |
| **Repr preservation & `Repr.may_nil` (R1 A3/N6/N7)** | **Resolved** | Deleted `lir_make_repr` and the dead `handle = 1` rewrite in `lir_verify_slot`. LIR states single-face `handle = 1` on String values as its contract, and `lir_val_may_be_nil()` consumes Layer 1's `Repr.may_nil` directly (with `LirVal.non_null` strictly meaning proved non-NULL). |
| **Single-owner eligibility predicates (R1 N5)** | **Mostly resolved** | Added `comp_class_is_plain_heap_obj()` (shared by `CtorPlan.direct_new`, `lir_supported_repr`, and `lir_lower_method`), `ScopeAbi.plain_positional` (deleting `lir_scope_plain_params`), `cplan_is_plain_direct()`, and `LIR_MAX_C_NAME_LEN`. Remaining method-gate flags (`yields`, `env_host`, etc.) stay explicit until those families lower. |
| **v3 real-program bugs (R2 §6)** | **Resolved** | (1) `CplanVisRefusal.protected_guard` / `vis_guarded` populated in `cplan_call_vis()` so protected runtime self checks (`protected_call_self_below_owner_paths.rb`) are honored; (2) integer binops/unops decline wide/promoted results (`kernel_conv_protocol.rb` `1 << 70`); (3) `cplan_call_name()` propagates written selectors (`first`/`last`/`at`/`append`) into `LIR_ARRAY_GET`/`LIR_ARRAY_PUSH`/`LIR_CALL_OP` (`nil_receiver_called_names.rb`). |
| **Synthetic verifier holes (R2 §6)** | **Resolved** | `lir_verify()` rejects `LIR_CONST_NIL` with `non_null = 1`, ordered String comparisons, extra `LIR_CALL_OP` operands, non-scalar `BP_*_LEN`/`EMPTY` dsts, and `jmp bb0`. All 10 graph tests + `bop_check_contracts()` run under `--check-lir-verify`. |
| **Dominators, sparse liveness, home reuse & static literals (R1 D3, R2 §7)** | **Resolved** | Cooper–Harvey–Kennedy dominators; compiler-free `lir_compute_gc_roots(LirFunc *)` with lazy nonempty `live_in` bitsets; `LIR_CONST_NIL` and static frozen `LIR_CONST_STR` (`(&_fzl_*_o.s)`) excluded from GC roots and write barriers (`SP_GC_STORE_STATIC`); return-only join folding in `lir_simplify_cfg()`; intra-block physical home reuse drops 8k-String frame roots **16,001 → 2**. |
| **Ambient state (R1 A6/N8)** | **Resolved** | `LirEmitCtx.next_tmp` replaces `g_tmp`; `SP_UNREACHABLE()` used; `g_lir_dump_buf` removed in favor of a function-local `Buf` in `codegen_program()`. |
| **Compiler-free IR core link test (R2 §2)** | **Open** | `lir_compute_gc_roots(LirFunc *)` is already compiler-free; `lir_verify()` and `lir_emit_c()` still read `Compiler *` for callee signatures, slot names, and `emit_loop_polls`. Freezing method-local descriptors into `LirFunc` and adding a compiler-free link test is next. |
| **Exceptions (R1 D1)** | **Open** | Design specified in Section 5.1; `rescue`/`ensure` remain on legacy until per-instruction `invoke` edges, `volatile` live-ins, and root-stack cutback are implemented. |
| **Iterators & fusion (R1 D5)** | **Open** | Requires extracting `IterPlan`/`FoldPlan` into Layer 1 before lowering block-taking iterators. |
| **Full-suite & Optcarrot cutover gates (R1 D6)** | **Open** | Wall-clock and corpus measurements on v4 are in Section 7; full `make test` + `test/ruby_spec` 4-lane parity, Optcarrot callgrind, and `make scale-test` remain cutover gates before changing defaults. |

---

## 3. Pipeline Placement & Layer Boundary

```text
Prism AST -> NodeTable -> Analyze (Layer 1: Repr, ScopeAbi, HolderRef, CallPlan, BuiltinOp)
                              │
                              ▼  (--lir / --dump-lir / --lir-trace on emit_method)
                        lir_lower_method()     [src/lir_lower.c]
                              │
                              ▼
                        lir_simplify_cfg()     [src/lir.c]  (jump-thread, return-join fold, compact)
                              │
                              ▼
                        lir_verify()           [src/lir.c]  (CHK idom, SSA, roles, ABIs — FATAL)
                              │
                              ▼
                        lir_compute_gc_roots() [src/lir.c]  (compiler-free alias + sparse managed liveness)
                              │
                              ▼
                        lir_emit_c()           [src/lir_emit.c] (pure C inline, home reuse, parallel copies)
```

- `src/lir*.c` **never** runs type inference, **never** mutates `LocalVar`/`Scope`/`ClassInfo` types, **never** touches `g_pre` or `g_tmp`, **never** scrapes C template strings, and **never** emits GNU statement expressions `({ ... })`.
- Unsupported Ruby constructs decline cleanly (`reason=...`); an invalid lowered graph aborts compilation fatally in `lir_verify()`.

---

## 4. IR Data Model (`src/lir.h`)

### 4.1 Strict-SSA Virtual Values (`LirVal`) & Slots (`LirSlot`)

Every virtual value `v0, v1, ...` has at most one definition (block parameter or `in->dst`). `LIR_LOAD_SLOT` and `LIR_STORE_SLOT` carry an integer-indexed `LirSlot` populated once from `holder_of_node()` (`kind`, `is_opt`, `cid`, `idx`, `ty`).

### 4.2 Orthogonal 29-Opcode Instruction Set

| Category | Opcodes |
|---|---|
| Constants (6) | `CONST_INT`, `CONST_FLOAT`, `CONST_BOOL`, `CONST_NIL`, `CONST_STR` (static `&_fzl_*_o.s` when frozen), `CONST_SYM` |
| Self & Slots (3) | `LOAD_SELF`, `LOAD_SLOT`, `STORE_SLOT` |
| Primitives (2) | `BINOP` (`add..shr`, non-GC), `UNOP` (`neg`, `not`, `bnot`) |
| Coercions & Predicates (7) | `BOX`, `UNBOX`, `INT_TO_FLOAT`, `OPT_WRAP`, `OPT_UNWRAP`, `IS_NIL`, `TRUTHY` |
| Containers (7) | `ARRAY_ALLOC`, `ARRAY_GET`, `ARRAY_SET`, `ARRAY_PUSH` (shared `emit_array_push_call`), `HASH_ALLOC`, `HASH_GET`, `HASH_SET` |
| Calls & Safepoints (4) | `CALL_DIRECT` (incl. `SA_SELF_NIL`), `CALL_OP` (`const BuiltinOp *row`), `OBJ_NEW`, `LOOP_POLL` |

### 4.3 Verification, Sparse Liveness & Physical Home Reuse

- **Verification (`lir_verify`):** RPO + Cooper–Harvey–Kennedy immediate dominators; entry invariants (`bb0` has 0 params and 0 incoming edges); single-def SSA; strict dominance; slot bounds; exact operand counts/roles/Reprs per opcode and `BopPrim`; `ArrayPushPlan` verification on `LIR_ARRAY_PUSH`; distinct `SWITCH` keys; edge arity & Repr compatibility.
- **Rooting (`lir_compute_gc_roots`):** compiler-free; excludes `LIR_CONST_NIL` and static frozen `LIR_CONST_STR`; allocates `live_in[bi]` lazily only for blocks with nonempty live-in sets and recomputes `live_out` on demand; protects caller-owned operands via `BuiltinOp.eff_flags` (`BOP_EFF_PROTECT_RECV`/`ARG0`), `CALL_DIRECT`, `OBJ_NEW`, and container mutators.
- **Physical home reuse (`lir_plan_inlining`):** instruction-defined rooted values whose uses stay within their defining block reuse physical `_ltN` homes across blocks (matched by exact `(gc_kind, as_ty, kind)`), bounding frame pointer count to max concurrent intra-block demand instead of `O(statements)`.

---

## 5. Design Gaps to Close Before Broad Rollout

### 5.1 Exceptions (`D1`)
Per-block `unwind_bb` is insufficient for `setjmp`/`longjmp` (`sp_exc_stack`). Before `rescue`/`ensure` lower natively:
1. Split blocks at may-raise instructions inside protected regions (`invoke`-style `(normal_edge, unwind_edge)`), defining the instruction's result only on `normal_edge`.
2. Emit `volatile` (or frame-pinned) storage for values live-in at handlers and slots written inside protected regions, including reused homes.
3. Restore GC root depth on exceptional edges and preserve pending `return`/`break`/`next` exits across `ensure`.
4. Verify that every may-raise instruction inside a protected region carries an explicit exceptional edge.

### 5.2 Remaining Contracts & Core Isolation
- Freeze method-local callee signatures, slot names, and poll descriptors into `LirFunc` and add a link test excluding compiler/AST/legacy objects.
- Extract `IterPlan`/`FoldPlan` into Layer 1 (`D5`) before lowering iterators.
- Lift the top method-level blockers measured on the 300-program sample (`entry-abi`, `class-kind`, `call-block`, polymorphic dispatch `SWITCH_CLASS`, captured cells).

---

## 6. Migration Decision: Path A (Whole-Method Opt-In + Layer 1 Consolidation)

Both rounds of reviews evaluated **Path A** (whole-method opt-in) against **Path B** (`LIR_OPAQUE` subtree escape):

- **Path B (`opaque-v3.patch` on 1,559 entries):** lifted reported LIR entries from **464 → 1,275**, adding **0** fully native bodies (596 mixed + 215 escape-only, 1,578 escapes). Crucially, Path B does **not** allow early legacy deletion: top-level scripts, blocks, wrappers, the 48% of methods behind method-level gates, and any inner expression wrapped in an outer opaque call (`puts((a << 1).length)`, `puts(saved(a))`) all continue invoking legacy `emit_expr` recursively.
- **Path A + Layer 1 consolidation (`Array#push`/`<<`/`append`, now landed on this branch):** moving single-value push eligibility (`cplan_array_push`), payload adaptation (`repr_array_push`), and runtime-call formatting (`emit_array_push_call`) into Layer 1 deleted **121 net lines from `src/codegen_call_array.c` + `src/codegen_stmt.c`**, removed `BOPE_ARRAY_PUSH` and `emit_op_array_push` completely, and deleted 2 `tools/entry_names.allow` rows — immediately, without coupling LIR to `g_pre` or AST emission.

**Committed strategy (Path A):**
1. Land shared Layer 1 contracts and unified row formatters as standalone PRs on `master` (deleting duplicated legacy emitter logic in the same PR).
2. Keep LIR whole-method opt-in (`--lir`) with zero AST-emitter callbacks and a clean compiler-free core boundary.
3. Lift method-level gates (`entry-abi`, `class-kind`, polymorphic dispatch, iterators via `IterPlan`, closures, D1 exceptions) in measured order.
4. Retire legacy emitters per family once all callers (including top-level, blocks, and wrappers) migrate and pass the acceptance gate.

---

## 7. Acceptance Gate (`#7100` Proposal / D6) & Measured v4 Numbers

Because Layer 2 changes generated C by design, every cutover milestone replaces `#7100` Layer 1's byte-identical C rule with a **4-part acceptance gate**:
1. **Correctness & warnings:** 100% identical outputs vs Ruby 4.0.10 across `make test` and `test/ruby_spec` in plain, `SPINEL_GC_STRESS=1`, `SPINEL_GC_STRESS=2`, and `SPINEL_GC_VERIFY=1`; `--check-lir-verify` pass; zero `lir_verify()` failures; zero C compiler warnings.
2. **Runtime cost:** callgrind instruction counts and wall-clock runtime no worse on `optcarrot` and `benchmark/`.
3. **Compile time & memory:** `scale-test` within 0.05 of baseline (same unit/baseline variance reported) and bounded RSS / frame pointer count on large-CFG stress probes.
4. **Net code deletion:** C diff explained per family, with superseded legacy logic deleted in the same PR.

### 7.1 Prototype Footprint (`v4`, rebased on `5e46f98322`)

| File | LOC | Responsibility |
|---|---:|---|
| `src/lir.h` | 220 | Strict-SSA IR types, tagged `LirInst.u`, `LirSlot`, 29 atomic `LirOp`s, `LIR_CALL_OP` (`const BuiltinOp *`) |
| `src/lir.c` | 1,635 | Constructors, `lir_simplify_cfg()` (with return-join folding), CHK dominators, strict `lir_verify()` + 10 self-tests + `bop_check_contracts()`, compiler-free sparse `lir_compute_gc_roots()`, `--dump-lir` |
| `src/lir_lower.c` | 1,704 | AST -> LIR lowering consuming Layer 1 contracts (`sp_streq`: **42 → 0**, zero second table, fatal `lir_verify()`) |
| `src/lir_emit.c` | 915 | Linear LIR -> C emitter (shared `emit_array_push_call` & `bop_emit_zero_template`, static `&_fzl_*_o.s`, intra-block home reuse, parallel copies) |
| **Total LIR** | **4,474** | Plus Layer 1 consolidation (`codegen_call_array.c` **−64 net**, `codegen_stmt.c` **−57 net**, `entry_names.allow` **−2**) |

### 7.2 Verification, Corpus Parity & Benchmark Measurements (`v4`)

| Workload / Check | Scope | Result |
|---|---|---|
| **300-program random `test/` corpus** (`sample-300.txt`, seed 7) | 287 runnable + 13 both-refused (**734** methods lowered) | **287 / 287 identical** in plain **and** `SPINEL_GC_STRESS=2 SPINEL_GC_VERIFY=1`; **0** compile/verifier failures |
| **Round 2 real-program bug regressions** | `protected_call_self_below_owner_paths.rb`, `kernel_conv_protocol.rb`, `nil_receiver_called_names.rb`, Review 2 `array_push.rb` (`family`/`dispatch`/`reopen`), Review 1 `nb.rb`/`q3.rb` | **All PASS** in plain and `SPINEL_GC_STRESS=2 SPINEL_GC_VERIFY=1` |
| **Repo invariant checks** | `make infer-test` (all 3 shards), `entry-names-check` (81 sites), `bop-arity-check-test` (1,260 rows), `ty-setter-check`, `--check-lir-verify` (10 graph tests + `bop_check_contracts`) | **All PASS** |
| **8,000 managed String updates (`str8000`)** | Compile-only (`-S`), macOS `/usr/bin/time -l` | Legacy: `0.87s`, `122.5 MiB`, `2` roots · v3: `197.7 MiB`, `16,001` roots, `7.76 MB` C · **v4: `0.86s`, `145.8 MiB`, `2` roots, `4.18 MB` C** |

**Benchmark wall-clock comparison (5-run median, idle CPU, identical output on all 6):**

| Benchmark | Lowered methods | Legacy | LIR v4 | Ratio | C lines (leg -> v4) | `SP_GC_ROOT` (leg -> v4) |
|---|---:|---:|---:|---:|---:|---:|
| `bm_ao_render.rb` | 33 / 39 | 103.1 ms | **97.9 ms** | **0.949x** | 2,270 -> 2,952 | 60 -> **46** |
| `bm_binary_trees.rb` (`14`) | 2 / 3 | 69.4 ms | **60.9 ms** | **0.877x** | 798 -> 834 | 13 -> **12** |
| `bm_fib.rb` | 1 / 1 | 30.8 ms | **28.9 ms** | **0.940x** | 140 -> 156 | 0 -> 0 |
| `bm_ackermann.rb` | 1 / 1 | 56.1 ms | **51.4 ms** | **0.916x** | 102 -> 134 | 0 -> 0 |
| `bm_gcbench.rb` | 3 / 6 | 263.2 ms | **249.8 ms** | **0.949x** | 565 -> 637 | 16 -> 16 |
| `bm_point_in_polygon.rb` | 3 / 6 | 50.2 ms | **48.7 ms** | **0.971x** | 1,069 -> 1,315 | 10 -> 10 |

*(Still required before changing defaults: Optcarrot callgrind, `make scale-test`, and full `make test` + `test/ruby_spec` 4-lane runs.)*
