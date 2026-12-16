# Design & Prototype: `#7100` Layer 2 — Strict-SSA Typed CFG LIR (v3)

This document specifies the **Layer 2** low-level intermediate representation (LIR) for Spinel (`#7100`), revised after two independent architectural and empirical reviews (`filing/lir-review/REVIEW.md` and `spinel-lir-contracts`), alongside the updated opt-in prototype (`--lir`, `--dump-lir`, `--lir-trace`, `--check-lir-verify`) in `src/lir.h`, `src/lir.c`, `src/lir_lower.c`, and `src/lir_emit.c`.

---

## 1. Context: What Layer 1 Solved — and What AST Emission Still Cannot Solve

Layer 1 (`#7100`) and `#11391` settled Spinel's representation, slot, and calling-convention contracts (`Repr`, `ScopeAbi`, `HolderRef`, `CallPlan`, `BuiltinOp`, `IterRow`). Yet direct AST-to-C emission continues to accumulate structural debt because it prints nested C expressions while hoisting side effects into `g_pre`, stuffing branches into GNU statement expressions `({ ... })`, and scattering manual `SP_GC_ROOT*` calls by local heuristics:

| Metric | Dec 10 (`763c6ca16a`) | Branch base (`22bbad11dc`) | Status |
|---|---:|---:|---|
| `cg_dual_face_h` / `cg_holder_bypass` / `cg_type_mut` | 216 / 90 / 9 | **0 / 0 / 0** | Solved in Layer 1 (`#11391`, `holder.c`, `repr.c`) |
| `cg_infer_calls` / `cg_comp_ntype` | 2 / 1 | **2 / 1** (0 / 0 in open PR `#15684`) | Closing on `master` |
| `src/codegen*.c` total LOC | 207,536 | **212,744 (+5,208)** | Still growing |
| `g_pre` occurrences across `src/codegen*.[ch]` | 4,668 | **4,751 (+83)** | Still growing |
| `cg_gc_root` manual `SP_GC_ROOT*` sites (ceiling 1,886) | 1,901 | **1,977 (+76)** | +91 over KPI ceiling |
| `src_big_funcs` C functions > 1,000 LOC (ceiling 8) | 6 | **9 (+3)** | +1 over KPI ceiling |

AST emission also causes real semantic bugs when evaluation order and storage identity are conflated — for example, Review 2's receiver-order bug on unmodified `master`:

```ruby
def saved(a)
  s = a[0]
  s + (s = a[1]; replace(a))   # Ruby 4.0.10 & LIR: "old!" | legacy Spinel: "other!"
end
```

Because LIR evaluates `s` into a distinct SSA value before lowering the argument and roots it across the intervening GC, LIR produces `"old!"` automatically in both plain and `SPINEL_GC_STRESS=2` lanes.

Layer 2 inserts a flat, typed, strict-SSA CFG between Layer 1 and C emission so that:
1. **Evaluation order is structural:** linear 3-address instructions in explicit basic blocks — zero `g_pre` hoisting, zero GNU statement expressions `({ ... })`.
2. **Control-flow merges are strict SSA:** block parameters (`bbK(vN: repr)` / `jmp bbK(vM)`) — zero mutable merge temps and zero `LIR_MOV`.
3. **Storage identity is explicit:** mutable locals, ivars, and globals remain memory slots (`LIR_LOAD_SLOT` / `LIR_STORE_SLOT` via `HolderRef`) until legacy retirement, keeping value identity (`saved`, `(copy = i).abs`) cleanly separated from slot mutation and allowing LIR and legacy code to share identical `lv_*`/`iv_*`/`gv_*` storage.
4. **GC rooting is a single mechanical pass:** backward CFG liveness over GC-managed values plus explicit callee/op operand-protection flags replaces 1,977 manual root sites with one auditable algorithm.
5. **One owner per decision:** Layer 1 owns Ruby dispatch, nil behavior, constructor plans, builtin tables, and representations; Layer 2 consumes those contracts directly without re-deciding method names, overrides, or layouts.
6. **Verification is strict and fatal:** `lir_verify()` checks single-def SSA, Cooper-Harvey-Kennedy dominance, operand roles/arities/Reprs, slot bounds, and target ABIs, and aborts on invalid graphs instead of silently falling back.

---

## 2. What Changed in v3 (Addressing Both Independent Reviews)

Two independent reviews of v2.2 (`0e92784e72`) validated the IR core (typed SSA with block parameters, memory slots, explicit CFG, verifier, backward-liveness rooting, parallel copies, atomic container allocation) and identified concrete architectural, correctness, and scalability issues. Every one of them is resolved in v3:

| Finding | v2.2 (`0e92784e72`) | v3 (current branch) |
|---|---|---|
| **Second builtin table & name chains (R1 A1/A2, R2 §1)** | `lir_builtins[]` + `LirBuiltin` enum + `lir_binop_of_name` + 42 `sp_streq` + `bop_find_simple_zero()` scraping C templates (`strstr("({")`, `"sp_raise_"`) | **Deleted.** Single `LIR_CALL_OP` carrying `const BuiltinOp *row` with explicit `BopPrim` and `lir_flags` (`BOP_LIR_NO_GC`, `BOP_LIR_PROTECT_RECV`, `BOP_LIR_PROTECT_ARG0`, `BOP_LIR_RECV_CSTR`) on `bop_rows[]`. `sp_streq` in `src/lir_lower.c` dropped **42 → 7** (across 5 lines). `Array#<<` dispatches via `BP_ARR_PUSH` with zero shift collision. |
| **Repr field stripping (R1 A3)** | `lir_make_repr` / `lir_canonical_rk` rebuilt `Repr` from `TyKind` at 53 call sites, dropping `may_nil`/`opt_producer`/`big` | **Deleted.** LIR consumes settled Layer 1 `Repr`s directly. |
| **Layer 1 boundary leaks (R1 A5)** | `cplan_direct_new` re-listed class exclusions; `gvar_runtime_owned` declared in `holder.h` and called via 256-byte `$g` buffer | `CtorPlan.direct_new` computed once in `cplan_ctor()`; `HolderRef.runtime_owned` populated in `holder.c`; `gvar_runtime_owned` moved to `builtin_names.c`. (`repr_of_holder` `HK_GVAR -> RK_OPT` already filed as PR `#15681`.) |
| **`break`/`next` in inner loop condition (R2 §1)** | Inner loop pushed *after* lowering predicate, binding jumps to outer loop | Loop header/body/exit registered **before** lowering predicate or body. Both probes match Ruby 4.0.10 (`4`, `[4, 4]`). |
| **`NilClass#*` dispatch on nilable receivers (R2 §1)** | 17-name hardcoded list; trapped with `sp_nil_recv` on program-defined `NilClass#length`/`NilClass#abs` | Shared Layer 1 `cplan_nil_lookup()` + `cplan_has_method_missing()` consulted before builtin dispatch; emits `IS_NIL` branch -> `LIR_CALL_DIRECT` (`SA_SELF_NIL`) for public 0-arg `NilClass` methods and declines unsupported routes cleanly. Both probes match Ruby 4.0.10 (`1, 90` and `100, 5`). |
| **Verifier holes & silent fallback (R1 D4, R2 §1)** | Accepted int-as-array-receiver and slot `-1`; verifier failure fell back silently to legacy | `lir_verify()` checks operand roles, exact Reprs, slot bounds, array receivers, `CALL_DIRECT` ABIs (`SA_SELF_NIL`), and `CALL_OP` primitives; **aborts fatally** on failure under `--lir`; backed by `--check-lir-verify` negative/positive self-tests. |
| **Quadratic dominators & 192 MiB empty-liveness RSS (R1 D3, R2 §1)** | O(blocks²) dense dominator bitsets; dense `nblocks × nvals` liveness even with 0 GC-managed values (349 MiB RSS on 8k branches) | **Cooper-Harvey-Kennedy** immediate dominators over RPO; **managed-only** dense liveness indexing (0 bytes allocated when `nmanaged == 0`) + `__builtin_ctzll` set-bit scan. 8k-branch peak RSS dropped **~349 MiB → 128.7 MiB** (vs 111.4 MiB legacy). |
| **Hardcoded GC operand survival (R1 D2)** | `CALL_DIRECT` and `OBJ_NEW` opcodes hardcoded in liveness | Driven by `BuiltinOp.lir_flags` (`BOP_LIR_PROTECT_RECV` / `BOP_LIR_PROTECT_ARG0`), `ScopeAbi`, and `OBJ_NEW`. |
| **Ambient state & compat (R1 A6)** | Global `g_tmp` counter; raw `__builtin_unreachable()` | Function-scoped `LirEmitCtx.next_tmp` (`_ltN`); `SP_UNREACHABLE()`. |
| **Committed-path observability (R2 §1)** | Separate `lir_dump_program` pass could disagree with committed emission | `--dump-lir` and `--lir-trace` run on the actual `emit_method` path reporting `backend=lir\|legacy\|shadow` and first refusal `reason=`. |

---

## 3. Pipeline Placement & Layer Boundary

```text
Prism AST -> NodeTable -> Analyze (Layer 1: Repr, ScopeAbi, HolderRef, CallPlan, BuiltinOp)
                              │
                              ▼  (--lir / --dump-lir / --lir-trace on emit_method)
                        lir_lower_method()     [src/lir_lower.c]
                              │
                              ▼
                        lir_simplify_cfg()     [src/lir.c]  (jump-thread + compact)
                              │
                              ▼
                        lir_verify()           [src/lir.c]  (CHK idom, SSA, roles, ABIs — FATAL)
                              │
                              ▼
                        lir_compute_gc_roots() [src/lir.c]  (O(1) alias + managed-only liveness)
                              │
                              ▼
                        lir_emit_c()           [src/lir_emit.c] (pure C inline + parallel copies)
```

**Hard architectural boundary:**
- `src/lir*.c` **consumes** settled Layer 1 contracts: `repr_of()`, `repr_of_slot()`, `repr_scope_abi()`, `holder_of_node()` (with `runtime_owned` and `RK_OPT`), `cplan_user()`, `cplan_direct_new()` (`CtorPlan.direct_new`), `cplan_nil_lookup()`, `cplan_builtin_op_row()`, `BuiltinOp.prim`/`lir_flags`, and `emit_boxed_repr()`/`emit_unbox_repr()`.
- `src/lir*.c` **never** runs type inference, **never** mutates `LocalVar`/`Scope`/`ClassInfo` types, **never** touches `g_pre` or `g_tmp`, **never** scrapes C template strings, and **never** emits GNU statement expressions `({ ... })`.
- Unsupported Ruby constructs decline cleanly with a structured reason (`reason=...`) and fall back to legacy emission during incremental rollout; an **invalid graph** is a compiler bug and aborts immediately in `lir_verify()`.

---

## 4. IR Data Model (`src/lir.h`)

### 4.1 Strict-SSA Virtual Values (`LirVal`) & Slots (`LirSlot`)

Every virtual value `v0, v1, ...` has at most one definition (either a block parameter or `in->dst`):

```c
typedef struct {
  int id;
  Repr repr;                  /* settled Layer 1 Repr (never reconstructed from TyKind) */
  unsigned char gc_kind;      /* LIR_GC_NONE | PTR | RBVAL | SRANGE | VOBJ */
  unsigned char needs_root;   /* computed by lir_compute_gc_roots() */
  unsigned char non_null;     /* 1: proved non-NULL pointer (fresh alloc / self) */
  unsigned char alias_kind;   /* LIR_ALIAS_NONE | SELF | LOCAL */
  int alias_slot;             /* LIR_ALIAS_LOCAL: index in fn->scope->locals */
} LirVal;
```

`LIR_LOAD_SLOT` and `LIR_STORE_SLOT` carry an integer-indexed `LirSlot` populated once from `holder_of_node()` (`kind`, `is_opt`, `cid`, `idx`, `ty`) — zero string comparisons in analysis or emission.

### 4.2 Orthogonal 28-Opcode Instruction Set

All core IR operations fit in 28 atomic opcodes with **zero** `LIR_MOV`, **zero** `LIR_NOP`, **zero** compound macro-ops, and a tagged `LirInst.u` union payload:

| Category | Opcodes |
|---|---|
| Constants (6) | `CONST_INT`, `CONST_FLOAT`, `CONST_BOOL`, `CONST_NIL`, `CONST_STR`, `CONST_SYM` |
| Self & Slots (3) | `LOAD_SELF`, `LOAD_SLOT`, `STORE_SLOT` |
| Primitives (2) | `BINOP` (`add..shr`, non-GC / non-allocating), `UNOP` (`neg`, `not`, `bnot`) |
| Coercions & Predicates (7) | `BOX`, `UNBOX`, `INT_TO_FLOAT`, `OPT_WRAP`, `OPT_UNWRAP`, `IS_NIL`, `TRUTHY` |
| Containers (6) | `ARRAY_ALLOC`, `ARRAY_GET`, `ARRAY_SET`, `HASH_ALLOC`, `HASH_GET`, `HASH_SET` |
| Calls & Safepoints (4) | `CALL_DIRECT` (incl. `SA_SELF_NIL`), `CALL_OP` (`const BuiltinOp *row`), `OBJ_NEW`, `LOOP_POLL` |

Array and hash literals lower left-to-right to atomic `ARRAY_ALLOC` + `CALL_OP(BP_ARR_PUSH)` and `HASH_ALLOC` + `HASH_SET`, so backward liveness roots containers and pending elements automatically without macro-op carve-outs.

### 4.3 Explicit CFG, Verification, Rooting & Parallel Copies

- **CFG terminators:** `JMP(edge)`, `BRANCH(cond, edge, else_edge)`, `SWITCH(cond, cases[], default_edge)`, `RET(val)`, `RET_VOID`, `UNREACHABLE`.
- **Verification (`lir_verify`):** computes RPO and **Cooper-Harvey-Kennedy** immediate dominators, checks entry invariants (`bb0` has 0 params and 0 incoming edges), single-def SSA, strict dominance on every reachable operand, exact slot bounds (`HK_LOCAL`/`HK_IVAR`/`HK_GVAR`), operand roles/Reprs per opcode (including `ARRAY_GET`/`SET`, `CALL_DIRECT` callee `ScopeAbi`, `CALL_OP` `BopPrim` contracts), distinct `SWITCH` keys, and edge-to-param arity & Repr compatibility.
- **Rooting (`lir_compute_gc_roots`):**
  1. `O(1)` read-only local aliasing (`!written[slot.idx]` across the function -> emit `lv_<name>` directly; any written local materializes loads into SSA temps, preserving slot-vs-value separation on `saved_recv`).
  2. Dense numbering over GC-managed non-aliased values only (`nmanaged == 0` skips all bitset allocation).
  3. Exact backward fixed point over block parameters: `edge_live = (live_in[tb] \ tb.params) ∪ e.args`.
  4. Backward walk per block with `__builtin_ctzll` set-bit iteration across safepoints (`lir_inst_may_gc` reads `BuiltinOp.lir_flags & BOP_LIR_NO_GC`), plus operand-survival protection driven by `BOP_LIR_PROTECT_RECV` / `BOP_LIR_PROTECT_ARG0`, `ScopeAbi` (caller-owned `self` & args on `CALL_DIRECT`), and `OBJ_NEW`.
  5. Note: computed roots are currently hoisted and rooted for the whole function frame (conservative frame lifetime, not per-point push/pop).
- **Parallel-copy edge lowering (`emit_lir_edge_args`):** cycle-safe topological emission breaking cycles via function-scoped scratch temps `_ltN` from `LirEmitCtx.next_tmp`.

---

## 5. Layer 1 Prerequisites (Standalone PRs Before Broad Migration)

Both reviews converge on the same prerequisite discipline: **fix Layer 1 gaps underneath first, in small PRs with unchanged legacy C output**, before expanding LIR coverage across families:

1. **Complete `Repr.may_nil` for `TY_STRING` and `TY_SYMBOL` scalars (Review 1 A7):**
   - Currently `repr_of(s.itself)` can report `TY_SYMBOL, RK_SCALAR, may_nil=0` even when `s` is nil on one path (legacy codegen papers over this by checking separate nil facts; LIR v3 currently retains `LirVal.non_null` as a guard).
   - Fix `may_nil` completeness in Layer 1 (`repr.c`), verified by `--repr-check`, then restrict `LirVal.non_null` strictly to "proved non-NULL pointer optimization".
2. **Fix receiver evaluation order on `master` (Review 2 §3):**
   - Land the standalone fix for `s = a[0]; s + (s = a[1]; replace(a))` on legacy codegen so unmodified Spinel matches Ruby 4.0.10 before differential comparison.
3. **Land this branch's Layer 1 contract cleanups independently (Review 1 A5, Review 2 §5):**
   - PR `#15681` (`repr_of_holder` `HK_GVAR -> RK_OPT`) and PR `#15684` (`cg_infer_calls`/`cg_comp_ntype -> 0`) are already open.
   - Follow with small PRs for `CtorPlan.direct_new`, `HolderRef.runtime_owned` + `gvar_runtime_owned` in `builtin_names.c`, and shared `cplan_nil_lookup()`.
4. **Per-site `BuiltinOp` record & remaining rows (Review 1 A1/A2):**
   - Record the bound `const BuiltinOp *` once per call site (`cplan_builtin_site`) and complete `BopPrim` / `lir_flags` tagging for remaining builtin families (checked by `bop-arity-check-test` and a traits-style verifier).
5. **Lift iterator & fusion plans into Layer 1 (Review 1 D5):**
   - Extract `IterPlan` / `FoldPlan` from `codegen_iter.c` / `codegen_fold.c` into Layer 1 before lowering block-taking iterators so LIR consumes plans rather than re-implementing loop fusion.
6. **Decouple IR verification & emission from `Compiler *` (Review 2 §2):**
   - Copy method-local slot/signature/name descriptors into `LirFunc` (as demonstrated in `spinel-lir-contracts`'s `body_plan` + `lir_check` + `lir_print`) so verifier, liveness, and C printer run completely free of `Compiler *` and `NodeTable *`.

---

## 6. Design Gaps to Close Before Phase 2

### 6.1 Exceptions (`D1`): `invoke`-Style Edges, `volatile` Live-Ins & Root-Stack Cutback

A per-block `unwind_bb` is **insufficient** for Spinel's `setjmp`/`longjmp` exception runtime (`sp_exc_stack`), because raises occur per instruction and C `longjmp` invalidates non-`volatile` locals modified after `setjmp`. Before `rescue` / `ensure` lower natively:
1. **Split blocks at may-raise operations inside protected regions (`invoke`-style):** every may-raise instruction in a guarded region terminates its block with an explicit `(normal_edge, unwind_edge)`. Its destination value is defined only on `normal_edge`.
2. **Model `volatile` requirements from liveness:** every SSA value live-in at an exception handler, plus every memory slot written inside the protected region, is emitted `volatile` (or held in a root-frame slot).
3. **Restore GC root depth & preserve pending exits:** exceptional edges cut the GC root stack back to the handler's frame depth and preserve pending `return`/`break`/`next` exits across `ensure`.
4. **Verify:** `lir_verify()` rejects any may-raise instruction inside a protected region that lacks an explicit exceptional edge.

### 6.2 Polymorphic Dispatch, Closures & Frame Planner

- **Polymorphic dispatch (`CP_SWITCH` / `CP_PER_ARM`):** lower to a `SWITCH_CLASS` terminator with per-class arm blocks sharing Layer 1 `CallPlan`, rather than duplicating dispatch trees.
- **Closures & remaining storage:** add captured cell loads/stores (`LIR_LOAD_CELL` / `LIR_STORE_CELL`), `HK_CVAR`/`HK_CONST`, and instance `self` / hidden args / callable versions via `ScopeAbi` (Review 2 §5 noted receiver ABI is the #1 blocker on multi-statement methods: 202 of 589 entries).
- **Whole-frame root planner:** once inputs, locals, and temporaries are all planned by LIR, retire text-based root discovery and elision in `codegen.c`.

---

## 7. Migration Strategy: Reconciling Pure Opt-In vs `LIR_OPAQUE`

Both reviews highlight the same central risk: **never maintain two full backends indefinitely**. Two concrete migration paths have been empirically proven; they share 100% of the Layer 1 prerequisites, IR core, verifier, liveness, and D1 exception design:

### Path A — Pure Whole-Method Opt-In (This Branch & Review 2)
- LIR remains completely free of AST emitter hooks; verified LIR callers invoke legacy callees through shared `ScopeAbi`.
- Coverage expands by lifting top method-level blockers in measured order (instance `self` -> polymorphic dispatch -> iterators via `IterPlan` -> closures -> D1 exceptions).
- Legacy emission for a family is deleted once full-suite parity and performance gates pass for all callers of that family.
- **Pros:** zero coupling between LIR and `g_pre`/AST codegen; clean `Compiler`-free IR boundary from day one.
- **Cons:** `codegen*.c` shrinks later in the rollout; methods mixing one unsupported expression with supported code stay on legacy until that expression lowers natively.

### Path B — `LIR_OPAQUE` Subtree Escape (Proven in Review 1's `opaque-escape.patch`)
- Every eligible method enters LIR immediately. Any unsupported subtree without non-local control transfers (`return`/`break`/`next`/`redo`/`retry`/`yield`, checked by `nt_subtree_has_any_kind`) lowers to a single safepoint instruction `LIR_OPAQUE` asking the AST emitter for one canonical representation (`emit_boxed`) inside a captured `cg_pre_capture` buffer.
- Read-only local aliasing is disabled when a function contains an opaque instruction (or counts writes inside opaque subtrees); LIR roots its own values live across `LIR_OPAQUE`.
- **Proven result:** +107 lines on this branch lifted 300-program sample coverage from **737 → 1,524 methods** (across 147 programs) at **300/300 identical** in plain and `SPINEL_GC_STRESS=2`, and `bm_ao_render` from **33 → 39 / 47 methods** (byte-identical across all 3 GC lanes).
- **Pros:** enables `#7100`'s "one family per PR, delete legacy code in the same PR" discipline so `codegen*.c` shrinks monotonically from PR #1; `LIR_OPAQUE` and `g_pre` are deleted together on the final PR.
- **Cons:** requires A7 (`may_nil` completeness) first, temporarily couples `lir_emit.c` to `emit_boxed`/`emit_stmt`, and needs callgrind/C-size measurement on opaque-heavy methods before adoption.

**Recommendation:** Land Section 5's Layer 1 PRs and the LIR core + fatal verifier (emitting nothing by default) first, then choose Path A vs Path B with Matz before opening Phase 1 family PRs.

---

## 8. Acceptance Gate (`#7100` Proposal / D6) & Measured v3 Numbers

Matz closed `#7100` Layer 1 noting that Layer 2 changes generated C by design and therefore requires a new proposal backed by hard numbers. Because byte-identical C cannot be the safety net for Layer 2, every Phase 1+ family cutover PR must satisfy this **4-part acceptance gate**:

1. **Correctness & warnings:** 100% identical outputs vs Ruby 4.0.10 / legacy across `make test` and `test/ruby_spec` in all 4 lanes (plain, `SPINEL_GC_STRESS=1`, `SPINEL_GC_STRESS=2`, `SPINEL_GC_VERIFY=1`), `--check-lir-verify` pass, zero `lir_verify()` failures, and zero C compiler warnings.
2. **Runtime cost:** callgrind instruction counts and wall-clock runtime no worse on `optcarrot` and the benchmark suite.
3. **Compile time & memory:** `scale-test` within 0.05 of baseline and peak RSS bounded on large-CFG stress probes.
4. **Net code deletion:** C diff explained per family, with the replaced legacy AST emitter path deleted upon cutover.

### 8.1 Prototype Footprint (`v3`)

| File | LOC | Responsibility |
|---|---:|---|
| `src/lir.h` | 218 | Strict-SSA IR types, tagged `LirInst.u`, `LirSlot`, 28 atomic `LirOp`s, `LIR_CALL_OP` (`const BuiltinOp *`) |
| `src/lir.c` | 1,510 | Constructors, `lir_simplify_cfg()`, CHK dominators, strict role/ABI/holder `lir_verify()` + `--check-lir-verify` self-tests, managed-only liveness & operand-protection rooting, `--dump-lir` |
| `src/lir_lower.c` | 1,709 | AST -> LIR lowering consuming Layer 1 contracts (`sp_streq` reduced **42 → 7**, zero second builtin table, zero C-template scraping, fatal `lir_verify()`) |
| `src/lir_emit.c` | 872 | Linear LIR -> C emitter (function-scoped `_ltN`, `SP_UNREACHABLE()`, zero `g_pre`, zero `({`, pure C inlining, parallel-copy edge lowering) |
| **Total LIR** | **4,309** | Plus +257/-122 lines of Layer 1 contract cleanups & CLI/dispatch wiring across 12 files |

### 8.2 Verification, Corpus Parity & Scalability Measurements (`v3`)

| Workload / Check | Scope | Result |
|---|---|---|
| **300-program random `test/` corpus** (`sample-300.txt`, seed 7, fatal `lir_verify()`) | 280 runnable programs (20 negative/non-compiling legacy skips); **743 methods lowered** across 127 programs | **280 / 280 identical** in plain **and** `SPINEL_GC_STRESS=2`; **0** compile errors, **0** verifier failures |
| **`test/lir_prototype.rb`** (`FIXTURE` + `FROZEN` + `REOPEN` + `REVIEW2_FIXTURE`) | **50** fixture methods + 1 frozen + all **6** Review 2 probes (`break`/`next` in inner loop cond, `NilClass#length`, `NilClass#abs`, `Array#<<`, `saved_recv`) | **100% match vs Ruby 4.0.10** in plain and `SPINEL_GC_STRESS=2`; `--lir-trace` confirms `backend=lir` on all 6 probes; `--check-lir-verify` **PASS** |
| **`benchmark/bm_ao_render.rb`** | **33 / 47 (70.2%)** methods lowered | **Byte-identical** output in plain, `SPINEL_GC_STRESS=1`, and `SPINEL_GC_STRESS=2`; `SP_GC_ROOT*` **55 → 44 (-20%)**; GNU `({` **69 → 37 (-46%, 0 in lowered)**; C LOC 2,270 → 2,990 |
| **8,000-branch scalar RSS stress probe** (16,001 blocks, 48,001 SSA vals) | Compile-only (`-c`), macOS `/usr/bin/time -l` | Legacy: **111.4 MiB** (0.58s user); v2.2: ~349 MiB; **v3: 128.7 MiB (0.61s user)** — 0 bytes liveness bitset allocation when `nmanaged == 0` |
| **Repository invariant checks** | `bop-arity-check-test`, `entry-names-check`, `ty-setter-check`, `traits-check-test`, `--check-lir-verify` | **All PASS** (494 Method#arity rows & 1,211 rows, 0 errors; 54 TyTraits kinds, 0 diffs) |

*(Open measurements still required before opening the `#7100` proposal to Matz: callgrind / wall-clock benchmark comparison on `optcarrot` and `benchmark/`, `make scale-test`, and C-size reduction via local-load expression inlining.)*
