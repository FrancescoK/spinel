# Spinel LIR review through v5.6

[#7100 phase 2](https://github.com/matz/spinel/issues/7100) · 17 December 2026 · [Reviewed proposal](https://github.com/FrancescoK/spinel/blob/79f935c06bb89fc7983a18c10d414dcfad0558b5/docs/internals/lir-design.md) · [Prototype branch](https://github.com/FrancescoK/spinel/tree/lir-v56-contracts) · [Full prototype diff](https://github.com/FrancescoK/spinel/compare/79f935c06bb89fc7983a18c10d414dcfad0558b5...7e0b850818072cd9f3f446bf6305af01979d62a4) · [Evidence](../../review/v56)

**Keep Path A and the opt-in boundary. Make the next landing a shared dispatch and storage contract.** The typed CFG handles an important case better than legacy already. It can hold a receiver across a reassignment inside an argument. But the two backends still disagree about how to evaluate a call, and both can call a parent setter where a child defined an attribute. I would pause expansion until one ordinary family works through the same resolution in both backends and the malformed-graph tests below are enforced.

I reviewed [v5.5](https://github.com/FrancescoK/spinel/commit/aaa8efb98c7da4e57075575faabd5a1ddaef8e80) and [v5.6](https://github.com/FrancescoK/spinel/commit/79f935c06bb89fc7983a18c10d414dcfad0558b5) against [committed v5.4](https://github.com/FrancescoK/spinel/commit/2568297405e15c7dc494011ed27f5c3b75c8c42b). The [working prototype](https://github.com/FrancescoK/spinel/tree/7e0b850818072cd9f3f446bf6305af01979d62a4) starts at v5.6. Findings in this section refer to those revisions. The earlier review below preserves the historical measurements and experiments.

## What the sample proves

| Revision | Native entries out of 1,568 | Files with native entries | Newly native tests / benchmarks, counted by entry |
|---|---:|---:|---:|
| v5.4 | 683 | 172 | baseline |
| v5.5 | 685 | 173 | 2 / 0 |
| v5.6 | 740 | 177 | 10 / 45 |
| Prototype | 740 | 177 | 0 / 0 |

I matched **file and emitted symbol** across [285 inputs](../../review/sample), then checked the [57 gains](../../review/v56/selection.tsv) against the actual IR. No entries regressed. Both v5.5 gains contain casts. None of the 740 native bodies contains `obj_cls_id`, `ptr_eq` or `ptr_ne`. A passing sample therefore says little about class switches or identity comparison. A direct call in the dump cannot by itself identify a source `super`.

**Fields justify the work.** Of the 55 v5.6 gains, 41 use fields, including 37 reads, 15 writes and 11 with both. Five contain Math calls, two of those also access fields, and one contains a hash membership test. These are counts of bodies using operations. Several changes can enable the same body.

**Retirement still needs a plan.** Between v5.4 and v5.6, `src/` grew by 1,487 insertions and 23 deletions. The six new queries for switches, attributes, identity, nil behavior, Math calls and Math constants have only LIR consumers. [Layer 1](https://github.com/FrancescoK/spinel/blob/79f935c06bb89fc7983a18c10d414dcfad0558b5/src/call_plan.c#L29999) is the right home for these decisions. The measure of success is deleting the corresponding decision in legacy or demonstrating why a particular caller still needs a different answer.

## Share the decision at the point where Ruby semantics are known

| Owner | Contract | What remains local |
|---|---|---|
| Layer 1 lookup | Resolve the written selector at the call's load point, including visibility, aliases, undefinitions, nil behavior and the starting owner for `super`. Distinguish a method, a generated field operation and a missing or unresolved target. | Decline the entire method when a required case is unrepresentable. |
| Layer 1 storage and ABI | Supply the exact holder and `Repr`, defining and receiving classes, optional storage, frozen and assignment-mark obligations, and each target's settled signature. | C spelling, temporary placement, SSA values and branch layout. |
| Call evaluation | Capture the receiver once. Safe navigation skips arguments on nil. Otherwise evaluate arguments left to right, then check the receiver and adapt values for the chosen target. An assignment returns its original RHS. | A backend can reuse a local only with proof that it stays bound. |
| LIR | Express a restricted class switch as ordinary edges, casts, direct calls and field operations. Freeze the facts needed for an independent verifier. | Rooting, frame layout and inlining depend exclusively on verified IR and effects. |

### High • Mixed setters need a field target in the switch

[Three classes](../../review/v56/probes/writer-wins.rb) define `Old#x=`, `New < Old` with `attr_writer :x`, then `Next < New` with another explicit setter. The call `put(b, 4)` returns 4 in **all** builds. Inspecting the object reveals the failure. Both unmodified builds store **14** on `New`. LIR declines `put` and the [legacy uniform switch](https://github.com/FrancescoK/spinel/blob/79f935c06bb89fc7983a18c10d414dcfad0558b5/src/codegen_fold.c#L14241) groups classes 0 and 1 under `Old#x=`. [A two-class version](../../review/v56/probes/writer-pair.rb) uses a boxed receiver and stores 15 instead of 5.

The existing [lookup contract](https://github.com/FrancescoK/spinel/blob/79f935c06bb89fc7983a18c10d414dcfad0558b5/src/call_plan.h#L432) explains why. Querying the plain name `x=` can find the inherited method. Asking for `x` with `CT_WRITER` returns `ML_ATTR` with owner `New`. The [v5.6 switch planner](https://github.com/FrancescoK/spinel/blob/79f935c06bb89fc7983a18c10d414dcfad0558b5/src/call_plan.c#L30039) admits only `ML_METHOD`. Repeating the ancestry walk in a new helper would preserve two implementations of the precedence rule.

In the prototype the [writer lookup](https://github.com/FrancescoK/spinel/blob/7e0b850818072cd9f3f446bf6305af01979d62a4/src/call_plan.c#L30021) uses `CT_WRITER` for precedence and `CT_ATTR` for availability at the call site. The [switch](https://github.com/FrancescoK/spinel/blob/7e0b850818072cd9f3f446bf6305af01979d62a4/src/call_plan.c#L30075) maps classes to distinct targets. Ordinary methods share one target per implementation. A store carries its exact holder layout, including the full `Repr`. The [legacy uniform emitter](https://github.com/FrancescoK/spinel/blob/7e0b850818072cd9f3f446bf6305af01979d62a4/src/codegen_fold.c#L14241) and [LIR lowering](https://github.com/FrancescoK/spinel/blob/7e0b850818072cd9f3f446bf6305af01979d62a4/src/lir_lower.c#L1864) consume this mapping. The [boxed planner](https://github.com/FrancescoK/spinel/blob/7e0b850818072cd9f3f446bf6305af01979d62a4/src/call_plan.c#L29999) now includes generated writers for assignments whose RHS is held separately. Both cases store the right value. The three-class caller selects LIR, the boxed caller still uses legacy.

**Limit.** Legacy can use the mixed plan when the argument temporary fits the field, including lifting a scalar into an optional slot. Incompatible conversions, per-arm argument lists and unresolved targets still have the old fallback. A fallback can still make the original mistake. Move conversions into explicit argument adaptations before expanding this set. Keep the existing special cases for visibility, method versions and native objects until each has a replacement. Add the field as a first-class inference target too. [Plan checking](../../review/v56/plans.txt) still reports an unrecorded `Next#x=` arm in the direct `New.new` control. That switch includes a descendant which this allocation cannot produce.

### High • Capture the receiver before the first argument

[This probe](../../review/v56/probes/dispatch.rb) runs `a.value((log << "arg"; a = b; "go"))`. Ruby and v5.6 LIR call the original receiver and return `"docgo"`. Legacy emits `lv_a = lv_b` before reading `lv_a->cls_id` and returns `"namego!?"`. The setter variant also writes the wrong object. [The prototype](https://github.com/FrancescoK/spinel/blob/7e0b850818072cd9f3f446bf6305af01979d62a4/src/codegen_call_recv.c#L13790) reuses the existing proof that a local stays bound and otherwise saves and roots it. It also removes a second setter-value wrapper on instance switches. Saving the receiver after that wrapper ran was too late.

Keep [v5.5's order](https://github.com/FrancescoK/spinel/blob/79f935c06bb89fc7983a18c10d414dcfad0558b5/src/lir_lower.c#L1878) and the separate original RHS. The updated lowering snapshots one callee or field descriptor per target, takes common hints from those descriptors and converts the evaluated arguments inside the chosen block. The descriptor indices survive nested calls growing the tables. One remaining cost is a class-indexed scratch map per switch. Measure compilation on wide hierarchies before deciding whether to pool it.

### Keep `super` as lookup followed by a direct call

[Forwarded, explicit and aliased calls](../../review/v56/probes/supers.rb) matched Ruby, including a reassigned parameter forwarded across two levels. [A block-bearing case](../../review/v56/probes/super-block.rb) correctly stayed on legacy. Preserve [the existing resolution](https://github.com/FrancescoK/spinel/blob/79f935c06bb89fc7983a18c10d414dcfad0558b5/src/lir_lower.c#L1990), especially the lexical owner, the forwarded **current** parameter slots and the arity check for `Object#initialize`.

The next deletion is duplicated signature inspection in direct, switch, constructor and `super` lowering. Have Layer 1 expose the settled parameter representations alongside `ScopeAbi`. Bind a source for each argument, either an explicit expression or a current parameter slot. Use the same target adapter for all plain calls. Keep defaults, rest, keywords, block forwarding and module hooks with the general binder until representable. No new `SUPER` instruction is needed.

### High • Make effects and casts verifiable

[Fault injection](../../review/v56/contracts.c) runs the structural check, simplifier, full verifier, GC analysis and frame verifier. These are malformed graphs constructed in C. I did not observe the Ruby lowerer produce them.

| Graph | [v5.6](../../review/v56/contracts.before) | [Prototype](../../review/v56/contracts.after) |
|---|---|---|
| `sqrt(-1)` inside a valid protected region, zero-initialized call metadata, String used only in the handler | Accepted, String unrooted | Accepted, String rooted |
| `sin(-1)` in that same graph | No root | No root |
| Cast to an unrelated class, immediately read a field | Accepted | Rejected |
| Optional field with a nil bit but scalar destination | Accepted | Rejected |

The [effect query](https://github.com/FrancescoK/spinel/blob/79f935c06bb89fc7983a18c10d414dcfad0558b5/src/lir.c#L409) trusts a second bit supplied by lowering while the [verifier](https://github.com/FrancescoK/spinel/blob/79f935c06bb89fc7983a18c10d414dcfad0558b5/src/lir.c#L1298) infers arity from enum order. Both facts belong to the operation. [One list](https://github.com/FrancescoK/spinel/blob/7e0b850818072cd9f3f446bf6305af01979d62a4/src/builtin_math.inc) supplies all 26 ordinary Math signatures, effects and C helpers to planning, verification, GC and both emitters. It removes the fallback to `sqrt` for an unknown operation. The old specialized argument handling for complex square roots and two-argument logarithms stays. Inference still has broader result rules, including special cases for boxed and complex arguments.

[Cast verification](https://github.com/FrancescoK/spinel/blob/7e0b850818072cd9f3f446bf6305af01979d62a4/src/lir.c#L1459) uses frozen parent links. A widening cast needs ancestry. A narrowing cast needs a switch reading the same SSA receiver, and every incoming case must establish the destination class. A default edge is insufficient. The self-tests swap the receiver, add an incompatible base-class key and route the default into the arm. Keep this conservative rule until CFG transformations need a more general proof. Field verification now checks the receiver type, nil bit and representation for consistency. The actual layout still comes from trusted Layer 1 snapshots.

### Medium • Preserve the purpose of conversion

[Five native methods](../../review/v56/probes/nil-index.rb) cover `String#[]`, `slice`, `getbyte`, a nil length and a length with side effects. Ruby raises `TypeError` with `no implicit conversion from nil to integer`. [Generic unwrapping](https://github.com/FrancescoK/spinel/blob/79f935c06bb89fc7983a18c10d414dcfad0558b5/src/lir_emit.c#L520) instead reports `nil can't be coerced into Integer`. Legacy gets the message right and skips the last length effect.

[The native experiment](https://github.com/FrancescoK/spinel/blob/7e0b850818072cd9f3f446bf6305af01979d62a4/src/lir_lower.c#L769) uses a checked integer-index conversion and the existing `sp_oint_arg`. [Legacy](https://github.com/FrancescoK/spinel/blob/7e0b850818072cd9f3f446bf6305af01979d62a4/src/codegen_call_recv.c#L9502) reuses its ordered operand handling even when the receiver is known non-nil. Both now preserve the last effect. Before adding another conversion, put the argument role on the Layer 1 primitive or parameter contract. Keep arithmetic, index conversion and nil-receiver failure distinct.

[Numeric conversions](../../review/v56/probes/floats.rb), [domain errors](../../review/v56/probes/math.rb), [hash membership](../../review/v56/probes/keys.rb) and [overridden equality](../../review/v56/probes/eq.rb) matched Ruby on the exercised shapes. The equality callers declined, as did some hash key representations. The [promoted integer control](../../review/v56/probes/wide.rb) stayed on legacy for the reader and writer. Keep the negative selection tests. The fallback results establish semantics only for those inputs.

## What I would land

1. **Take the verifier and Math changes in small commits.** Enforce the field and cast invariants. Derive Math effects from one immutable descriptor. Keep the missing-unwind experiment below as a separate blocker for exception regions. Correct Math metadata cannot repair a missing exceptional edge.
2. **Land the receiver and writer changes with the executable regressions.** Keep the successful default and LIR runs as independent requirements. Use actual calls, including the two-class boxed shape. Add the remaining storage adaptations, route the uniform fallback through the same plan, then delete its per-class lookup. Keep only the genuinely general binder on the older route.
3. **Finish the default Range fix before widening coverage.** The [new iterator plan](https://github.com/FrancescoK/spinel/blob/79f935c06bb89fc7983a18c10d414dcfad0558b5/src/call_plan.c#L29943) declines an overridden `each` but the [executed probe](../../review/evidence/v56-probes.txt) still prints `[2, 3]` and `[]` where Ruby prints `[43]` and `[42]`. The [golden test](https://github.com/FrancescoK/spinel/blob/79f935c06bb89fc7983a18c10d414dcfad0558b5/test/lir_prototype.rb#L1341) skips this call in its usual invocation. Require the actual output.
4. **Gate the default switch on retirement and measured cost.** For each family, require both a positive native and a negative fallback test, GC stress, and an identified old decision that disappears. Compare compilation time, generated code size, GC roots and execution time before enabling the backend by default.

This is a prototype. The [Math](../../review/v56/math.patch) and [initial writer](../../review/v56/writer.patch) extractions together remove 44 lines net. The full experiment, with dispatch, verifier checks and built-in self-tests, changes 15 files under `src/` by **+639 / −447**. The seven legacy codegen files account for **+103 / −91**. This improves ownership and catches real errors, but it does not yet shrink legacy overall. I would require the uniform fallback deletion in step 2 before calling that migration complete.

## Reproducing v5.5 and v5.6

On arm64 macOS with Ruby 4.0.10 the golden test matched byte for byte. [All 128 selected tests](../../review/v56/sample.txt) passed with effect checking in normal and GC stress/verify runs. Benchmarks were translated only. [105 related tests](../../review/v56/related.tsv) passed in both backends in both modes. Two also occur in the selected sample. [Sixteen differential probes](../../review/v56/probes.before) had four default and four opt-in mismatches across five files before the changes. [All passed afterward](../../review/v56/probes.after), including the alias and frozen-object controls. These comparisons use status and stdout, including rescued exception text. The full repository suite and performance gates remain open.

[Generated C comparisons](../../review/v56/changes.txt) found no default changes from v5.4 to v5.6 after normalizing checkout roots. The two initial extractions produced identical C in both modes across all 301 files. With the [index](../../review/v56/index.patch) and [field](../../review/v56/field.patch) experiments added, only the two targeted index probes changed, both under `--lir`. The complete prototype changes six default and one opt-in translation in the 285-file sample. No sample selection changed. The three changed default tests also passed directly in both modes. Some benchmark builds now root additional receiver temporaries, including the point and normal in `bm_ao_render.rb`. Tighten that with a proof of operand stability before claiming a performance win.

Start in a disposable clone of the fork with `origin/lir-v5-review` available. The [compiler commits](https://github.com/FrancescoK/spinel/compare/79f935c06bb89fc7983a18c10d414dcfad0558b5...7e0b850818072cd9f3f446bf6305af01979d62a4) include four regression fixtures with Ruby-derived output. The review branch stores the evidence separately to preserve this document's URL.

```sh
git switch --detach 7e0b850818072cd9f3f446bf6305af01979d62a4
git restore --source=origin/lir-v5-review --worktree -- review
make -j5 bin/spinel lib/libspinel_rt.a lib/libspinel_rt_mt.a \
  packages/json/sp_json.o packages/strscan/sp_strscan.o packages/stringio/sp_stringio.o
ruby test/lir_prototype.rb | diff -u test/lir_prototype.rb.expected -
LANE=--check-lir-effects ruby review/sample.rb | sort | diff -u review/v56/sample.txt -
python3 review/v56/related.py | diff -u review/v56/related.tsv -
ruby review/check.rb $(ls review/v56/probes/*.rb | grep -v wide) \
  | sed 's/[[:space:]]*$//' | diff -u review/v56/probes.after -
cc -O2 -ffunction-sections -fdata-sections -Wl,-dead_strip -Isrc -Ibuild/csrc \
  -Ivendor/prism/include review/v56/contracts.c src/lir.c src/types.c -o build/contracts
build/contracts | diff -u review/v56/contracts.after -
```

Run [coverage.py](../../review/v56/coverage.py) with the v5.4, v5.5 and v5.6 compiler paths in order. Run [compare.py](../../review/v56/compare.py) with v5.4, v5.6, the initial extractions, the four patches together and the final compiler. Build the intermediate binaries on v5.6, applying `math.patch` and `writer.patch` before `index.patch` and `field.patch`. Keep compiler copies beside their own `bin/spinel` so each can find its runtime. Run `wide.rb` separately with `--int-overflow=promote`.

---

## Historical review at v5.3 and the iterator draft

**Keep Path A and land the verified core behind the flag. Split the exception and iterator work out of that landing.** Whole-method selection, typed SSA values, block arguments, explicit storage and a separately testable frame planner are good foundations. The next investment should be shared decisions about Ruby semantics. The updated block migration fixes a parameter-binding regression. In the reviewed draft, both native and legacy Range traversal bypass a user-defined method. A separate exception experiment shows that two individually plausible descriptions of control flow can disagree about whether a String needs a GC root.

This review covers [v5.3](https://github.com/FrancescoK/spinel/commit/f3f2fa68a490415bdb853ec432279862bfcaa627) and the [v5.4 draft](../../review/snapshots/v54-draft.patch), including the updated `redo` logic and golden tests. The draft identifiers `653438f484`, `86c5511cfb` and `d89ce2bd29` refer to local snapshots. The [reproduction instructions](#reproducing-the-review) explain how to reconstruct them from the fork. The first two snapshots have identical compiler sources.

| Decision at the draft revision | Evidence |
|---|---|
| Take the core and the Array migration pattern | All 467 previously native entries on the fixed sample stay native. Another 199 previously declined entries now select LIR. Both 8,000-update String shapes use two pointer roots. |
| Fix before taking iterators | A Range fast path bypasses the program’s `each`. The [iterator experiment](../../review/iterator.patch) guards selection and simplifies the corrected `redo` path. The draft’s golden test passes. |
| Require before taking exception regions | A verified graph can lose a handler-only root. Verify the relationship between `TRY`, landing pads, pops and GC successors. A [verifier experiment](../../review/contracts.patch) rejects the malformed graphs without changing the paired sample. |
| Keep the default switch gated | The full runtime, performance and retirement gates remain open. No new native output regression surfaced in the v5.3 pinned runs. Shared legacy failures and invalid IR accepted by the verifier are separate results. |

## 1. Iterator semantics belong in the plan

[Probe output for each snapshot and the experimental guards](../../review/evidence/iterator-probes.txt) includes Ruby and both compiler paths.

### High • Dispatch must include the operation that drives iteration

[Reopen `Range#each` to yield 42](../../review/probes/range-each.rb). Then `(1..2).map { |i| i + 1 }` should produce `[43]` and `select { |i| i > 5 }` should produce `[42]`. Both default Spinel and the draft’s native methods return `[2, 3]` and `[]`. v5.3 declines both methods, so this is inherited behavior that the new lowering would preserve.

In the draft, `cplan_iter` checks the written selector against the hierarchy, then `lower_iter_call` synthesizes an integer walk. The lookup for `map` alone cannot prove that `Enumerable` will use builtin iteration. The default generated C goes through `sp_range_to_ia` and makes the same assumption. The compiler already distinguishes direct traversal and calls through `each` for [frame accounting](../../src/analyze.c#L54182).

The experimental guard makes the two methods decline. **That only protects LIR selection. The fallback still gets the answer wrong.** Resolve the traversal in Layer 1 before either fast path commits. For an overridden `each`, route through the actual yielding method and collect its values. A conservative refusal can cover unsupported shapes until that dispatch works. Include the [Array control](../../review/probes/array-each.rb) where `each_with_index` observes the override but `Array#map` still visits the original elements. A blanket veto on every method of a reopened class would discard valid work.

### Resolved in the golden test • Keep both nullable shapes

The draft’s golden run matches byte for byte. [All 12 requested entries](../../review/evidence/conditional-trace.txt) select LIR. A small fixture edit matters here. With `a = [1] if flag`, the local has a typed nullable Array representation. In the previous fixture at `86c5511cfb`, `a = flag ? [1] : nil` reached the planner as [`poly#map/0`](../../review/evidence/iterator-trace.txt). Both the safe and strict calls declined. Testing for nil excludes nil on the call arm but cannot establish an Array representation for an arbitrary boxed receiver.

The [fixture experiment](../../review/fixture.patch) passes the full golden comparison with the iterator patch. It keeps the current assertions, restores the conditional expressions as explicit fallback tests and adds [a conditionally initialized Array ivar](../../review/probes/nullable-map.rb). Both ivar methods lower natively. They return `[2, 3]` for a present receiver, return nil through safe navigation and report `:map` for the strict nil call. When Layer 1 proves a typed non-nil arm for the boxed join, move those fallback assertions into the native group. Keep the behavioral assertions in either case.

### Resolved during review • Keep the parameter-binding regression test

The [bounded reproducer](../../review/probes/redo.rb) prints `5` in Ruby 4.0.10 and default Spinel. With the earlier draft `d89ce2bd29`, `once` selects LIR and prints `0` in both ordinary and stressed runs.

```ruby
def once(n)
  sum = 0
  again = true
  n.times do |x|
    if again
      again = false
      x += 5
      redo
    end
    sum += x
  end
  sum
end
p once(1)
```

The earlier draft sent `redo` to the body, past the element load and local reset. The AST also contains a synthetic `x = P_x` at the front of that body. [The dump](../../review/evidence/redo.lir) shows `bb6` writing slot 3, then jumping to `bb3` where the first two instructions copy slot 4 back over it. A loop that uses the updated parameter itself to decide when to stop can run forever. I stopped such a run and kept the bounded case for regression testing.

The legacy implementation already documents the rule in [`block_param_rebind_len`](../../src/codegen_stmt.c#L23908) and [the existing test](../../test/redo_block_keeps_writes.rb). The updated draft now passes the bounded case in both lanes. It uses that helper to lower the marked prefix once per yield in the binding block. [The new dump](../../review/evidence/redo-fixed.lir) moves the copy to `bb2` and keeps the poll in `bb3`. The same method stays native and prints `5`. The draft duplicates the statement loop to skip the prefix. My [smaller variant](../../review/iterator.patch) passes a start index to the existing statement lowerer and declines a synthetic-only prefix. For the landing, move the helper out of codegen into a shared block-entry contract with parameter slots, local reset slots, rebind prefix and first user statement. Use it from both paths. Preserve the prefix boundary even when statements are folded.

### What the draft gets right

No iterator opcode is needed. A header with a block argument, a live Array length read, a binding block, body, step and exit express the useful cases. An inclusive endpoint check before advancing handles integer limits. Keep that machinery in lowering. Move the Ruby decisions now spread across the enum, name checks and `is_map` / `is_filter` / `is_pred` into facts both emitters consume.

| Shared fact | What the CFG does with it |
|---|---|
| Traversal and its dispatch dependencies | Evaluate receiver and bounds once. Preserve the source selector for nil. Choose direct indexing, integer stepping or a user yield. |
| Binding and re-entry | Bind and reset exactly once per yield. `redo` enters after the prefix. `next` passes its value to the step. |
| Result and exit contract | Carry the original element for a filter, the block result for a map, or short-circuit a predicate. Merge normal completion and `break` at the result type. |
| Cleanup depth and capture policy | Only cross supported regions. Keep captured cells and nonlocal exits on the old path until the representation is explicit. |

Start with `Integer#times`, including reassignment, shadowing, locals, `next`, `break` and `redo`. Have legacy and LIR consume the same entry and dispatch facts there. Then take live Array traversal, then the collectors and predicates. The draft adds over 600 lines to lowering and has no legacy consumer of `cplan_iter`. That is a reasonable experiment and a poor unit of migration under the proposal’s own first rule.

## 2. Verify the exception stack before computing roots

**High • A malformed exception region passes every stage and changes the root set.** This is a fault-injection result. I have no Ruby program that causes v5.3 to generate this malformed graph.

[The standalone harness](../../review/contracts.c) builds a mutable String before `TRY`. The protected block divides by zero, allocates a different String on its normal path and returns it. Only the handler returns the first String. It runs structural verification, simplification, full verification, root computation, frame planning and frame verification in order. Built-in self-tests pass throughout.

| Graph or plan | v5.3 | With the experimental check |
|---|---|---|
| Intact protected body | Accepted, held String rooted | Same |
| Remove only the body’s `unwind_bb` | **Accepted, root lost** | Rejected |
| Omit `EXC_POP` on return or omit `EXC_LAND` | Both accepted | Both rejected |
| Force the plan to inline the rooted allocating producer | Accepted | Rejected |
| Interpolation append into a frozen empty literal | Accepted | Rejected |
| Mutable empty buffer control | Accepted | Accepted |

See [before](../../review/evidence/contracts.before), [after](../../review/evidence/contracts.after) and [the patch](../../review/contracts.patch). The underlying issue is that [`TRY` emission](../../src/lir_emit.c#L833) installs a real setjmp target, while [GC liveness](../../src/lir.c#L1574) separately reads `unwind_bb`. [Verification](../../src/lir.c#L1443) checks the individual shapes. A valid block number or `-1` proves too little about which handler is active when a call raises.

The patch checks entry, propagates the active handler over ordinary edges, checks the landing and its parent, models pops and requires balanced returns. I would use this as a bridge to **one verified region model**. Let a region reference a parent and a landing. Derive exception successors from the active region of each potentially raising operation. Either split blocks at region changes or explicitly track the position of each change. A block-wide label is insufficient if an instruction can raise after a pop. An `invoke` terminator per individual helper can wait while this invariant holds.

Before broadening the spike, also verify rescue enter/exit balance, saved exception identity, ensure slot pairing, the distinct return/normal/reraise payloads, and root and rescue depths on exits. The experiment does not prove these. Retain the [modified-local and parameter](../../review/probes/clobber.rb) and [cause propagation](../../review/probes/cause.rb) tests, which pass in native code. Exercise nested cleanup, handler-only values and GC during reraising as support grows.

### Treat the frame plan and builder modes as verifiable inputs

- [Frame verification](../../src/lir.c#L2049) checks home sharing. A corrupted `inlined` bit can still suppress materialization of a rooted producer. The experiment checks producer identity, purity and rooting. Also validate alias exclusions, use and depth limits, and derived root counts. In particular, keep the test independent of the planner’s decision.
- [String append](../../src/lir_emit.c#L502) uses one numeric field for a Ruby send, a nil-skipping builder operation and a builder operation that may set the binary encoding. The latter two omit the user-send checks. The patch verifies the builder starts as a present, mutable, empty String. Allocation provenance alone cannot show that no earlier store or call has exposed it. Make construction an explicit, bounded initialization phase with checked uses until publication. Apply that invariant to [Hash initialization](../../src/lir.c#L1090) as well.

## 3. What to keep and what to consolidate

**Keep the compiler-independent analyses.** Descriptors and a separate frame plan make verifier and GC experiments possible with `lir.c` and `types.c` alone. The old malformed-operation checks now pass. The [mutated `Symbol#id2name` row](../../review/effects.py) is correctly [rejected](../../review/evidence/effects.txt) when its implicit handle wrapper allocates under `NO_GC`. The [scale probe](../../review/frames.sh) reproduced [two physical pointer roots](../../review/evidence/frames.txt) for both guarded and straight-line updates. The previous straight-line result was 8,001. These are substantial improvements. Cross-block home reuse can wait for a measured need.

**Keep the Array family as the migration template.** [The three-selector suite](../../review/array_push.rb) passes both backends in normal and stressed execution. The native operation returns the held receiver, retains the selector for nil errors and distinguishes literal initialization from a send. Shared planning, payload adaptation and formatting pay down legacy work before scripts and wrappers move. Continue to decline whole methods when a contract is missing. Embedding the old expression emitter inside a native body would reintroduce evaluation and root ownership questions at every such boundary.

**The new families need the same ownership discipline.** Removing string comparisons from the lowerer is useful, but a branch over an enum can still duplicate Ruby semantics. For each family, require a named legacy decision that disappears, a test of the shared contract, and an explanation of what still prevents the old emitter from being removed.

| Area | Remaining duplication or coupling | Smallest useful change |
|---|---|---|
| Kernel output | [Lowering](../../src/lir_lower.c#L1249) interprets `KF_HELD`, scans classes, checks the main chain, stdout and inspection, then reconstructs `p` results. [Layer 1](../../src/call_plan.h#L2832) intentionally leaves part of this unresolved. | Give both consumers one resolution with target, stream restrictions, argument evaluation order and return shape. Keep sequencing, boxing and construction in LIR. Remove the local hierarchy walk. |
| Interpolation | [Lowering](../../src/lir_lower.c#L1911) decides conversion overrides, nil, when a nested segment completes and which part determines encoding. | Plan conversions and grouping once, then emit held values and a shared encoding-aware builder. Keep dynamic encoding decisions in the runtime. Treat the new handle `sp_String_plus` and legacy `sp_String_plus_cstr` as two entry points until a shared consumer is demonstrated. |
| Indexed assignment | [Conditional](../../src/lir_lower.c#L821) and [operator writes](../../src/lir_lower.c#L931) repeat receiver, key, read representation and dispatch rules. | Share the read/modify/write plan. Evaluate the receiver and key once and read the payload at each use. Keep the assigned result distinct from the setter’s ABI result. |
| Core and printer | [Slot snapshots](../../src/lir_lower.c#L471) can contain generated C guards. The [dumper](../../src/lir_emit.c#L930) retains a borrowed scope. [Printing](../../src/lir_emit.c#L475) also writes `g_tu_poly_values` at lines 475, 525 and 530. | Keep borrowed diagnostic data and C spelling in a side table. Return required translation-unit features to the driver. Test repeated emission with fresh feature state. The analysis core is independent today. The complete pipeline still has compiler state. |

### Ruby is the final oracle

These [differential probes](../../review/evidence/probes.txt) distinguish legacy parity from language behavior.

- [A mutable Hash key](../../review/probes/assign.rb) starts as `"a"` with value 2. The RHS of `h[k] += (k << "!"; v)` mutates the key. Ruby and native LIR keep `"a" => 2` and add `"a!" => 5`. Default Spinel replaces the old value. This is a concrete reason to keep the key handle alive through RHS evaluation.
- The [36-pair interpolation matrix](../../review/probes/mix.rb) matches Ruby in LIR across six forms. Legacy differs on some combinations. Separately, [a binary Symbol](../../review/probes/encoding.rb) made from byte 255 interpolates as UTF-8 in both paths where Ruby gives ASCII-8BIT. Check encoding preservation through symbol creation and conversion before adding more static heuristics.
- [`undef puts`](../../review/probes/undef.rb) should raise `NoMethodError`. Both builds print `99`. [The golden test](../../test/lir_prototype.rb#L1148) asserts that lowering declined, but executes the call only with over 999 arguments. Keep that selection assertion and add an executed rescue case. Fix the fallback separately.

## 4. Coverage and debt on comparable inputs

The [pinned sample](../../review/sample) contains 210 tests and 75 benchmarks. Each row counts trace entries, including specializations. The last column counts tests with a native entry whose executable matched the checked expectation in both runs. Benchmarks were translated only. A selected test can still execute legacy methods.

| Version | Native entries | Files with native code | Tests passing both runs |
|---|---:|---:|---:|
| [v4 baseline](../../review/evidence/entries.tsv) | 467 / 1,566 (29.8%) | 137 | Historical selection data only |
| [v5.3](../../review/evidence/normal.tsv) | 667 / 1,568 (42.5%) | 166 | 124 / 124 |
| [v5.3 with integer promotion](../../review/evidence/promote.tsv) | 512 / 1,560 (32.8%) | 142 | 110 / 110 |
| [v5.4 draft](../../review/evidence/iterator.tsv) | 683 / 1,568 (43.6%) | 172 | 127 / 127 |

[Joining by file and C entry](../../review/evidence/entries.tsv) accounts for all 200 additional native entries since v4. Of the 199 conversions, 165 are in tests and 34 in benchmarks. Two entries are new, one native and one legacy. Promotion changes the entry population. The [iterator draft delta](../../review/evidence/iterator-delta.tsv) adds 16 native entries, retains all 667 and changes 28 other first-refusal reasons. That delta includes `to_s`. At v5.3 the largest first refusals are `builtin-row` (354) and `call-block` (182). They are not forecasts of the number gained by implementing the first missing operation.

- I built the compiler and both runtime archives, checked v5.3’s golden output, and ran selected tests at `-O0` with `--check-lir-effects`, then with `SPINEL_GC_STRESS=2 SPINEL_GC_VERIFY=1`. The sample runner compares translation and executable selection. The verifier patch preserved all v5.3 normal-lane traces and outcomes. The iterator experiment preserved the draft’s full sample trace.
- A [focused v5.3 run](../../review/evidence/focused.tsv) covered 136 selected fixtures around output, interpolation, exceptions, indexing and related changes. 135 matched the checked files. `poly_io_print_puts.rb` emits CRLF where its checked file has LF. Both compilers matched Ruby byte for byte in a separate run. This set overlaps the sample.
- The [translation sweep](../../review/evidence/translations.txt) covered 15,434 top-level test files with expectations. The stock and hardened v5.3 compilers had identical per-file counts and statuses. The only refusal, `promote_rational_bignum.rb`, also occurs without LIR and translates with promotion. This sweep does not compile or run the generated C.
- Under `src/`, v4 (`88ef6ecce6`) to v5.3 is **+3,610 / −1,222**, including the infrastructure. The v5.3 slice alone is **+583 / −23**. The updated draft adds **+845 / −23** more. A new compiler pass has a legitimate fixed cost. The concern is paying for full dispatch and adaptation logic a second time for each new family. Report the old branches retired separately from the cost of the new pass.

## 5. Landing sequence

1. **Reconcile the design note with the implementation.** Section 2 still calls promotion and runtime checking open and describes the old String helper. Section 6 reports earlier experiments. Its 5,844-line subtotal is now 6,808 lines at v5.3 across the same four files. Pin a commit, manifest, flags, reason histogram and default-path diff per measurement. The seed-7 300-program report is a different population.
2. **Take shared work independently.** Preserve the Array, zero-template and effect fixes. Isolate legacy corrections for Range traversal and Kernel output with executable Ruby comparisons. Move the relevant plan decisions ahead of the old fast paths so a fallback is meaningful.
3. **Land the small opt-in core.** Keep validated typed values, ordinary slots, control flow, supported calls and the frame planner. Include the malformed-graph tests. Carry source and diagnostic metadata separately where practical. Decline unsupported methods at their boundary. Keep exception lowering separate until the region invariant is enforced.
4. **Migrate one loop family and one output family at a time.** Use the contracts above. Measure native gains, changed refusals, default C, legacy decisions removed, and live roots. Keep a test that deliberately exercises the fallback. Retire a legacy driver only after its remaining callers, including script bodies, blocks and wrappers, have migrated.
5. **Leave the default unchanged until D6.** I did not repeat the full test and Ruby spec matrix, Optcarrot, instruction counts or `make scale-test`. The note’s own `bm_point_in_polygon` ratio of 1.0164× still exceeds the stated no-regression gate. Explaining the missing hoist and poll batching identifies the next performance experiment.

## Reproducing the review

The branch [`lir-v5-review`](https://github.com/FrancescoK/spinel/tree/lir-v5-review) contains the v5.3 compiler, [standalone contract harness](../../review/contracts.c), [patches and probes](../../review), [iterator comparisons](../../review/evidence/iterator-probes.txt) and [per-file evidence](../../review/evidence). The only additions over v5.3 are the review and its materials. Use a disposable checkout with a full history for the experiments.

```sh
# From the review clone on macOS, with Prism and RBS available
make -j5 bin/spinel lib/libspinel_rt.a lib/libspinel_rt_mt.a
ruby test/lir_prototype.rb | diff -u test/lir_prototype.rb.expected -
ruby review/array_push.rb
sh review/frames.sh
cc -O2 -ffunction-sections -fdata-sections -Wl,-dead_strip -Isrc -Ibuild/csrc \
  -Ivendor/prism/include review/contracts.c src/lir.c src/types.c -o build/contracts
build/contracts | diff -u review/evidence/contracts.before -
OPT=-O0 LANE=--check-lir-effects ruby review/sample.rb
OPT=-O0 LANE="--check-lir-effects --int-overflow=promote" ruby review/sample.rb
ruby review/inventory.rb
```

For the hardening experiment apply [`contracts.patch`](../../review/contracts.patch) on the review branch, rebuild and compare to [`contracts.after`](../../review/evidence/contracts.after). Start the iterator experiment from a clean clone of the fork. The following commands reconstruct the exact draft used for the measurements. The original draft patches belong on this snapshot. The final v5.4 release already contains additional changes.

```sh
git clone --branch lir-v5-review https://github.com/FrancescoK/spinel.git spinel-review
cd spinel-review
git switch --detach 2568297405e15c7dc494011ed27f5c3b75c8c42b
git show lir-v5-review:review/snapshots/v54-draft.patch | git apply --index
test "$(git write-tree)" = 8268be6330f20006720eec5c6f298564a82f4d75
git restore --source=lir-v5-review --worktree -- review
make deps
make -j5 bin/spinel lib/libspinel_rt.a lib/libspinel_rt_mt.a
ruby review/check.rb review/probes/{redo,range-each,array-each,iterations,nullable-map}.rb
ruby test/lir_prototype.rb | diff -u test/lir_prototype.rb.expected -
```

Run the commands in Bash or Zsh. Apply [`iterator.patch`](../../review/iterator.patch) and [`fixture.patch`](../../review/fixture.patch) together, rebuild and repeat the two Ruby checks. The Range mismatch remains visible through the fallback. For historical comparisons, start from the reconstructed draft and apply either [the boxed-local fixture](../../review/snapshots/boxed-local.patch) for `86c5511cfb` or [the earlier compiler changes](../../review/snapshots/before-redo.patch) for the `d89ce2bd29` version of `src/`. These are independent comparisons.

To reproduce the follow-up, use a clean checkout of `79f935c06bb89fc7983a18c10d414dcfad0558b5`, restore the review directory as above and repeat the normal-lane checks. Run `ruby review/check.rb review/probes/{range-each,redo,nullable-map,undef,assign,encoding}.rb` for the targeted comparisons. Keep the two iterator patches on their draft base.
