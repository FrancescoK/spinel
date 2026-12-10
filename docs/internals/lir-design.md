# Proposal & Prototype: `#7100` Layer 2 — Flat Typed CFG LIR

## 1. Context: Where `#7100` Layer 1 Stops

When `#7100` closed after Layer 1 landed (`src/builtin_ops.c`, `src/call_plan.c`,
`src/repr.c`, `ty_traits`, and the `--plan-check` / `--repr-check` /
`--check-traits` verifiers), Matz left a clear bar for Layer 2:

> *Layer 2, the typed IR, has not been started. Its benefits change the output,
> and Layer 1 already gives codegen a single place to read each decision. If
> the IR becomes worth doing (for example when the mutable String sharing work
> in `#6765` needs passes over explicit representations), please open a new
> proposal with the numbers, the way you did here.*

Layer 1 clearly worked on *decisions*: `emit_call_body` dropped from ~17,800
LOC to 624 LOC at `#7100` close (now 18 LOC + 688 LOC `emit_call_body_ordinary`),
functions exceeding 1,000 lines dropped from 21 to 6
(`tools/arch_kpi_check.rb`), and inline `sp_streq` dispatch chains dropped
well below their baseline (`1,590` vs ceiling `2,750`).

Yet the **emission-mechanics complexity** that Layer 1 cannot structurally
remove remains large — and continues to grow on `master` (`763c6ca16a`):

| Metric on `master` (`763c6ca16a`) | Measured | Source |
|---|---:|---|
| `src/codegen*.c` total size (27 files) | **207,536 LOC** | `wc -l src/codegen*.c` |
| `g_pre` statement-hoisting lines in `src/codegen*.c` | **4,668 lines** | `\bg_pre\b` across `src/codegen*.c` |
| Manual `SP_GC_ROOT*()` sites emitted by codegen (`cg_gc_root`) | **1,901 sites** | `tools/arch_kpi_check.rb` (ceiling `1,886`, +15) |
| `g_*` emission globals in `src/codegen_internal.h` (`cg_globals`) | **280 globals** | `tools/arch_kpi_check.rb` (ceiling `278`, +2) |
| `view_bind*()` text overrides / `view_push*()` sites | **262 / 219** | `tools/arch_kpi_check.rb` (`cg_view_bind` +1) |
| Dual-face String helpers (`cg_dual_face_h`) | **216 sites** | `tools/arch_kpi_check.rb` (ceiling `212`, +4) |
| `emit_operands_in_order` alone (`src/codegen_call.c`) | **573 LOC** | `src/codegen_call.c:31122-31694` |
| Specialized fold / iterator emitters (`codegen_fold.c` + `codegen_iter.c`) | **15,173 + 9,139 LOC** | `wc -l` |

### Why Layer 1 side tables cannot eliminate this class of bugs

Because Spinel still prints C text directly from a mutated Prism AST
(`NodeTable`) with no intermediate representation between `analyze_program` and
C emission, every emitter must manually re-enforce five invariants that C does
not provide:

| Invariant | How it is enforced today | Structural failure mode |
|---|---|---|
| Left-to-right operand evaluation | `g_pre` hoisting (4,668 lines), `emit_operands_in_order` (573 LOC), `cg_pre_enter`/`cg_pre_leave`, `emit_recv_snapshot`, `str_hold_operands`, `order_plan.c` | `g_pre` leaks ahead of earlier operands or splices statements inside a C expression / macro argument |
| GC rooting across allocations | 1,901 hand-placed `SP_GC_ROOT*` sites, later lifted by text-scanning `gc_frame_build_with_context` (`frame_collect`) | Silent UAF when a later operand allocates or invokes `#hash`/`#to_int`; `frame_collect` cannot lift roots out of GNU `({ ... })` |
| Guarded evaluation (`&.`, `||=`, `&&=`) | `sn_guard_pending`, `view_push_head_held`, `iow_guarded_rhs`, `emit_guarded_slot_assign` / `emit_guarded_oint_slot_assign` / `emit_guarded_poly_slot_assign` | Hoisted `g_pre` prelude runs even when the guard skips the branch |
| Implicit coercions & boxing | Inline in each emitter + speculative `emit_or_take_back` rollback (`g_ooo_declined`) | Double evaluation, rollback complexity, or representation mismatch |
| Single-face String representation (`#11391` / `#6765`) | `SP_STR_B`, `SP_STR_HDL`, `one_face_mark`, `view_bind_temp` (216 `cg_dual_face_h` sites) | Face mismatch across hold/view boundaries without explicit representation passes |

### Concrete live failure on `master` (`763c6ca16a`)

Even with Layer 1 (`Repr`, `CallPlan`, `order_plan.c`) in place, this 4-line
Ruby method fails C compilation on `master` because `g_pre` leaks an array
declaration inside `sp_oint_of(...)`:

```ruby
def hash_or_write_order(h, x)
  r = (h[x] ||= [x = 2, 10, 20].size)
  r + x
end
p hash_or_write_order({ 1 => 10 }, 2)
```

```
$ bin/spinel repro.rb -o /tmp/repro
repro.rb:2: error: unexpected type name 'sp_IntArray': expected expression
repro.rb:2: error: use of undeclared identifier '_t4'

$ bin/spinel --lir repro.rb -o /tmp/repro && /tmp/repro
5   # matches CRuby: 5
```

Fixing that one case in the AST emitter means another `cg_pre_enter` /
`iow_guarded_rhs` special case. A flat, typed CFG IR makes the bug
unrepresentable: `h` and `x` evaluate into temps in `bb0`, the miss branch
lives in `bb1`, and C is emitted linearly one instruction per statement with
zero `g_pre` and zero `({ ... })`.

---

## 2. Pipeline Placement & Scope

LIR sits directly after `analyze_program` (post-`repr_seal`, once Layer 1's
`Repr`, `CallPlan`, `HolderRef`, and `builtin_ops` facts are final) and before
C emission:

```
Incremental (Phase 0 prototype, opt-in via --lir / --dump-lir):

  .rb ─▶ Prism AST ─▶ analyze_program ─▶ [LIR lower] ─▶ [GC liveness] ─▶ [LIR C emit] ─▶ .c
                            │                 │
                      (Layer 1 tables)  (unsupported node)
                                              ▼
                                      legacy AST codegen
```

**Design boundaries:**
- **Per-method and opt-in:** `lir_lower_method` reads settled `Compiler`,
  `NodeTable`, `Repr`, and `CallPlan` facts and returns `NULL` on any construct
  outside the current subset, letting `emit_method` fall back cleanly to the
  AST emitter. Default compilation (`g_opt_lir == 0`) is byte-identical to
  `master`.
- **No emission-state coupling:** LIR lowering never reads or writes `g_pre`,
  `g_argov_*`, `view_bind`, or `g_cg`. (Minor Phase 0 side effects to note
  honestly: `NK_SymbolNode` interns via `comp_sym_intern_n` on `Compiler`, and
  `lir_emit_c` advances `g_tmp` so `_t<N>` names stay unique within a C file.)
- **Out of scope for `#7100` Layer 2:** Replacing upstream `analyze_desugar.c`
  (52,043 LOC) or introducing a front-end HIR / interned `SymId` table is
  explicitly *not* part of this proposal; LIR consumes the existing post-analysis
  `NodeTable` + Layer 1 tables as-is.

---

## 3. LIR Data Model

Defined in `src/lir.h` and `src/lir.c`:

### 3.1 Typed Virtual Temporaries (`LirVal`)

Every expression evaluates into a numbered virtual temporary `v0, v1, ...`
carrying:
- `ty` (`TyKind`): settled semantic/container type.
- `rk` (`ReprKind`): settled storage kind — Phase 0 supports `RK_SCALAR`,
  `RK_OPT`, `RK_PTR`, and `RK_BOXED` (`RK_STRUCT` and `RK_VOBJ` bail out until
  Phase 1).
- `handle`: inside LIR, every `TY_STRING` temp is an `sp_String *` handle
  (`handle = 1`), matching `#11391`; `SP_STR_B` conversion happens only at C
  runtime/ABI call boundaries in `lir_emit.c`.
- `non_null`: set on freshly allocated values (`array_new`, `hash_new`,
  `const_str`, `obj_new`, `str.+`, `load_self`) to elide redundant
  `sp_nil_recv` checks.
- `alias_name` / `alias_local`: set by `lir_mark_readonly_aliases` for
  single-def temps loaded from `self` or an immutable local/param (no
  `LIR_STORE_LOCAL` anywhere in the function), allowing `lir_emit.c` to
  reference `self` / `lv_<name>` directly with zero copy and zero duplicate
  `_gcf` slot.
- `gc_kind` (`LirGcKind`): `LIR_GC_NONE`, `LIR_GC_PTR`, `LIR_GC_RBVAL`,
  `LIR_GC_STR`, `LIR_GC_SRANGE`, `LIR_GC_VOBJ`.
- `needs_root`: computed solely by `lir_compute_gc_roots`.

### 3.2 Flat 3-Address Instructions (`LirInst`)

Instructions live sequentially inside basic blocks — no nested sub-expressions
and no GNU `({ ... })`:
- **Constants:** `LIR_CONST_INT`, `LIR_CONST_FLOAT`, `LIR_CONST_BOOL`,
  `LIR_CONST_NIL`, `LIR_CONST_STR` (respecting `"fzl"` / `# frozen_string_literal: true`),
  `LIR_CONST_SYM`.
- **Slots:** `LIR_LOAD_SELF`, `LIR_LOAD_LOCAL`, `LIR_STORE_LOCAL`,
  `LIR_LOAD_IVAR`, `LIR_STORE_IVAR`.
- **Operators:** `LIR_BINOP` (checked `sp_int_add`/`sub`/`mul`, floored div/mod,
  nil-aware `RK_OPT` `==`/`!=`, bitwise, String `+`/`==`/`!=`), `LIR_UNOP`
  (`-@`, `!`, `~`).
- **Explicit coercions & tests:** `LIR_BOX`, `LIR_UNBOX`, `LIR_INT_TO_FLOAT`,
  `LIR_OPT_WRAP`, `LIR_OPT_UNWRAP` (both `sp_oint_val` for `NoMethodError`
  receivers and `sp_oint_arg` for `TypeError` args), `LIR_OPT_IS_NIL`,
  `LIR_IS_NULL`, `LIR_TRUTHY`.
- **Containers:** `LIR_ARRAY_NEW`, `LIR_ARRAY_GET`, `LIR_ARRAY_SET`,
  `LIR_ARRAY_PUSH`, `LIR_ARRAY_LEN`, `LIR_ARRAY_FIRST`, `LIR_ARRAY_LAST`,
  `LIR_HASH_NEW`, `LIR_HASH_GET`, `LIR_HASH_SET`, `LIR_HASH_LEN`, `LIR_STR_LEN`
  (choosing `push_o`/`oset` mechanically from the operand's `RK_OPT` repr).
- **Calls & loop polling:** `LIR_CALL_DIRECT` (`CP_DIRECT` via `cplan_user`),
  `LIR_OBJ_NEW` (`cplan_new_class` + `cplan_hook_target`), `LIR_LOOP_POLL`
  (emits `emit_loop_polls` for thread safepoints, pending finalizers, and
  `Signal.trap` — zero instructions when none are active).

### 3.3 Explicit CFG (`LirBlock` + `LirTerm`)

Control flow (`if`/`unless`, `while`/`until` including post-test `begin ... end while`,
`&&`/`||`, `&. `, `||=`/`&&=`, `break`/`next`/`return`) lowers to basic blocks
ending in `LIR_TERM_JMP`, `LIR_TERM_BRANCH`, `LIR_TERM_RET`, or
`LIR_TERM_RET_VOID`.

---

## 4. Mechanical GC Rooting via Backward CFG Liveness

`lir_compute_gc_roots(LirFunc *fn)` (`src/lir.c`) replaces hand-placed
`SP_GC_ROOT*` calls across emitters with one function-level analysis:

1. **Read-only local/`self` aliasing (`lir_mark_readonly_aliases`):** Single-def
   temps loaded from `self` or an immutable local/param alias `self`/`lv_<name>`
   directly (`emit_scope_decls` already roots GC-typed locals/params and callers
   keep `self` rooted across instance calls), avoiding duplicate `_gcf` slots.
2. **Safepoint predicate (`lir_inst_may_gc`):** Every `LirOp` has one
   structural answer for whether it can allocate or invoke Ruby code (including
   `LIR_UNBOX` and `LIR_LOOP_POLL`).
3. **Backward dataflow fixpoint:** Computes `live_in`/`live_out` bitsets over
   non-aliased temps with `gc_kind != LIR_GC_NONE`, then walks each block
   backward: any temp live across a safepoint gets `needs_root = 1`.
4. **Two conservative Phase 0 rules (and how Phase 1/2 refines them):**
   - **Compound container construction:** `LIR_ARRAY_NEW`/`LIR_HASH_NEW` with
     `nargs > 0` root their `dst` even when `dst` dies before any later
     safepoint, because `lir_emit.c` expands them into `new` + a loop of
     `push`/`set` calls that can trigger GC mid-construction. Splitting
     `ARRAY_NEW`/`HASH_NEW` into explicit `alloc` + `push`/`set` removes this
     special case so GC liveness handles container construction uniformly.
   - **Dead GC operands of allocating/calling ops:** Operands passed into calls,
     container ops, `LIR_UNBOX`, `LIR_STORE_IVAR`, and `LBIN_STR_ADD` are
     conservatively rooted even when dead after the instruction (protecting
     C callees and `#hash`/`#eql?` callbacks).
   - **Phase 2 in-frame `rescue` requirement:** Phase 0 methods have no
     in-frame `rescue` handlers, so raising ops (`LIR_OPT_UNWRAP`, integer
     overflow/div, `*_LEN`) unwind out of the frame (`lir_inst_may_gc == 0`).
     Once Phase 2 adds CFG exception edges inside a function, raising ops that
     can reach a local `rescue` block must be treated as safepoints.

`lir_emit_c` emits `SP_GC_ROOT*(_t<N>);` once at function entry for each
non-aliased temp with `needs_root == 1`, where `gc_frame_build_with_context`
folds them into one flat `_gcf` struct. In Phase 3, `_gcf` can be emitted
directly from LIR's liveness table with slot reuse across disjoint live ranges,
retiring text-scanning `frame_collect`.

---

## 5. Prototype & Verbatim `--dump-lir` Walkthrough

The Phase 0 prototype adds four files (**2,565 LOC** total: `src/lir.h`,
`src/lir.c`, `src/lir_lower.c`, `src/lir_emit.c`) wired into `emit_method`
behind `--lir` and `--dump-lir`, plus `test/lir_prototype.rb` (27 lowered
methods + fallback edge cases + `# frozen_string_literal: true` fixture, with
outputs verified against CRuby).

For the Section 1 repro (`r = (h[x] ||= [x = 2, 10, 20].size); r + x`), here is
the **verbatim** output of `bin/spinel --dump-lir`:

```
func sp_rb_hash_or_write_order(h, x) -> int
  temps:
    v0: int_int_hash
    v1: int
    v2: opt int
    v3: bool
    v4: opt int
    v5: int
    v6: int
    v7: int
    v8: int_array [root]
    v9: int
    v10: opt int
    v11: int
    v12: int
    v13: int
    v14: int
  bb0:
    v0 = load_local h
    v1 = load_local x
    v2 = hash_get_opt v0, v1
    v3 = opt_is_nil v2
    br v3 ? bb1 : bb2
  bb1:
    v5 = const_int 2
    store_local x, v5
    v6 = const_int 10
    v7 = const_int 20
    v8 = array_new(int_array) [v5, v6, v7]
    v9 = array_len v8
    hash_set v0, v1, v9
    v10 = opt_wrap v9
    v4 = mov v10
    jmp bb3
  bb2:
    v4 = mov v2
    jmp bb3
  bb3:
    v11 = opt_unwrap v4
    store_local r, v11
    v12 = load_local r
    v13 = load_local x
    v14 = binop + v12, v13
    ret v14
```

Notice what happens automatically:
- `v0` (`h`) is read-only across the method, so `lir_mark_readonly_aliases`
  aliases `v0` directly to `lv_h` (no `[root]`, no duplicate `_gcf` slot).
- `v1` (`x`) is mutated in `bb1`, so it is NOT aliased and snapshots old `x`
  in `bb0` before `store_local x, v5` runs in `bb1`.
- `[x = 2, 10, 20]` runs strictly inside `bb1`; `v8` carries `non_null = 1`, so
  `array_len v8` emits `_t10 = _t9->len;` with no redundant null check, and
  `v8` is marked `[root]` by the compound `ARRAY_NEW` rule.

---

## 6. Measured Prototype Numbers

Measured on `master` (`763c6ca16a` + Phase 0 prototype, macOS arm64, `cc -O2`,
5-run median runtime, 3-run median end-to-end compile time):

### 6.1 Correctness & Coverage

- **`test/` 200-file `--lir` sweep** (`operand_order`, `if`, `while`, `until`,
  `safe_nav`, `array`, `hash`, `frozen_string`, `nil`, `int`, `float`,
  `string`, `class`): **200/200 passed (0 failures)**; **151 / 544 source
  `def`s (27.8%)** lowered across 65/200 files.
- **Benchmark parity sweep (`benchmark/bm_*.rb`):** **32/32 benchmarks** that
  lowered ≥1 method compiled cleanly and produced **100% identical output** to
  legacy codegen.

### 6.2 Compile Time, Generated C Size, Binary Size & Runtime

| Benchmark | Lowered `def`s | Generated C lines (excl. `#line`) | Compile time (3-run med.) | Runtime (5-run med.) | Binary size |
|---|---:|---:|---:|---:|---:|
| `bm_ao_render.rb` | 33 | 1,412 → 1,977 (**+40.0%**) | 0.384s → 0.399s (+3.9%) | 53ms → 56ms (+4.0%) | 481 KB → 485 KB (+0.8%) |
| `bm_tree_walker_frames.rb` | 14 | 1,057 → 1,085 (+2.6%) | 0.380s → 0.380s (0.0%) | 21ms → 21ms (-2.5%) | 632 KB → 632 KB (0.0%) |
| `bm_micro_lisp.rb` | 7 | 1,115 → 1,170 (+4.9%) | 0.337s → 0.339s (+0.6%) | 5ms → 6ms (+18.3%*) | 372 KB → 372 KB (+0.1%) |
| `bm_tree_walker.rb` | 6 | 741 → 854 (+15.2%) | 0.274s → 0.275s (+0.4%) | 85ms → 87ms (+2.1%) | 354 KB → 354 KB (0.0%) |
| `bm_json_parse.rb` | 4 | 459 → 591 (+28.8%) | 0.261s → 0.331s (+26.8%) | 26ms → 24ms (-4.4%) | 240 KB → 259 KB (+7.8%) |
| `bm_fib.rb` | 1/1 | 102 → 122 (+19.6%) | 0.158s → 0.164s (+3.8%) | 17ms → 17ms (+1.0%) | 333 KB → 333 KB (0.0%) |
| `bm_ackermann.rb` | 1/1 | 64 → 104 (+62.5%) | 0.151s → 0.142s (-6.0%) | 33ms → 33ms (-1.1%) | 184 KB → 184 KB (0.0%) |
| `bm_tak.rb` | 1/1 | 62 → 84 (+35.5%) | 0.141s → 0.140s (-0.7%) | 16ms → 16ms (+2.2%) | 184 KB → 184 KB (0.0%) |

*\*5ms vs 6ms is 1ms wall-clock granularity noise.*

**Honest reading of these numbers:**
1. **Runtime & binary size are already close to parity** on most lowered
   benchmarks (within ±4% runtime and 0–0.8% binary size on `ao_render`,
   `tree_walker`, `fib`, `ackermann`, `tak`) with **zero optimization passes**
   on LIR.
2. **Generated C line count expands (+15% to +40% on heavily lowered files)**
   because Phase 0 emits every pure scalar sub-expression as its own `_tN`
   declaration + statement. On `bm_json_parse.rb`, that extra C also bumped
   `cc` compile time by +70ms and binary size by +7.8% (likely shifting C
   inliner heuristics). This must be solved in Phase 1 before scaling to
   Optcarrot-sized functions.

---

## 7. Key Engineering Challenges & Migration Plan

### 7.1 Controlling C Bloat & `cc` Compile Time

Three small, linear-time passes inside `lir_emit.c` (zero `g_pre` needed)
address the +40% C expansion:
1. **Single-use pure-expression folding during emission:** If a pure, non-GC
   instruction (`CONST_*`, `BINOP` without `STR_ADD`, `UNOP`, `INT_TO_FLOAT`)
   defines a temp with 1 use in the same block and no intervening side effects
   on its operands, print it inline as a C sub-expression instead of declaring
   `_tN`. This collapses arithmetic chains like `a * b + c * d` back to one C
   line while keeping side-effecting/allocating operands strictly sequenced.
2. **Elide zero-initializers on non-GC temps** that are definitely assigned on
   every path before read.
3. **Direct `_gcf` emission (Phase 3)** with live-range slot reuse so large
   methods don't bloat stack frames at `-O0` / `--debug`.

### 7.2 Preserving `codegen_fold.c` (15.2K LOC) & `codegen_iter.c` (9.1K LOC) Performance

Spinel's benchmark and Optcarrot speed relies heavily on `codegen_fold.c`,
`codegen_iter.c`, `SP_SIG_CHUNK` counted-loop chunking, and specialized
emitters. Re-implementing 24K LOC from scratch in Phase 1 would stall the
project. Instead:
- **Consume Layer 1 tables directly:** Phase 1 must lower through
  `builtin_ops.c` and `HolderRef` (eliminating Phase 0's remaining inline
  `sp_streq` and `comp_ivar_index` checks).
- **Keep hot loop/iterator idioms structured:** Lower counted loops with
  `SP_SIG_CHUNK` chunking and inlined iterators (`each`, `times`, `map`,
  `select`) as CFG patterns in Phase 2, and measure Optcarrot callgrind before
  retiring any `codegen_fold.c` pattern.
- **No blind retirement:** `codegen_fold.c` patterns stay active until LIR
  matches Optcarrot callgrind within budget.

### 7.3 Dual-Backend Coexistence Risk & Phase Exit Gates

Running two backends concurrently across Phases 1–3 carries real maintenance
cost: ABI or runtime changes (e.g., `#10866` versioned dispatch, `#11391`
String handles) must stay in sync across both, and silent fallback can mask
broken LIR paths. To keep this bounded, every phase has an explicit **exit
gate** and **kill criterion**:

- **Phase 0 — Prototype & Proposal (current branch, off by default):**
  - Proves CFG lowering, backward-liveness GC rooting, `--dump-lir`, and
    baseline numbers on `test/` and `benchmark/`.
- **Phase 1 — Layer 1 Integration & Core Coverage:**
  - Table-driven `builtin_ops.c` + `HolderRef` lowering, `CP_POLY` / method
    cells (`#10866`), `RK_STRUCT`/`RK_VOBJ`, String interpolation,
    globals/constants/cvars, `case`/`when`, kwargs/splats/defaults,
    `--int-overflow=promote`, single-use pure-expression folding in `lir_emit.c`,
    and `--lir-stats` coverage reporting.
  - **Exit gate:** ≥70% of `test/` methods lower, ≤+15% C LOC delta on
    `bm_ao_render.rb`, ≤+5% compile-time delta on `make scale-test`, 0 `test/`
    regressions under `--lir`.
- **Phase 2 — Blocks, Closures, Exceptions & `main()` on CFG:**
  - Inlined block CFG subgraphs (`break`/`next`/`redo` as CFG edges), escaping
    closures/cells, `begin`/`rescue`/`ensure` (treating raising ops as
    safepoints when an in-frame handler is reachable), counted-loop
    `SP_SIG_CHUNK` chunking, and `main()` unification.
  - **Exit gate:** ≥95% of `test/` + Optcarrot + Rubyboy lower, Optcarrot
    callgrind within ±2% of legacy, 100% `make test` pass under `--lir`.
- **Phase 3 — Flip Default & Retire Legacy Codegen:**
  - Flip `--lir` on by default (temporary `--no-lir` escape hatch), burn down
    remaining bailouts to 0, replace text-scanning `frame_collect` with direct
    `_gcf` emission from LIR liveness, and delete `g_pre` (4,668 lines),
    `emit_operands_in_order`, `emit_or_take_back`, `view_bind`, and legacy AST
    emitters.
- **Kill / pause criteria:** If Phase 1 cannot hold compile-time overhead ≤+5%
  on `make scale-test` or Phase 2 cannot hold Optcarrot callgrind within ±2%
  without duplicating `codegen_fold.c`'s complexity, pause or abandon before
  flipping the default rather than maintaining two permanent backends.

### 7.4 Architectural Commitments Before Scaling Phase 1+

Phase 0 intentionally kept the IR minimal to validate the pipeline and measure
real numbers. Before scaling into Phase 1–2, four structural commitments keep
LIR clean as a permanent backend and prevent recreating `codegen*.c` patterns
inside the IR:

1. **Keep `LirOp` small (~25–30 structural ops) via table-driven `LIR_CALL_BUILTIN`:**
   Phase 0 currently defines 38 `LirOp`s, including several method-specific
   convenience ops (`LIR_ARRAY_FIRST`/`LAST`/`PUSH`, `LIR_STR_LEN`,
   `LIR_HASH_LEN`, `LIR_MOV`, `LIR_NOP`). In Phase 1, retire those into one
   table-driven `LIR_CALL_BUILTIN(const BuiltinOp *op, args...)` driven directly
   from `src/builtin_ops.c` (alongside `LIR_CALL_POLY` from `CallPlan` / `#10866`
   method cells), keeping dedicated opcodes only for primitives that LIR passes
   actually inspect or optimize (arithmetic/comparisons, coercions, container
   alloc/get/set/len, calls, loop polls).
2. **Index slots by integer ID, not `const char *` strings:** Replace Phase 0's
   string-keyed `imm_s` on `LIR_LOAD_LOCAL`/`LIR_STORE_LOCAL` and
   `LIR_LOAD_IVAR`/`LIR_STORE_IVAR` with `Scope.locals` indices and `HolderRef`
   ivar indices. This eliminates `sp_streq` inside LIR passes (turning
   `lir_mark_readonly_aliases` into an `O(1)` bitset check) and avoids
   variable-shadowing hazards when Phase 2 inlines blocks into the same CFG.
3. **Strict SSA on virtual temps via block parameters (Phase 1+):** Replace
   mutable `LIR_MOV` merge temps (`res_v` written from each branch arm) with
   SIL/Cranelift-style block parameters (`bb3(v4: opt int):`) while keeping
   Ruby locals as explicit `load_local`/`store_local` slots. Non-cyclic merges
   emit identical C (`_t4 = _t10; goto _bb3;`), with standard parallel-copy
   lowering (breaking cycles via a scratch temp) on cyclic back-edges, while
   giving `O(1)` def-use for single-use pure-expression folding, redundant
   `non_null`/bounds-check elimination, and `#6765` String escape/sharing passes.
4. **First-class CFG exception edges (`unwind_bb`) in Phase 2:** Model
   `begin`/`rescue`/`ensure` directly via an optional `unwind_bb` edge on
   `LirBlock` rather than ad-hoc `setjmp`/`g_ensure_depth` text emission, so
   raising-op safepoints and GC liveness compose cleanly on one CFG (with
   non-GC scalar temps/locals live across a C `setjmp` marked `volatile` or
   spilled, matching `begin_volatile_names` in `src/codegen.c`, to prevent
   `-O2` register clobbering across `longjmp`).
