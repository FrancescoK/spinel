# spinel: not-cruby -- exercises bin/spinel --lir and --dump-lir directly.
require "tmpdir"

FIXTURE = <<~'RUBY'
  class Counter
    def initialize(base, label)
      @total = base
      @label = label
    end

    def add_and_tag(delta, suffix)
      @total += delta
      @label = @label + suffix
      @total + @label.length
    end

    def total
      @total
    end

    def label
      @label
    end

    def total=(v)
      @total = v
      999
    end

    private

    def secret_val
      @total * 2
    end
  end

  class PrivNew
    def initialize(x)
      @x = x
    end
    def x
      @x
    end
    private_class_method :new
    def self.make(x)
      new(x)
    end
  end

  class MaybeArr
    def initialize(fill)
      @arr = [1, 2, 3] if fill
    end

    def safe_nav_and_sc(flag)
      x = 10
      v1 = flag && (x = 20; x + 5)
      v2 = (!flag) || (x = 30; x + 1)
      n1 = @arr&.size
      [v1, v2, x, n1, @arr.nil?]
    end

    def raw_size
      @arr.size
    end
  end

  def arith_and_flow(n)
    sum = 0
    i = 0
    while i < n
      i += 1
      next if i == 3
      break if i > 7
      sum += (i * 2 - 1)
    end
    sum
  end

  def unless_until_and_ops(flag, x)
    return -x unless flag
    acc = 0
    k = 0
    until k >= 4
      acc += (x ^ k) | 1
      k += 1
    end
    tag = :ok
    [acc, tag == :ok, ~0]
  end

  def expr_hash_set_order(h, x)
    r = (h[x] = [x = 2, 10, 20].size)
    [r, h[1], h[2], x]
  end

  def hash_or_and_write_order(h, x)
    r1 = (h[x] ||= [x = 2, 10, 20].size)
    r2 = (h[1] ||= (x = 99; [1, 2].size))
    r3 = (h[1] &&= [1, 2, 3, 4].size)
    [r1, r2, r3, h[1], h[2], x]
  end

  def hash_lit_side_effect_key
    x = 0
    h = { (x += 1) => [x, x + 10].size + x, (x += 1) => [x, x + 10, x + 20].size + x }
    [h[1], h[2], x]
  end

  def array_index_or_write(a, idx)
    r1 = (a[idx] ||= [idx = 9, 42].last)
    a[0] &&= [1, 2, 3, 4, 5].size
    [r1, a[0], a[1], idx]
  end

  def object_and_direct_call(seed)
    c = Counter.new(seed, "hi")
    n1 = c.add_and_tag(5, "!")
    n2 = c.add_and_tag(7, "?")
    [n1, n2, c.total, c.label]
  end

  def and_write_miss_and_nil_store(h, a)
    m1 = (h[99] &&= 5)
    m2 = (a[99] &&= 6)
    h[7] = h[99]
    a[2] = a[99]
    a << a[99]
    arr = [a[99], 10]
    hsh = { 1 => h[99], 2 => 20 }
    [m1, m2, h[7], a[2], a.size, arr[0], arr[1], hsh[1], hsh[2]]
  end

  def post_test_loop_once
    n = 0
    begin
      n += 1
    end while false
    n
  end

  def float_assign_returns_rhs(f)
    r = (f[0] = 3)
    [r, f[0]]
  end

  def str_len_helper(s)
    s.length
  end

  def unbox_across_live_gc(flag, x)
    s = "keep_" + "me"
    y = flag ? str_len_helper(x) : 0
    s + (y == 2 ? "_yes" : "_no")
  end

  def eq_miss(a)
    [a[99] == 5, a[99] != 5, 5 == a[99], a[99] == a[98], a[0] == 1, a[0] == a[0]]
  end

  def opt_add_miss(a)
    a[99] + 1
  end

  def catch_opt_add_miss
    opt_add_miss([1, 2])
  rescue NoMethodError
    :caught_opt_nomethod
  end

  def fallback_with_rescue(n)
    10 / n
  rescue ZeroDivisionError
    -1
  end

  def float_inf_and_int_min
    [1e1000, -9223372036854775808, -0.0, 1.0 / -0.0]
  end

  def setter_returns_rhs(c)
    r = (c.total = 77)
    [r, c.total]
  end

  def call_private_bad(c)
    c.secret_val
  end

  def call_priv_new_bad(x)
    PrivNew.new(x)
  end

  def catch_vis_errors(c)
    a = begin
      call_private_bad(c)
    rescue NoMethodError
      :priv_err
    end
    b = begin
      call_priv_new_bad(3)
    rescue NoMethodError
      :new_err
    end
    [a, b, PrivNew.make(5).x]
  end

  def shift_checked(x, n)
    [x << n, x >> n]
  end

  def int_flt_precision_cmp(a, b)
    [a == b, a != b, a < b, a > b]
  end

  def early_return_in_expr
    a = [1, (return 10; 2), 3]
    a.size
  end

  def poly_key_hash_lookup(h, k)
    [h[k]]
  end

  def catch_nil_recv(h)
    h.raw_size
  rescue NoMethodError
    :caught_nil
  end

  def opt_return_lookup(h, k)
    h[k]
  end

  $lir_g_acc = 0
  def gvar_slot_ops(n)
    $lir_g_acc += n
    prev = $lir_g_acc
    $lir_g_acc ||= 1
    [prev, $lir_g_acc]
  end

  def int_case_switch(x)
    r = case x
        when 1, 2
          x * 10
        when 2, 3
          999
        when 4
          x + 100
        else
          -1
        end
    r + 1
  end

  def both_arms_return_if(flag, n)
    if flag
      return n * 2
    else
      return n + 3
    end
  end

  def builtin_ops_demo(n, f, s, a, h)
    a.push(n)
    [n.abs, n.zero?, n.even?, n.odd?, f.abs, f.zero?,
     s.bytesize, s.empty?, a.empty?, a.first, a.last, h.empty?, h.size]
  end

  def while_break_val(limit)
    i = 0
    found = while i < limit
      i += 1
      break i * 10 if i == 3
    end
    [found, i]
  end

  class OptIvar
    def set(flag, n)
      @x = n if flag
    end
    def get
      @x
    end
  end

  class IvarTrack
    def set_x(v)
      @x = v
    end
    def set_y(v)
      @y = v
    end
  end

  class NumEq
    def initialize(v)
      @v = v
    end
    def v
      @v
    end
    def ==(o)
      @v == o.v
    end
  end

  class CmpBox
    include Comparable
    def initialize(v)
      @v = v
    end
    def v
      @v
    end
    def <=>(o)
      @v - o.v
    end
  end

  def delegated_ops_check(a, b, c1, c2)
    [a != b, a != a, c1 < c2, c1 <= c2, c1 > c2, c1 >= c2]
  end

  def bigval_guards(x)
    r = case x
        when 100000000000000000000
          1
        else
          2
        end
    [x == 100000000000000000000, r]
  end

  def set_unseeded_g(n)
    $unseeded_lir_g = n
  end

  def get_unseeded_g
    $unseeded_lir_g
  end

  def write_defined_g(n)
    $def_lir_g = n
  end

  def caller_roots_chain(a, b)
    Counter.new(1, a + b).add_and_tag(2, "!")
  end

  def float_inline_edge_cases
    [1.0 / 2.0, 1000000000.0 + 2000000000.0, -(-1.5), -(-0.0), 1.0 / (-(-0.0))]
  end

  def void_container_literals(a, b)
    [a + b, b + a]
    { a + b => b + a }
    a.length + b.length
  end

  def layer1_bop_templates(n, f, s)
    sym = :abc
    [n.positive?, n.negative?, n.ceil, n.floor,
     f.finite?, f.nan?, f.positive?, f.negative?,
     s.lstrip, s.rstrip, s.ord, s.b,
     sym.length, sym.empty?, :abc.to_s, sym.succ]
  end

  def nilable_bop_guards(flag)
    if flag
      s = :a
      str = "3.5"
    end
    [s.itself, str.to_f]
  end

  h_full = MaybeArr.new(true)
  h_nil = MaybeArr.new(false)
  p [:arith, arith_and_flow(10)]
  p [:ops_t, unless_until_and_ops(true, 6)]
  p [:ops_f, unless_until_and_ops(false, 6)]
  p [:sc_t, h_full.safe_nav_and_sc(true)]
  p [:sc_f, h_nil.safe_nav_and_sc(false)]
  p [:hset, expr_hash_set_order({ 1 => 0, 2 => 0 }, 1)]
  p [:hiow, hash_or_and_write_order({ 1 => 10 }, 2)]
  p [:hlit, hash_lit_side_effect_key]
  p [:aiow, array_index_or_write([10], 1)]
  p [:obj, object_and_direct_call(100)]
  p [:and_nil, and_write_miss_and_nil_store({ 1 => 10 }, [1, 2])]
  p [:post_loop, post_test_loop_once]
  flt_res = float_assign_returns_rhs([1.5])
  p [:flt_rhs, flt_res[0].class == Integer, flt_res]
  p [:unbox_gc, unbox_across_live_gc(true, "ok"), unbox_across_live_gc(false, 123)]
  p [:eq_miss, eq_miss([1, 2]), catch_opt_add_miss]
  p [:nil_recv, h_full.raw_size, catch_nil_recv(h_nil)]
  p [:edge_lit, float_inf_and_int_min, shift_checked(16, 2), shift_checked(16, -2)]
  c_set = Counter.new(1, "s")
  p [:setter_vis, setter_returns_rhs(c_set), catch_vis_errors(c_set)]
  p [:edge_fb, int_flt_precision_cmp(9007199254740993, 9007199254740992.0), early_return_in_expr]
  p [:edge_hk, poly_key_hash_lookup({ 1 => 10 }, 1), poly_key_hash_lookup({ 1 => 10 }, "nope")]
  p [:fb, fallback_with_rescue(2), fallback_with_rescue(0)]
  p [:opt_ret, opt_return_lookup({ 1 => 42 }, 1), opt_return_lookup({ 1 => 42 }, 99)]
  p [:gvar, gvar_slot_ops(5), gvar_slot_ops(7)]
  p [:switch, int_case_switch(1), int_case_switch(2), int_case_switch(3), int_case_switch(4), int_case_switch(9)]
  p [:both_ret, both_arms_return_if(true, 10), both_arms_return_if(false, 10)]
  p [:builtins, builtin_ops_demo(-4, -2.5, "abc", [10, 20], { "k" => 1 })]
  p [:while_val, while_break_val(5), while_break_val(2)]
  oi = OptIvar.new
  oi_before = oi.get
  oi.set(true, 42)
  p [:opt_ivar, oi_before, oi.get]
  p [:delegated, delegated_ops_check(NumEq.new(1), NumEq.new(2), CmpBox.new(1), CmpBox.new(2))]
  p [:bigval, bigval_guards(9223372036854775807)]
  ug0 = get_unseeded_g
  set_unseeded_g(99)
  p [:unseeded_g, ug0, get_unseeded_g]
  dg0 = defined?($def_lir_g)
  write_defined_g(7)
  p [:defined_g, dg0, defined?($def_lir_g), $def_lir_g]
  p [:caller_root, caller_roots_chain("ab", "cd")]
  it = IvarTrack.new
  it.set_y(2)
  it.set_x(1)
  p [:ivar_track, it.instance_variables, it.instance_variable_defined?(:@x), it.instance_variable_defined?(:@y)]
  p [:flt_inline, float_inline_edge_cases]
  p [:void_lit, void_container_literals("foo", "bar")]
  p [:bop_l1, layer1_bop_templates(-7, 2.5, "  hi  ")]
  p [:bop_nil, nilable_bop_guards(true), nilable_bop_guards(false)]
RUBY

FROZEN_FIXTURE = <<~'RUBY'
  # frozen_string_literal: true
  def make_frozen_str
    "hello"
  end
  p [:fzl, make_frozen_str, make_frozen_str.frozen?, make_frozen_str.equal?(make_frozen_str)]
RUBY

REOPEN_EQ_FIXTURE = <<~'RUBY'
  class String
    def ==(o)
      false
    end
  end
  def str_ne(a, b)
    a != b
  end
  p [:reopen_ne, str_ne("a", "a"), str_ne("a", "b")]
RUBY

REVIEW2_FIXTURE = <<~'RUBY'
  def break_in_inner_cond
    outer = 0
    while outer < 4
      outer += 1
      while (break if outer == 2; false)
      end
    end
    outer
  end

  def next_in_inner_cond
    outer = 0
    inner = 0
    while outer < 4
      outer += 1
      step = 0
      while (step += 1; next if step == 1; step < 3)
        inner += 1
      end
    end
    [outer, inner]
  end

  class NilClass
    def length
      90
    end
    def abs
      100
    end
  end

  def maybe_str_len(flag)
    s = flag ? "x" : nil
    s.length
  end

  def maybe_int_abs(a, i)
    a[i].abs
  end

  def arr_shovel(a, x)
    a << x
    a.size
  end

  def replace_first(a)
    a[0] = "gone"
    GC.start
    "!"
  end

  def saved_recv(a)
    s = a[0]
    s + (s = a[1]; replace_first(a))
  end

  def box_if_str(flag)
    [flag ? "a" : "b", 1]
  end

  def sym_nil_bug(flag)
    s = :a if flag
    [s.nil?, !s, s ? 1 : 2]
  end

  class NilClass
    def bar
      99
    end
  end

  class FooObj
    def to_s
      "foo"
    end
    def bar
      1
    end
  end

  def foo_to_s(flag)
    f = FooObj.new if flag
    f.to_s
  end

  def test_foo_nil(flag)
    f = FooObj.new if flag
    f.bar
  end

  p [:break_cond, break_in_inner_cond]
  p [:next_cond, next_in_inner_cond]
  p [:nil_str_len, maybe_str_len(true), maybe_str_len(false)]
  p [:nil_int_abs, maybe_int_abs([5], 9), maybe_int_abs([-5], 0)]
  arr = [1, 2]
  p [:arr_shovel, arr_shovel(arr, 3), arr]
  p [:saved_recv, saved_recv(["old".dup, "other".dup])]
  p [:box_if_str, box_if_str(true), box_if_str(false)]
  p [:sym_nil, sym_nil_bug(true), sym_nil_bug(false)]
  p [:foo_to_s, foo_to_s(true), foo_to_s(false)]
  p [:foo_nil, test_foo_nil(true), test_foo_nil(false)]
RUBY

OPW_NIL_FIXTURE = <<~'RUBY'
  class NilClass
    def +(x)
      100 + x
    end
  end
  def opw_nil(flag)
    x = 1 if flag
    x += 5
    x
  end
  def opw_nil_band(flag)
    x = 1 if flag
    x &= 3
    x
  end
  p [:opw_ok, opw_nil(true), opw_nil_band(true)]
RUBY

OPW_OVR_FIXTURE = <<~'RUBY'
  class Integer
    def +(o)
      999
    end
  end
  def opw_ovr
    x = 1
    x += 2
    x
  end
  p [:opw_ovr, opw_ovr]
RUBY

Dir.mktmpdir("spinel_lir_") do |dir|
  src = File.join(dir, "prog.rb")
  bin = File.join(dir, "prog")
  File.write(src, FIXTURE)

  # 0. Verify lir_verify() negative & positive self-tests pass.
  vok = system("bin/spinel", "--check-lir-verify", src, out: File::NULL, err: File::NULL)
  puts "verifier_self_test=#{vok}"

  # 1. Verify --dump-lir lowers all target methods with strict SSA + Layer 1 contracts.
  dump = IO.popen(["bin/spinel", "--dump-lir", src], &:read)
  funcs = dump.lines.select { |l| l.start_with?("fn ") }.map { |l| l.strip }
  puts "=== lowered funcs (#{funcs.size}) ==="
  funcs.each { |f| puts f }

  puts "has_computed_roots=#{dump.include?("[root]")}"
  puts "strict_ssa_no_mov=#{!dump.include?("= mov ")}"
  puts "has_block_params=#{dump.match?(/bb\d+\(v\d+:/)}"
  puts "has_switch=#{dump.include?("switch ")}"
  puts "has_call_op=#{dump.include?("call_op ")}"
  puts "has_opt_return=#{dump.include?("-> opt int")}"
  puts "has_gvar_slot=#{dump.include?("gvar#")}"
  puts "has_atomic_alloc=#{dump.include?("array_alloc(") && dump.include?("hash_alloc(") && dump.include?("call_op string.+(")}"
  puts "no_dead_or_trampoline_blocks=#{!dump.include?("unreachable") && !dump.match?(/  bb\d+:\n    jmp bb\d+\n/)}"

  # 2. Compile with --lir and run native binary in plain and SPINEL_GC_STRESS=2.
  ok = system("bin/spinel", "--lir", src, "-o", bin, out: File::NULL, err: File::NULL)
  puts "compile_ok=#{ok}"
  out = IO.popen([bin], &:read)
  out_gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2" }, [bin], &:read)
  puts "gc_stress2_match=#{out == out_gc2}"
  puts "=== runtime output ==="
  puts out

  # 3. Verify frozen_string_literal: true pragma in LIR.
  fsrc = File.join(dir, "fzl.rb")
  fbin = File.join(dir, "fzl")
  File.write(fsrc, FROZEN_FIXTURE)
  fdump = IO.popen(["bin/spinel", "--dump-lir", fsrc], &:read)
  puts "fzl_lowered=#{fdump.include?("const_str_frozen")}"
  fok = system("bin/spinel", "--lir", fsrc, "-o", fbin, out: File::NULL, err: File::NULL)
  puts "fzl_compile_ok=#{fok}"
  puts IO.popen([fbin], &:read)

  # 4. Verify != honors reopened builtin == override.
  rsrc = File.join(dir, "reopen.rb")
  rbin = File.join(dir, "reopen")
  File.write(rsrc, REOPEN_EQ_FIXTURE)
  rok = system("bin/spinel", "--lir", rsrc, "-o", rbin, out: File::NULL, err: File::NULL)
  puts "reopen_compile_ok=#{rok}"
  puts IO.popen([rbin], &:read)

  # 5. Verify Review 2 probes (lexical loop owners, NilClass dispatch, Array#<<, slot lifetime)
  #    commit backend=lir via --lir-trace and match in plain + SPINEL_GC_STRESS=2.
  p2src = File.join(dir, "r2.rb")
  p2bin = File.join(dir, "r2")
  File.write(p2src, REVIEW2_FIXTURE)
  trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", p2src, "-o", p2bin, err: [:child, :out]], &:read)
  required = %w[sp_break_in_inner_cond sp_next_in_inner_cond sp_maybe_str_len
                sp_maybe_int_abs sp_rb_arr_shovel sp_saved_recv
                sp_rb_box_if_str sp_rb_sym_nil_bug sp_test_foo_nil]
  puts "review2_all_lir=#{required.all? { |e| trace.include?("entry=#{e} backend=lir") }}"
  p2out = IO.popen([p2bin], &:read)
  p2gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2" }, [p2bin], &:read)
  puts "review2_gc_stress2_match=#{p2out == p2gc2}"
  puts p2out

  # 6. Verify operator-write respects reopened NilClass#+, builtin NilClass#&,
  #    and reopened Integer#+ (B3).
  osrc = File.join(dir, "opw.rb")
  obin = File.join(dir, "opw")
  File.write(osrc, OPW_NIL_FIXTURE)
  otrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", osrc, "-o", obin, err: [:child, :out]], &:read)
  puts "opw_nil_guarded=#{otrace.include?("entry=sp_opw_nil backend=legacy reason=opw-nil") && otrace.include?("entry=sp_opw_nil_band backend=legacy reason=opw-nil")}"
  puts IO.popen([obin], &:read)

  vsrc = File.join(dir, "opw_ovr.rb")
  vbin = File.join(dir, "opw_ovr")
  File.write(vsrc, OPW_OVR_FIXTURE)
  vtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", vsrc, "-o", vbin, err: [:child, :out]], &:read)
  puts "opw_ovr_ok=#{vtrace.include?("entry=sp_opw_ovr backend=lir")}"
  puts IO.popen([vbin], &:read)

  # 7. Verify v4 regression fixes: protected runtime self check, wide 1 << 70 shift,
  #    nil-receiver written selectors (first/last/at/append), and Array#append lowering.
  v4_fixture = <<~'RUBY'
    # frozen_string_literal: true
    $v4log = []
    class V4Base
      def call_prot(o, i) = o.deep(i.tick)
    end
    class V4Lazy < V4Base
      protected
      def tick = ($v4log << :tick; 1)
    end
    class V4Deep < V4Lazy
      protected
      def deep(x) = ($v4log << :deep; x)
    end
    class V4Wide
      def shift(f) = f ? (1 << 70) : nil
    end
    class V4Arr
      def setup = (@a = [10, 20, 30])
      def f_first = @a.first
      def f_last  = @a.last
      def f_at    = @a.at(1)
      def f_app(x) = @a.append(x)
    end
    class V4Tag
      def initialize = (@tag = "static")
      def tag = @tag
    end
    def v4_sym_nil(flag)
      s = flag ? :hello : nil
      s
    end
    def v4_sym_unbox(x)
      s = :seed
      s = x if x.nil?
      s
    end
    def v4_hash_at(h) = h.at(0)
    def v4_try_prot(s)
      $v4log = []
      begin
        r = s.call_prot(V4Deep.new, V4Lazy.new)
        [r, $v4log]
      rescue NoMethodError
        [:nme, $v4log]
      end
    end
    p v4_try_prot(V4Base.new)
    p v4_try_prot(V4Lazy.new)
    p v4_try_prot(V4Deep.new)
    p [V4Wide.new.shift(true), V4Wide.new.shift(false)]
    %i[f_first f_last f_at].each do |m|
      begin
        V4Arr.new.public_send(m)
      rescue NoMethodError => e
        puts e.message
      end
    end
    begin
      V4Arr.new.f_app(99)
    rescue NoMethodError => e
      puts e.message
    end
    va = V4Arr.new; va.setup
    p [va.f_first, va.f_last, va.f_at, va.f_app(40)]
    p V4Tag.new.tag
    p [v4_sym_nil(true), v4_sym_nil(false)]
    p [v4_sym_unbox(:ok), v4_sym_unbox(nil)]
    begin
      v4_hash_at({ 0 => 42 })
    rescue NoMethodError => e
      puts "hash_at_nme=#{e.message.include?("at")}"
    end
  RUBY
  v4src = File.join(dir, "v4.rb")
  v4bin = File.join(dir, "v4")
  File.write(v4src, v4_fixture)
  v4trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", v4src, "-o", v4bin, err: [:child, :out]], &:read)
  puts "v4_prot_declined=#{v4trace.include?("entry=sp_V4Base_call_prot backend=legacy reason=visibility")}"
  puts "v4_wide_declined=#{v4trace.include?("entry=sp_V4Wide_shift backend=legacy reason=int-wide")}"
  puts "v4_arr_lir=#{v4trace.include?("entry=sp_V4Arr_f_first backend=lir") && v4trace.include?("entry=sp_V4Arr_f_app backend=lir")}"
  puts "v4_sym_lir=#{v4trace.include?("entry=sp_v4_sym_nil backend=lir") && v4trace.include?("entry=sp_v4_sym_unbox backend=lir")}"
  puts "v4_hash_at_declined=#{v4trace.include?("entry=sp_v4_hash_at backend=legacy reason=builtin-row")}"
  v4out = IO.popen([v4bin], &:read)
  v4gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v4bin], &:read)
  puts "v4_gc2_match=#{v4out == v4gc2}"
  puts v4out

  # v5 vertical exceptions spike + --check-lir-effects runtime verification:
  # bare StandardError rescue, unwind_bb GC root preservation across raising op,
  # deferred `return` carried via SSA block parameters on ensure_bb, reraise
  # through ensure, early return in rescue loop, and non-StandardError passthrough.
  v5_exc_fixture = <<~'RUBY'
    def v5_div(a, d)
      begin
        a / d
      rescue
        -1
      end
    end
    def v5_keep_str(tag, d)
      s = "kept_" + tag
      begin
        10 / d
        "ok"
      rescue
        s + "!"
      end
    end
    def v5_defret(tag, log)
      s = "ret_" + tag
      begin
        return s + "_early" if tag.length > 0
        "fallthrough"
      ensure
        log << ("ens:" + tag)
        s = "clobbered"
      end
    end
    def v5_reraise(d, log)
      begin
        10 / d
      ensure
        log << "ran_ensure"
      end
    end
    def v5_early_one(x)
      begin
        return x + 1 if x >= 0
        0
      rescue
        -1
      end
    end
    def v5_early_loop(n)
      i = 0; t = 0
      while i < n; t += v5_early_one(i); i += 1; end
      t
    end
    def v5_raise_non_std; raise Exception, "boom"; end
    def v5_raise_exc_obj; raise Exception.new("inner"); end
    def v5_non_std(flag)
      begin
        v5_raise_non_std() if flag
        1
      rescue
        2
      end
    end
    def v5_passthrough_cause
      begin
        v5_raise_exc_obj()
        1
      rescue
        2
      end
    end
    def v5_uncond_ret_ensure(log)
      begin
        return 42
      ensure
        log << "uncond"
      end
    end
    p [:v5_div, v5_div(20, 4), v5_div(20, 0)]
    p [:v5_keep, v5_keep_str("abc", 2), v5_keep_str("abc", 0)]
    log = []
    p [:v5_defret, v5_defret("hi", log), v5_defret("", log), log]
    log2 = []; caught = nil
    begin; v5_reraise(0, log2); rescue ZeroDivisionError => e; caught = e.message; end
    p [:v5_reraise, caught, log2]
    p [:v5_loop, v5_early_loop(200)]
    ns = nil
    begin; v5_non_std(true); rescue Exception => e; ns = e.message; end
    p [:v5_non_std, v5_non_std(false), ns]
    pc = nil
    begin
      begin
        raise "outer"
      rescue => _e1
        v5_passthrough_cause()
      end
    rescue Exception => e2
      pc = [e2.message, e2.cause && e2.cause.message]
    end
    p [:v5_cause, pc]
    log3 = []
    p [:v5_uncond, v5_uncond_ret_ensure(log3), log3]
  RUBY
  v5src = File.join(dir, "v5_exc.rb")
  v5bin = File.join(dir, "v5_exc")
  File.write(v5src, v5_exc_fixture)
  v5trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v5src, "-o", v5bin, err: [:child, :out]], &:read)
  v5_all_lir = %w[v5_div v5_keep_str v5_defret v5_reraise v5_early_one v5_early_loop v5_non_std v5_passthrough_cause v5_uncond_ret_ensure].all? do |m|
    v5trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v5_exc_all_lir=#{v5_all_lir}"
  v5out = IO.popen([v5bin], &:read)
  v5gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v5bin], &:read)
  puts "v5_exc_gc2_match=#{v5out == v5gc2}"
  puts v5out

  v52_fixture = <<~'RUBY'
    # 1. Optional, keyword, and rest parameters lower directly to LIR
    def v52_opt(a, b = 10, c: 3)
      a + b + c
    end
    def v52_rest(a, *rs)
      a + rs.length
    end
    def v52_kw(a, k: 0, **kw)
      a + k
    end

    # 2. Reopened scalar/String/NilClass self + implicit bare self calls
    class Integer
      def v52_dbl = self + self
      def v52_nabs = -abs
    end
    class String
      def v52_len2 = length * 2
      def v52_bang = self + "!"
    end
    class NilClass
      def v52_self = self
    end

    # 3. Value-type (SA_SELF_VOBJ) ivar reads + class method
    class V52Pt
      def initialize(x, y)
        @x = x
        @y = y
      end
      def v52_sum = @x + @y
      def self.v52_cm(n) = n * 3
    end

    # 4. Pointer arrays (TY_OBJ_ARRAY, TY_INT_ARRAY_ARRAY) & empty []/{} hints
    class V52Box
      def initialize(v)
        @v = v
      end
      def v52_val = @v
    end
    def v52_obj_arr(n)
      arr = []
      i = 0
      while i < n
        arr << V52Box.new(i + 1)
        i += 1
      end
      arr[0] = V52Box.new(99)
      [arr.length, arr.first.v52_val, arr.last.v52_val]
    end
    def v52_nested_ia
      m = [[1, 2], [3, 4]]
      m.push([5, 6])
      m[0][1] + m[2][0]
    end
    def v52_empty_ret(flag)
      return [] if flag
      ["a", "b"]
    end
    def v52_empty_hash(flag)
      h = {}
      h["x"] = 7 unless flag
      h["x"] || 0
    end
    def v52_poly_empty_arr(c)
      return [] if c
      1
    end
    def v52_poly_empty_hash(c)
      c ? {} : 1
    end

    # 5. IndexOperatorWriteNode (a[i] += v, h[k] += v, eval order, missing nil)
    def v52_iopw_arr(a, log)
      a[(log << :idx; 1)] += (log << :rhs; 5)
    end
    def v52_iopw_hash(h, k, d)
      h[k] += d
    end
    def v52_iopw_hash_def(h, k, d)
      h[k] += d
    end
    def v52_iopw_str(h, k)
      h[k] += "!"
    end

    # 6. BasicObject blank-slate nil? must NOT falsely answer false (direct or boxed)
    class V52Blank < BasicObject
      def v52_check_nil
        nil?
      end
    end
    def v52_blank_boxed(x)
      x.nil?
    end

    p [:v52_params, v52_opt(1), v52_opt(1, 20, c: 5), v52_rest(1, 2, 3, 4), v52_kw(5, k: 7)]
    p [:v52_self, 6.v52_dbl, (-9).v52_nabs, "abc".v52_len2, "hi".v52_bang, nil.v52_self]
    p [:v52_vobj, V52Pt.new(3, 4).v52_sum, V52Pt.v52_cm(7)]
    p [:v52_arrs, v52_obj_arr(3), v52_nested_ia, v52_empty_ret(true), v52_empty_ret(false), v52_empty_hash(true), v52_empty_hash(false)]
    pa = v52_poly_empty_arr(true); pa << "hi"
    ph = v52_poly_empty_hash(true); ph[1] = :ok
    p [:v52_poly_empty, pa, v52_poly_empty_arr(false), ph, v52_poly_empty_hash(false)]
    log = []
    aa = [10, 20, 30]
    p [:v52_iopw_a, v52_iopw_arr(aa, log), aa, log]
    hh = { 1 => 10 }
    p [:v52_iopw_h, v52_iopw_hash(hh, 1, 5), hh]
    hmiss = nil
    begin; v52_iopw_hash(hh, 2, 1); rescue NoMethodError; hmiss = :nme; end
    hd = Hash.new(10)
    hd[1] = 10
    p [:v52_iopw_hd, hmiss, v52_iopw_hash_def(hd, 3, 4), hd]
    hs = { "a" => "hi" }
    p [:v52_iopw_s, v52_iopw_str(hs, "a"), hs]
    bmiss = nil
    begin; V52Blank.new.v52_check_nil; rescue NoMethodError; bmiss = :nme; end
    bbmiss = nil
    begin; v52_blank_boxed(V52Blank.new); rescue NoMethodError; bbmiss = :nme; end
    p [:v52_blank, bmiss, v52_blank_boxed(1), bbmiss]
  RUBY
  v52src = File.join(dir, "v52_slice.rb")
  v52bin = File.join(dir, "v52_slice")
  File.write(v52src, v52_fixture)
  v52trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v52src, "-o", v52bin, err: [:child, :out]], &:read)
  v52_all_lir = %w[v52_opt v52_rest v52_kw __int_v52_dbl__0 __int_v52_nabs__0 v52_len2 v52_bang v52_self
                   v52_sum v52_cm v52_obj_arr v52_nested_ia v52_empty_ret v52_empty_hash
                   v52_poly_empty_arr v52_poly_empty_hash
                   v52_iopw_arr v52_iopw_hash v52_iopw_hash_def v52_iopw_str].all? do |m|
    v52trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  v52_blank_declined = %w[v52_check_nil v52_blank_boxed].all? do |m|
    v52trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") && l.include?("reason=blank-slate") }
  end
  puts "v52_all_lir=#{v52_all_lir}"
  puts "v52_blank_declined=#{v52_blank_declined}"
  v52out = IO.popen([v52bin], &:read)
  v52gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v52bin], &:read)
  puts "v52_gc2_match=#{v52out == v52gc2}"
  puts v52out

  v52_nil_fixture = <<~'RUBY'
    class NilClass
      def nil? = false
    end
    class Object
      def v52_my_nil? = nil?
    end
    def v52_poly_nil?(x) = x.nil?
    p [:v52_nil_ov, nil.v52_my_nil?, 1.v52_my_nil?, v52_poly_nil?(nil), v52_poly_nil?(1)]
  RUBY
  v52nsrc = File.join(dir, "v52_nil.rb")
  v52nbin = File.join(dir, "v52_nil")
  File.write(v52nsrc, v52_nil_fixture)
  v52ntrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v52nsrc, "-o", v52nbin, err: [:child, :out]], &:read)
  puts "v52_nil_ov_lir=#{v52ntrace.lines.any? { |l| l.include?('method v52_poly_nil? ') && l.include?('backend=lir') }}"
  puts IO.popen([v52nbin], &:read)

  v53_fixture = <<~'RUBY'
    V53_N = 10
    V53_S = "hi" + "!"
    V53_A = [3, 4, 5]
    V53_NIL = nil

    class V53Base
      def self.v53_cm(x) = x + V53_N
    end
    class V53Sub < V53Base
    end

    # 1. String#+@, String#<< (incl self-append, nil TypeError, frozen FrozenError, frozen<<nil), squeeze/dump
    def v53_str_ops(s)
      m = +s
      m << "!"
      m << m
      [s, m, m.squeeze]
    end
    def v53_str_append_nil(s, t)
      s << t
    end

    # 2. Constant reads (incl TY_NIL) + class method direct calls (incl inherited subclass call)
    def v53_const_cm(x)
      [V53_N + x, V53_S.length, V53_A[1], V53_NIL, V53Base.v53_cm(x), V53Sub.v53_cm(x)]
    end

    # 3. InterpolatedStringNode (fold, scalars, nil, freshness, mid-mutation, rebind, adjacent, nested, enc compat)
    def v53_interp_all(a, f, b, sym, s, n)
      "#{a}-#{f}-#{b}-#{sym}-#{s}-#{n}"
    end
    def v53_interp_fresh(s)
      y = "#{s}"
      y << "!"
      [s, y]
    end
    def v53_interp_mut(s)
      "#{s}-#{(s << "b"; s)}"
    end
    def v53_interp_rebind(s)
      "#{s}-#{(s = +"other"; s)}"
    end
    def v53_interp_adj(s)
      "#{s}" "#{(s << "b"; s)}"
    end
    def v53_interp_nested(n)
      "lit" "fold" + ":outer(#{"in:#{n}"})"
    end
    def v53_interp_enc_pair(a, b)
      "#{a}#{b}"
    end

    # 4. Kernel#puts and Kernel#p (0, 1, 2+ args and return values)
    def v53_io_puts(a, b)
      r = puts(a, b)
      r.nil?
    end
    def v53_io_p(x, y)
      r1 = p(x)
      r2 = p(x, y)
      [r1, r2]
    end

    p [:v53_str, v53_str_ops("abbb")]
    nerr = nil
    begin; v53_str_append_nil(+"a", nil); rescue TypeError; nerr = :te; end
    ferr = nil
    begin; v53_str_append_nil("frozen", "x"); rescue FrozenError; ferr = :fe; end
    fnerr = nil
    begin; v53_str_append_nil("frozen", nil); rescue FrozenError; fnerr = :fe; rescue TypeError; fnerr = :te; end
    p [:v53_str_err, nerr, ferr, fnerr]
    p [:v53_const, v53_const_cm(7)]
    p [:v53_interp, v53_interp_all(42, 1.5, true, :ok, "xy", nil)]
    p [:v53_fresh, v53_interp_fresh(+"hi")]
    p [:v53_mut, v53_interp_mut(+"a"), v53_interp_rebind(+"a"), v53_interp_adj(+"a")]
    p [:v53_nested, v53_interp_nested(9)]
    eerr = nil
    begin; v53_interp_enc_pair(true ? "\u00e9" : nil, "\xFF".b); rescue Encoding::CompatibilityError; eerr = :ece; end
    p [:v53_enc, eerr]
    p [:v53_puts_ret, v53_io_puts("line1", 2)]
    p [:v53_p_ret, v53_io_p(11, "z")]
  RUBY
  v53src = File.join(dir, "v53_slice.rb")
  v53bin = File.join(dir, "v53_slice")
  File.write(v53src, v53_fixture)
  v53trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v53src, "-o", v53bin, err: [:child, :out]], &:read)
  v53_all_lir = %w[v53_cm v53_str_ops v53_str_append_nil v53_const_cm
                   v53_interp_all v53_interp_fresh v53_interp_mut v53_interp_rebind v53_interp_adj v53_interp_nested
                   v53_io_puts v53_io_p].all? do |m|
    v53trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v53_all_lir=#{v53_all_lir}"
  v53out = IO.popen([v53bin], &:read)
  v53gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v53bin], &:read)
  puts "v53_gc2_match=#{v53out == v53gc2}"
  puts v53out

  v53_puts_ov_fixture = <<~'RUBY'
    class V53PutsBase
      def v53_puts_ov = puts(99)
    end
    class V53PutsSub < V53PutsBase
      def puts(x) = [:sub_puts, x]
    end
    class V53UndefPuts
      undef puts
      def v53_puts_undef = puts(99)
    end
    p [:v53_puts_sub, V53PutsSub.new.v53_puts_ov]
    V53UndefPuts.new.v53_puts_undef if ARGV.length > 999
  RUBY
  v53psrc = File.join(dir, "v53_puts_ov.rb")
  v53pbin = File.join(dir, "v53_puts_ov")
  File.write(v53psrc, v53_puts_ov_fixture)
  v53ptrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v53psrc, "-o", v53pbin, err: [:child, :out]], &:read)
  v53_puts_declined = %w[v53_puts_ov v53_puts_undef].all? do |m|
    v53ptrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v53_puts_ov_declined=#{v53_puts_declined}"
  puts IO.popen([v53pbin], &:read)

  v54_fixture = <<~'RUBY'
    # 1. Integer#times: 0/neg/pos, break, break val, next, redo, block-local reset, shadowing
    def v54_times_basic(n)
      sum = 0
      r = n.times do |i|
        sum += i
      end
      [r, sum]
    end
    def v54_times_ctrl(n)
      x = 99
      out = []
      r = n.times do |x|
        next if x == 1
        y = 0 if y.nil?
        y += 1
        out << [x, y]
        if x == 2 && y == 1
          x = 20
          redo
        end
        break :stopped if x == 3
      end
      [r, x, out]
    end

    # 2. Integer#upto / downto (incl INT64_MAX/MIN overflow safety and break val)
    def v54_upto_downto(a, b)
      u = []
      ru = a.upto(b) { |i| u << i }
      d = []
      rd = b.downto(a) { |i| break :brk if i == a + 1; d << i }
      [ru, u, rd, d]
    end
    def v54_int_bounds
      hi = 9223372036854775807
      lo = -9223372036854775808
      c1 = 0
      hi.upto(hi) { |i| c1 += 1 if i == hi }
      c2 = 0
      lo.downto(lo) { |i| c2 += 1 if i == lo }
      [c1, c2]
    end

    # 3. Inline Range iterators (.. and ..., each/map/select/reject)
    def v54_range_iters(a, b)
      s = 0
      (a..b).each { |i| s += i }
      e = 0
      (a...b).each { |i| e += i }
      m = (a..b).map { |i| i.to_s }
      sel = (a...b).select { |i| i % 2 == 0 }
      rej = (a..b).reject { |i| i % 2 == 0 }
      [s, e, m, sel, rej]
    end

    # 4. Array#each (live push mutation, redo keeping reassigned param & block-local)
    def v54_arr_each_mut(a)
      out = []
      r = a.each do |x|
        out << x
        a << 99 if x == 2 && a.length < 4
      end
      [r.length, out]
    end
    def v54_arr_each_redo(a)
      out = []
      a.each do |x|
        y = 0 if y.nil?
        y += 1
        out << [x, y]
        if y == 1
          x = x * 10
          redo
        end
      end
      out
    end

    # 5. Array#map (next, next val, break val, empty block, Int->Str via BP_TO_S, safe-nav)
    def v54_arr_map(a)
      m1 = a.map do |x|
        next if x == 0
        next 100 if x == 2
        x * 3
      end
      m2 = a.map { |x| x.to_s }
      m3 = a.map { |x| break :early if x == 2; x }
      m4 = a.map { }
      [m1, m2, m3, m4]
    end
    def v54_safe_map(flag)
      a = [10, 20] if flag
      a&.map { |x| x + 1 }
    end

    # 6. Array#select / reject (param reassignment does not alter kept elem, nil holes, widened poly_array)
    def v54_arr_select_reject(a)
      sel = a.select do |x|
        keep = !x.nil? && x > 1
        x = 999
        keep
      end
      rej = a.reject { |x| x.nil? || x == 2 }
      [sel, rej]
    end
    def v54_widen_select_to_s(a, f, s)
      r1 = a.select { |x| x > 1 }
      r1 << "s"
      r2 = (1..3).select { |i| i > 1 }
      r2 << "r"
      t = s.to_s
      t << "!"
      [r1, r2, f.to_s, s]
    end

    # 7. Nil receiver written selector
    def v54_nil_map(flag)
      a = [1] if flag
      a.map { |x| x }
    end
    def v54_nil_times(n) = n.times { |i| i }

    p [:v54_times, v54_times_basic(0), v54_times_basic(-3), v54_times_basic(4)]
    p [:v54_times_ctrl, v54_times_ctrl(5)]
    p [:v54_upto, v54_upto_downto(2, 4), v54_upto_downto(5, 3)]
    p [:v54_bounds, v54_int_bounds]
    p [:v54_range, v54_range_iters(1, 4)]
    p [:v54_each_mut, v54_arr_each_mut([1, 2, 3])]
    p [:v54_each_redo, v54_arr_each_redo([1, 2])]
    p [:v54_map, v54_arr_map([0, 1, 2, 3])]
    p [:v54_safe_map, v54_safe_map(true), v54_safe_map(false)]
    ah = [1, 2]
    ah[3] = 4
    p [:v54_sel_rej, v54_arr_select_reject(ah)]
    p [:v54_widen_to_s, v54_widen_select_to_s([1, 2, 3], 2.5, +"abc")]
    nm1 = nil
    begin; v54_nil_map(false); rescue NoMethodError => e; nm1 = e.message.include?("map"); end
    nm2 = nil
    begin; v54_nil_times(true ? nil : 1); rescue NoMethodError => e; nm2 = e.message.include?("times"); end
    p [:v54_nil_sel, nm1, nm2]
  RUBY
  v54src = File.join(dir, "v54_slice.rb")
  v54bin = File.join(dir, "v54_slice")
  File.write(v54src, v54_fixture)
  v54trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v54src, "-o", v54bin, err: [:child, :out]], &:read)
  v54_all_lir = %w[v54_times_basic v54_times_ctrl v54_upto_downto v54_int_bounds
                   v54_range_iters v54_arr_each_mut v54_arr_each_redo v54_arr_map
                   v54_safe_map v54_arr_select_reject v54_widen_select_to_s v54_nil_map v54_nil_times].all? do |m|
    v54trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v54_all_lir=#{v54_all_lir}"
  v54out = IO.popen([v54bin], &:read)
  v54gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v54bin], &:read)
  puts "v54_gc2_match=#{v54out == v54gc2}"
  puts v54out

  v54_reopen_fixture = <<~'RUBY'
    class Integer
      def times
        :reopened_times
      end
    end
    class Array
      def map
        :reopened_map
      end
    end
    class Range
      def each
        yield 99
        self
      end
    end
    def v54_reopen_call(n, a)
      [n.times { |i| i }, a.map { |x| x }]
    end
    def v54_reopen_range_map
      (1..3).map { |x| x * 2 }
    end
    p [:v54_reopen, v54_reopen_call(3, [1, 2])]
    p v54_reopen_range_map if ARGV.length > 999
  RUBY
  v54rsrc = File.join(dir, "v54_reopen.rb")
  v54rbin = File.join(dir, "v54_reopen")
  File.write(v54rsrc, v54_reopen_fixture)
  v54rtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v54rsrc, "-o", v54rbin, err: [:child, :out]], &:read)
  puts "v54_reopen_declined=#{v54rtrace.lines.any? { |l| l.include?("method v54_reopen_call ") && l.include?("backend=legacy") } && v54rtrace.lines.any? { |l| l.include?("method v54_reopen_range_map ") && l.include?("backend=legacy") }}"
  puts IO.popen([v54rbin], &:read)

  v55_fixture = <<~'RUBY'
    # 1. Polymorphic CP_SWITCH / CP_PER_ARM dispatch, arm dedup, upcasts, setters, eval order
    class V55Shape
      def initialize(n)
        super()
        @n = n
      end
      def base_only(k) = @n * k
      def tag = "shape"
      def area = @n
      def describe = tag + ":" + area.to_s
      def scale=(v)
        @n = v
        :ignored_setter_ret
      end
      def combine(x) = @n + x
      def area_with(x) = @n + x
    end

    class V55Circle < V55Shape
      def tag = "circle"
      def area = @n * @n * 3
      def combine(x) = @n * 10 + x
    end

    class V55Square < V55Shape
      def tag = "square"
      def area = @n * @n
      def scale=(v)
        @n = v * 2
        :ignored_sq_ret
      end
      def combine(x) = x.to_s + ":" + @n.to_s
    end

    class V55Disk < V55Circle
      def tag = "disk"
    end

    def v55_make(k, n)
      if k == 0
        V55Shape.new(n)
      elsif k == 1
        V55Circle.new(n)
      elsif k == 2
        V55Square.new(n)
      else
        V55Disk.new(n)
      end
    end

    def v55_poly_dispatch(k, n)
      s = v55_make(k, n)
      [s.tag, s.area, s.describe, s.base_only(2)]
    end

    def v55_setter_order(a, b, log)
      s = a
      ret = (s.scale = (log << :rhs; s = b; 5))
      [ret, a.area, b.area, s.tag]
    end

    def v55_per_arm(s, x)
      s.combine(x)
    end

    def v55_nil_order(flag, log)
      s = flag ? V55Circle.new(2) : nil
      s.area_with((log << :evaled; 10))
    end

    def v55_safe_nav(flag, log)
      s = flag ? V55Square.new(3) : nil
      s&.area_with((log << :evaled; 10))
    end

    def v55_inherited_direct(n)
      d = V55Disk.new(n)
      d.base_only(4)
    end

    # 2. super / forwarding super (multi-level chain, BSUP_OBJ_INIT, mutated param, setter, include, prepend)
    class V55Grand
      def initialize(x)
        super()
        @x = x
      end
      def compute(a) = @x + a
      def val=(v)
        @x = v
        :grand_set
      end
      def x = @x
    end

    class V55Parent < V55Grand
      def initialize(x, y)
        super(x)
        @y = y
      end
      def compute(a)
        a += 10
        super + @y
      end
      def val=(v)
        super(v + 1)
      end
    end

    class V55Child < V55Parent
      def initialize(x, y)
        super
      end
      def compute(a)
        super(a * 2) + 1
      end
    end

    module V55Mod
      def greet(who) = "mod:" + who
    end

    class V55ModUser
      include V55Mod
      def greet(who) = "user(" + super + ")"
    end

    module V55Prep
      def greet(who) = "prep[" + super + "]"
    end

    class V55PrepUser
      prepend V55Prep
      def greet(who) = "base:" + who
    end

    def v55_super_chain(x, y, a)
      c = V55Child.new(x, y)
      r1 = c.compute(a)
      r2 = (c.val = 20)
      [r1, r2, c.x, V55ModUser.new.greet("ruby"), V55PrepUser.new.greet("ruby")]
    end

    p [:v55_poly, v55_poly_dispatch(0, 3), v55_poly_dispatch(1, 3), v55_poly_dispatch(2, 3), v55_poly_dispatch(3, 3)]
    log1 = []
    p [:v55_setter, v55_setter_order(V55Square.new(1), V55Circle.new(1), log1), log1]
    p [:v55_per_arm, v55_per_arm(V55Shape.new(2), 3), v55_per_arm(V55Circle.new(2), 3), v55_per_arm(V55Square.new(2), 3)]
    log2 = []; nme = nil
    begin; v55_nil_order(false, log2); rescue NoMethodError => e; nme = e.message.include?("area_with"); end
    p [:v55_nil_order, v55_nil_order(true, log2), nme, log2]
    log3 = []
    p [:v55_safe_nav, v55_safe_nav(false, log3), v55_safe_nav(true, log3), log3]
    p [:v55_inh, v55_inherited_direct(7)]
    p [:v55_super, v55_super_chain(1, 2, 3)]
  RUBY
  v55src = File.join(dir, "v55_slice.rb")
  v55bin = File.join(dir, "v55_slice")
  File.write(v55src, v55_fixture)
  v55trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v55src, "-o", v55bin, err: [:child, :out]], &:read)
  v55_all_lir = %w[v55_make v55_poly_dispatch v55_setter_order v55_per_arm v55_nil_order
                   v55_safe_nav v55_inherited_direct v55_super_chain describe].all? do |m|
    v55trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end && v55trace.lines.any? { |l| l.include?("entry=sp_V55Child_compute backend=lir") } &&
         v55trace.lines.any? { |l| l.include?("entry=sp_V55Parent_compute backend=lir") } &&
         v55trace.lines.any? { |l| l.include?("entry=sp_V55ModUser_greet backend=lir") } &&
         v55trace.lines.any? { |l| l.include?("entry=sp_V55PrepUser___prep_0_greet backend=lir") }
  puts "v55_all_lir=#{v55_all_lir}"
  v55out = IO.popen([v55bin], &:read)
  v55gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v55bin], &:read)
  puts "v55_gc2_match=#{v55out == v55gc2}"
  puts v55out

  v55_guard_fixture = <<~'RUBY'
    class NilClass
      def v55_ping0 = "nil"
    end
    class V55PBase
      def v55_ping0 = "base"
    end
    class V55PSub < V55PBase
      def v55_ping0 = "sub"
    end
    def v55_nil_poly0(k)
      o = k == 0 ? nil : (k == 1 ? V55PBase.new : V55PSub.new)
      o.v55_ping0
    end

    class V55SBase
      def v55_sping = :base
    end
    class V55SSub < V55SBase
      def v55_sping = :sub
    end
    def v55_call_sg(o) = o.v55_sping

    class V55VBase
      def v55_vis = :base
    end
    class V55VSub < V55VBase
      def v55_vis = :sub
      private :v55_vis
    end
    def v55_call_vis(o) = o.v55_vis

    class V55AnonRest
      def initialize(*)
        super
      end
    end

    p [:v55_nil_poly0, v55_nil_poly0(0), v55_nil_poly0(1), v55_nil_poly0(2)]
    sg = V55SBase.new
    def sg.v55_sping = :singleton
    p [:v55_sg, v55_call_sg(V55SBase.new), v55_call_sg(V55SSub.new), v55_call_sg(sg)]
    v_err = nil
    begin; v55_call_vis(V55VSub.new); rescue NoMethodError; v_err = :nme; end
    if ARGV.length > 999
      class V55VSub
        public :v55_vis
      end
    end
    a_err = nil
    begin; V55AnonRest.new(1); rescue ArgumentError; a_err = :ae; end
    p [:v55_reg, v55_call_vis(V55VBase.new), v_err, a_err]
  RUBY
  v55gsrc = File.join(dir, "v55_guard.rb")
  v55gbin = File.join(dir, "v55_guard")
  File.write(v55gsrc, v55_guard_fixture)
  v55gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v55gsrc, "-o", v55gbin, err: [:child, :out]], &:read)
  puts "v55_nil_poly_lir=#{v55gtrace.lines.any? { |l| l.include?("method v55_nil_poly0 ") && l.include?("backend=lir") }}"
  puts "v55_sg_declined=#{v55gtrace.lines.any? { |l| l.include?("method v55_call_sg ") && l.include?("backend=legacy") }}"
  puts "v55_vis_declined=#{v55gtrace.lines.any? { |l| l.include?("method v55_call_vis ") && l.include?("backend=legacy") }}"
  puts "v55_anon_rest_declined=#{v55gtrace.lines.any? { |l| l.include?("entry=sp_V55AnonRest_initialize backend=legacy reason=super-init-arity") }}"
  v55gout = IO.popen([v55gbin], &:read)
  v55ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v55gbin], &:read)
  puts "v55_guard_gc2_match=#{v55gout == v55ggc2}"
  puts v55gout

  v56_fixture = <<~'RUBY'
    # 1. Plain attr_reader / attr_writer / attr_accessor, Struct, Data, frozen, safe-nav, eval order
    class V56Node
      attr_accessor :val, :nxt
      attr_reader :tag
      alias label tag
      def initialize(val, tag)
        @val = val
        @tag = tag
        @nxt = nil
      end
    end
    class V56SubNode < V56Node
    end

    V56Pair = Struct.new(:a, :b)
    V56Imm = Data.define(:k, :v)

    def v56_attr_ops(n1, n2, log)
      cur = n1
      r = (cur.val = (log << :rhs; cur = n2; 42))
      n1.nxt = n2
      [r, n1.val, n2.val, n1.label, n1.nxt.tag, cur.tag]
    end

    def v56_attr_sub(s)
      s.val = 99
      [s.val, s.tag]
    end

    def v56_attr_nil(flag, log)
      n = flag ? V56Node.new(1, "ok") : nil
      [n&.val, (n&.val = (log << :evaled; 5))]
    end

    def v56_attr_nil_err(flag, log)
      n = flag ? V56Node.new(1, "ok") : nil
      n.val = (log << :before_nil; 7)
    end

    def v56_struct_data(p1, d1)
      p1.a = p1.a + 10
      [p1.a, p1.b, d1.k, d1.v]
    end

    def v56_frozen_write(n)
      n.val = 123
    end

    # 2. BasicObject pointer-identity == / !=
    def v56_obj_eq(flag)
      a = V56Node.new(1, "a")
      b = V56Node.new(1, "b")
      c = flag ? a : nil
      [a == a, a == b, a != b, a == nil, a != nil, c == nil, c != nil, c == a, a == 1, a != "x"]
    end

    # 3. Math module functions + Math::PI / Math::E
    def v56_math(x, y)
      [Math.sqrt(x), Math.hypot(x, y), Math.log2(16), Math.log10(1000),
       Math.log(8, 2), Math.sin(0), Math.cos(0), (Math::PI > 3.14), (Math::E > 2.71)]
    end
    def v56_math_dom(x) = Math.sqrt(x)

    # 4. Integer#to_f, Float#to_i, String#[]/slice/getbyte/include?/end_with?, Hash#key?
    def v56_num_conv(i, f) = [i.to_f, f.to_i]
    def v56_str_ops(s)
      [s[1], s[-1], s[99], s[1, 3], s[1, -1], s.slice(0, 2),
       s.getbyte(0), s.getbyte(-1), s.getbyte(99),
       s.include?("ell"), s.include?("xyz"), s.end_with?("lo"), s.end_with?("hi")]
    end
    def v56_str_nil_arg(s) = s.include?(nil)
    def v56_hash_keys(hs, hi, hp)
      [hs.key?("a"), hs.has_key?("z"), hs.include?("b"), hs.member?("a"),
       hi.key?(1), hi.key?(9), hp.key?(:k), hp.key?(2)]
    end

    n1 = V56Node.new(1, "one")
    n2 = V56Node.new(2, "two")
    log1 = []
    p [:v56_attr, v56_attr_ops(n1, n2, log1), log1]
    p [:v56_sub, v56_attr_sub(V56SubNode.new(5, "sub"))]
    log2 = []
    p [:v56_safe, v56_attr_nil(false, log2), v56_attr_nil(true, log2), log2]
    log3 = []; nme = nil
    begin; v56_attr_nil_err(false, log3); rescue NoMethodError => e; nme = e.message.include?("val="); end
    p [:v56_nil_err, nme, log3]
    p [:v56_sd, v56_struct_data(V56Pair.new(5, "hi"), V56Imm.new(:k, 77))]
    nf = V56Node.new(1, "f"); nf.freeze
    ferr = nil
    begin; v56_frozen_write(nf); rescue FrozenError; ferr = :fe; end
    p [:v56_frozen, ferr]
    p [:v56_eq, v56_obj_eq(false), v56_obj_eq(true)]
    p [:v56_math, v56_math(3.0, 4.0)]
    derr = nil
    begin; v56_math_dom(-1.0); rescue Math::DomainError; derr = :de; end
    p [:v56_math_dom, derr]
    p [:v56_conv, v56_num_conv(7, -3.9)]
    fderr = nil
    begin; v56_num_conv(1, 0.0 / 0.0); rescue FloatDomainError; fderr = :fde; end
    p [:v56_fderr, fderr]
    p [:v56_str, v56_str_ops("hello")]
    serr = nil
    begin; v56_str_nil_arg("hello"); rescue TypeError; serr = :te; end
    p [:v56_str_err, serr]
    p [:v56_hkey, v56_hash_keys({ "a" => 1, "b" => 2 }, { 1 => 10 }, { k: 1, 2 => "x" })]
  RUBY
  v56src = File.join(dir, "v56_slice.rb")
  v56bin = File.join(dir, "v56_slice")
  File.write(v56src, v56_fixture)
  v56trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v56src, "-o", v56bin, err: [:child, :out]], &:read)
  v56_all_lir = %w[v56_attr_ops v56_attr_sub v56_attr_nil v56_attr_nil_err v56_struct_data
                   v56_frozen_write v56_obj_eq v56_math v56_math_dom v56_num_conv
                   v56_str_ops v56_str_nil_arg v56_hash_keys].all? do |m|
    v56trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v56_all_lir=#{v56_all_lir}"
  v56out = IO.popen([v56bin], &:read)
  v56gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v56bin], &:read)
  puts "v56_gc2_match=#{v56out == v56gc2}"
  puts v56out

  v56_guard_fixture = <<~'RUBY'
    class V56GBase
      attr_accessor :v
      def initialize(v)
        @v = v
      end
    end
    class V56GSub < V56GBase
      def v = @v * 10
      def v=(x)
        @v = x + 1
      end
    end
    def v56_g_read(o) = o.v
    def v56_g_write(o, x)
      o.v = x
    end

    V56GS = Struct.new(:x)
    def v56_g_struct_eq(a, b) = (a == b)

    class V56GEqBase
      attr_reader :x
      def initialize(x)
        @x = x
      end
    end
    class V56GEqSub < V56GEqBase
      def ==(other) = (@x == other.x)
    end
    def v56_g_eq_ov(a, b) = (a == b)

    class V56Comp
      include Comparable
      attr_reader :x
      def initialize(x)
        @x = x
      end
      def <=>(o) = @x <=> o.x
    end
    def v56_r_comp(a, b) = (a == b)

    class V56DefMark
      attr_accessor :x
    end
    def v56_r_mark(o)
      before = o.x
      o.x = 42
      [before, o.x]
    end

    class V56UndefBase
      attr_reader :x, :y
      def initialize(x, y)
        @x = x; @y = y
      end
    end
    class V56UndefSub < V56UndefBase
      undef_method :x
    end
    class V56AliasSub < V56UndefBase
      alias x y
    end
    def v56_r_undef(o) = o.x

    b = V56GBase.new(3); s = V56GSub.new(3)
    v56_g_write(b, 5); v56_g_write(s, 5)
    p [:v56_g_attr, v56_g_read(b), v56_g_read(s)]
    p [:v56_g_seq, v56_g_struct_eq(V56GS.new(1), V56GS.new(1)), v56_g_struct_eq(V56GS.new(1), V56GS.new(2))]
    p [:v56_g_eq, v56_g_eq_ov(V56GEqSub.new(7), V56GEqSub.new(7)), v56_g_eq_ov(V56GEqBase.new(7), V56GEqBase.new(7))]
    m = V56DefMark.new
    d1 = m.instance_variable_defined?(:@x)
    mr = v56_r_mark(m)
    d2 = m.instance_variable_defined?(:@x)
    uerr = nil
    begin; v56_r_undef(V56UndefSub.new(1, 2)); rescue NoMethodError; uerr = :nme; end
    p [:v56_reg, v56_r_comp(V56Comp.new(5), V56Comp.new(5)), d1, mr, d2, uerr, v56_r_undef(V56AliasSub.new(1, 2))]
  RUBY
  v56gsrc = File.join(dir, "v56_guard.rb")
  v56gbin = File.join(dir, "v56_guard")
  File.write(v56gsrc, v56_guard_fixture)
  v56gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v56gsrc, "-o", v56gbin, err: [:child, :out]], &:read)
  v56_guards_declined = %w[v56_g_read v56_g_write v56_g_struct_eq v56_g_eq_ov v56_r_comp v56_r_undef].all? do |m|
    v56gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end && v56gtrace.lines.any? { |l| l.include?("method v56_r_mark ") && l.include?("backend=lir") }
  puts "v56_guards_declined=#{v56_guards_declined}"
  v56gout = IO.popen([v56gbin], &:read)
  v56ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v56gbin], &:read)
  puts "v56_guard_gc2_match=#{v56gout == v56ggc2}"
  puts v56gout
end
