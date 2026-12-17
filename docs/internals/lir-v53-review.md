# Spinel LIR review • v5.3 and the iterator draft

[#7100 phase 2](https://github.com/matz/spinel/issues/7100) · 17 December 2026 · [Design note](lir-design.md) · [Patches, probes and evidence](../../review)

**Keep Path A and land the verified core behind the flag. Split the exception and iterator work out of that landing.** Whole-method selection, typed SSA values, block arguments, explicit storage and a separately testable frame planner are good foundations. The next investment should be shared decisions about Ruby semantics. The updated block migration fixes a parameter-binding regression. In the reviewed draft, both native and legacy Range traversal bypass a user-defined method. A separate exception experiment shows that two individually plausible descriptions of control flow can disagree about whether a String needs a GC root.

This review covers [v5.3](https://github.com/FrancescoK/spinel/commit/f3f2fa68a490415bdb853ec432279862bfcaa627) and the [v5.4 draft](../../review/snapshots/v54-draft.patch), including the updated `redo` logic and golden tests. The draft identifiers `653438f484`, `86c5511cfb` and `d89ce2bd29` refer to local snapshots. The [reproduction instructions](#reproducing-the-review) explain how to reconstruct them from the fork. The first two snapshots have identical compiler sources.

## Follow-up on v5.6

I rechecked the highest-priority findings at [`79f935c06b`](https://github.com/FrancescoK/spinel/commit/79f935c06bb89fc7983a18c10d414dcfad0558b5). This was a targeted check. The architectural review below is pinned to v5.3 and the v5.4 draft.

1. **Fix exception verification first.** [The harness](../../review/contracts.c) still loses the root when the unwind edge is missing. The [hardening experiment](../../review/contracts.patch) applies to v5.6 and reproduces the same [rejections](../../review/evidence/contracts.after). Start with a failing negative test in the compiler and derive liveness from verified region membership.
2. **Finish the Range migration on the default path.** [The new plan](https://github.com/FrancescoK/spinel/blob/79f935c06bb89fc7983a18c10d414dcfad0558b5/src/call_plan.c#L29943) checks for an overridden `each`. LIR now correctly declines the two affected methods. The [golden test](https://github.com/FrancescoK/spinel/blob/79f935c06bb89fc7983a18c10d414dcfad0558b5/test/lir_prototype.rb#L1341) skips executing that call unless given over 999 arguments. In the [executed probe](../../review/evidence/v56-probes.txt), both builds still produce `[2, 3]` and `[]` where Ruby returns `[43]` and `[42]`. Require the actual output and share the traversal decision with legacy before adding more iterator families.
3. **Measure retirement alongside coverage.** The golden test passes. On the [same 285 files](../../review/sample), v5.6 selects **740 / 1,568** entries (47.2%) across 177 files. [All 128 selected tests](../../review/evidence/v56.tsv) passed in normal and GC stress/verify runs with effect checking enabled. Benchmarks were translated only. [All 683 entries from the draft stay native, with 57 gains](../../review/evidence/v56-delta.tsv). From v5.3 to v5.6, `src/` changed by 2,395 insertions and 47 deletions. The next family should identify a legacy decision it can remove.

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
