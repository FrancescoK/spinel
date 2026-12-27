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
                sp_rb_arr_shovel sp_saved_recv
                sp_rb_box_if_str sp_rb_sym_nil_bug sp_test_foo_nil]
  puts "review2_all_lir=#{required.all? { |e| trace.include?("entry=#{e} backend=lir") } && trace.include?("entry=sp_maybe_int_abs backend=legacy reason=int-wide")}"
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
  puts "opw_nil_guarded=#{otrace.include?("entry=sp_opw_nil backend=legacy reason=opw-nil") && otrace.include?("entry=sp_opw_nil_band backend=lir")}"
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
    undef_ok = false
    begin
      V53UndefPuts.new.v53_puts_undef
    rescue NoMethodError => e
      undef_ok = (e.name == :puts)
    end
    p [:v53_puts_undef, undef_ok]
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
    class V54MaybeItems
      def initialize(flag)
        @items = [1, 2] if flag
      end
      def v54_safe_list
        @items&.map { |x| x + 1 }
      end
      def v54_strict_list
        @items.map { |x| x + 1 }
      end
    end
    full = V54MaybeItems.new(true)
    empty = V54MaybeItems.new(false)
    p full.v54_safe_list, full.v54_strict_list, empty.v54_safe_list
    begin
      p empty.v54_strict_list
    rescue NoMethodError => e
      p e.name
    end

    def v54_poly_safe(flag)
      a = flag ? [10, 20] : nil
      a&.map { |x| x + 1 }
    end
    def v54_poly_strict(flag)
      a = flag ? [1] : nil
      a.map { |x| x }
    end
    p v54_poly_safe(true), v54_poly_safe(false), v54_poly_strict(true)
    begin
      v54_poly_strict(false)
    rescue NoMethodError => e
      p e.name
    end
  RUBY
  v54src = File.join(dir, "v54_slice.rb")
  v54bin = File.join(dir, "v54_slice")
  File.write(v54src, v54_fixture)
  v54trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v54src, "-o", v54bin, err: [:child, :out]], &:read)
  v54_all_lir = %w[v54_times_basic v54_times_ctrl v54_upto_downto v54_int_bounds
                   v54_range_iters v54_arr_each_mut v54_arr_each_redo v54_arr_map
                   v54_safe_map v54_arr_select_reject v54_widen_select_to_s v54_nil_map v54_nil_times
                   v54_safe_list v54_strict_list].all? do |m|
    v54trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v54_all_lir=#{v54_all_lir}"
  v54_poly_declined = %w[v54_poly_safe v54_poly_strict].all? do |m|
    v54trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy reason=call-block") }
  end
  puts "v54_poly_declined=#{v54_poly_declined}"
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
    def v54_reopen_range_select
      (1..3).select { |x| x > 5 }
    end
    p [:v54_reopen, v54_reopen_call(3, [1, 2])]
    p [:v54_reopen_range, v54_reopen_range_map, v54_reopen_range_select]
  RUBY
  v54rsrc = File.join(dir, "v54_reopen.rb")
  v54rbin = File.join(dir, "v54_reopen")
  File.write(v54rsrc, v54_reopen_fixture)
  v54rtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v54rsrc, "-o", v54rbin, err: [:child, :out]], &:read)
  puts "v54_reopen_declined=#{v54rtrace.lines.any? { |l| l.include?("method v54_reopen_call ") && l.include?("backend=legacy") } && v54rtrace.lines.any? { |l| l.include?("method v54_reopen_range_map ") && l.include?("backend=legacy") } && v54rtrace.lines.any? { |l| l.include?("method v54_reopen_range_select ") && l.include?("backend=legacy") }}"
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
  puts "v55_nil_poly_declined=#{v55gtrace.lines.any? { |l| l.include?("method v55_nil_poly0 ") && l.include?("backend=legacy reason=nil-builtin") }}"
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
  v56_guards_declined = %w[v56_g_read v56_g_write v56_g_struct_eq v56_r_comp v56_r_undef].all? do |m|
    v56gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end && %w[v56_r_mark v56_g_eq_ov].all? do |m|
    v56gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v56_guards_declined=#{v56_guards_declined}"
  v56gout = IO.popen([v56gbin], &:read)
  v56ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v56gbin], &:read)
  puts "v56_guard_gc2_match=#{v56gout == v56ggc2}"
  puts v56gout

  v58_fixture = <<~'RUBY'
    # 1. Array.new empty / size / fill / block (+ negative size, eval order, break, next, redo)
    def v58_arr_new(n, s)
      a0 = Array.new
      a1 = Array.new(n)
      a2 = Array.new(n, 7)
      a3 = Array.new(n, s)
      a4 = Array.new(n) { |i| i * 10 }
      a5 = Array.new(n) { |i| next 99 if i == 1; i }
      a6 = Array.new(n) { |i| break :stopped if i == 2; i }
      again = true
      a7 = Array.new(2) do |i|
        if i == 0 && again
          again = false
          i += 50
          redo
        end
        i
      end
      [a0, a1, a2, a3, a4, a5, a6, a7]
    end
    def v58_arr_neg_fill(log)
      Array.new(-1, (log << :fill_evaled; 42))
    end
    def v58_arr_neg_blk(log)
      Array.new(-1) { |i| log << i; i }
    end
    def v58_arr_big_blk(log)
      Array.new(1 << 62) { |i| log << i; break :ok }
    end

    # 2. Value object (vobj) initialize + MultiWriteNode parallel swap + value position
    class V58Pt
      attr_reader :x, :y
      def initialize(x, y)
        @x = x
        @y = y
      end
      def swap!
        @x, @y = @y, @x
      end
      def pair = [@x, @y]
    end
    def v58_multi(a, b)
      a, b = b, a
      r = (a, b = b + 1, a + 2)
      pt = V58Pt.new(a, b)
      pt.swap!
      [a, b, r, pt.pair]
    end

    # 3. Kernel#print + Kernel#raise (0-arg, 1-arg String, nil -> TypeError, cross-call re-raise)
    def v58_print(a, b)
      r = print(a, b)
      r.nil?
    end
    def v58_raise_msg(flag)
      s = flag ? "boom" : nil
      raise s
    end
    def v58_reraise_helper
      raise
    end
    def v58_raise_rescue(mode)
      begin
        if mode == 0
          v58_raise_msg(true)
        elsif mode == 1
          v58_raise_msg(false)
        else
          begin
            raise "inner_err"
          rescue
            v58_reraise_helper
          end
        end
      rescue TypeError
        :te
      rescue RuntimeError => e
        e.message
      end
    end

    # 4. opt-ord-rhs, opt == nil, arr[opt_int], arr[opt_int] = v (and nil recv error order)
    def v58_opt_ops(a, idx_arr, k)
      idx = idx_arr[k]
      eq_nil = (idx == nil)
      ne_nil = (idx != nil)
      ord = (!eq_nil && 5 < idx)
      got = eq_nil ? -1 : a[idx]
      a[idx] = 88 unless eq_nil
      [eq_nil, ne_nil, ord, got, a]
    end
    def v58_opt_ord_err(a)
      5 < a[99]
    end
    def v58_arr_nil_idx_order(flag, idx_arr)
      a = [10, 20] if flag
      a[idx_arr[99]]
    end
    def v58_arr_frozen_nil_idx(a, idx_arr)
      a[idx_arr[99]] = 2
    end
    def v58_str_dup_nul_bin(s)
      s.dup
    end
    def v58_str_toi_ovf(s)
      s.to_i
    end

    # 5. String ops: <, <=, >, >=, upcase/strip/reverse/dup/to_i/to_s(nil)/* /split/byteslice/index/gsub + Integer#chr
    def v58_str_ops(s, flag)
      ns = flag ? s : nil
      [s < "z", s <= "abc", s > "aaa", s >= "abd",
       "  Hi  ".strip.upcase.downcase.reverse,
       s.dup + "!",
       "42".to_i, ns.to_i, ns.to_s,
       s * 3,
       "a b  c".split, "a,b,,".split(","),
       "hello".byteslice(1, 3), "hello".byteslice(99, 2),
       "banana".index("an"), "banana".index("an", 2), "banana".index("zz"),
       "a-b-c".gsub("-", ":"),
       65.chr]
    end
    def v58_str_ord_err(flag)
      b = flag ? "a" : nil
      "a" < b
    end

    # 6. Boxed poly == / !=
    def v58_poly_eq(a, b)
      [a == b, a != b]
    end

    # 7. Class-dispatch case/when (subclass before superclass, superclass before subclass, nil, non-obj)
    class V58Base
      attr_reader :v
      def initialize(v) = (@v = v)
    end
    class V58Sub < V58Base; end
    class V58Other < V58Base; end
    def v58_case_sub_first(x)
      case x
      when V58Sub then :sub
      when V58Base then :base
      else :other
      end
    end
    def v58_case_base_first(x)
      case x
      when V58Base then :base
      when V58Sub then :sub
      else :other
      end
    end

    p [:v58_arr, v58_arr_new(3, "x")]
    l1 = []; e1 = nil
    begin; v58_arr_neg_fill(l1); rescue ArgumentError; e1 = :ae; end
    l2 = []; e2 = nil
    begin; v58_arr_neg_blk(l2); rescue ArgumentError; e2 = :ae; end
    l3 = []; e3 = nil
    begin; v58_arr_big_blk(l3); rescue ArgumentError; e3 = :ae; end
    p [:v58_arr_neg, e1, l1, e2, l2, e3, l3]
    p [:v58_multi, v58_multi(10, 20)]
    pr = v58_print("P:", 123); puts ""
    p [:v58_print_ret, pr]
    p [:v58_raise, v58_raise_rescue(0), v58_raise_rescue(1), v58_raise_rescue(2)]
    p [:v58_opt, v58_opt_ops([1, 2, 3], [2], 0), v58_opt_ops([1, 2, 3], [2], 9)]
    oe = nil; begin; v58_opt_ord_err([1]); rescue ArgumentError; oe = :ae; end
    ne1 = nil; begin; v58_arr_nil_idx_order(false, [1]); rescue NoMethodError; ne1 = :nme; end
    ne2 = nil; begin; v58_arr_nil_idx_order(true, [1]); rescue TypeError; ne2 = :te; end
    fe1 = nil; begin; v58_arr_frozen_nil_idx([1].freeze, [1]); rescue FrozenError; fe1 = :fe; end
    p [:v58_opt_errs, oe, ne1, ne2, fe1]
    sres = v58_str_ops("abc", false)
    p [:v58_str, sres, sres[8].frozen?, v58_str_ops("99", true)[7..8]]
    d1 = v58_str_dup_nul_bin("a\x00b")
    d2 = v58_str_dup_nul_bin("abc".b)
    ovf_ok = begin; v58_str_toi_ovf("99999999999999999999999999999"); :no_err; rescue RangeError; :re; end
    p [:v58_str_dup_ovf, [d1.bytesize, d1.encoding.name], [d2.bytesize, d2.encoding.name], ovf_ok]
    se = nil; begin; v58_str_ord_err(false); rescue ArgumentError; se = :ae; end
    p [:v58_str_err, se]
    p [:v58_poly_eq, v58_poly_eq(1, 1.0), v58_poly_eq("hi", "hi"), v58_poly_eq(nil, false), v58_poly_eq([1, 2], [1, 2])]
    p [:v58_case,
       v58_case_sub_first(V58Sub.new(1)), v58_case_sub_first(V58Base.new(1)), v58_case_sub_first(V58Other.new(1)), v58_case_sub_first(nil), v58_case_sub_first(42),
       v58_case_base_first(V58Sub.new(1)), v58_case_base_first(V58Base.new(1)), v58_case_base_first(nil)]
  RUBY
  v58src = File.join(dir, "v58_slice.rb")
  v58bin = File.join(dir, "v58_slice")
  File.write(v58src, v58_fixture)
  v58trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v58src, "-o", v58bin, err: [:child, :out]], &:read)
  v58_all_lir = %w[v58_arr_new v58_arr_neg_fill v58_arr_neg_blk v58_arr_big_blk v58_multi v58_print
                   v58_raise_msg v58_reraise_helper v58_opt_ops v58_opt_ord_err
                   v58_arr_nil_idx_order v58_arr_frozen_nil_idx v58_str_dup_nul_bin v58_str_toi_ovf
                   v58_str_ops v58_str_ord_err v58_poly_eq
                   v58_case_sub_first v58_case_base_first].all? do |m|
    v58trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end && v58trace.lines.any? { |l| l.include?("entry=sp_V58Pt_initialize backend=lir") }
  puts "v58_all_lir=#{v58_all_lir}"
  v58out = IO.popen([v58bin], &:read)
  v58gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v58bin], &:read)
  puts "v58_gc2_match=#{v58out == v58gc2}"
  puts v58out

  v58_guard_fixture = <<~'RUBY'
    class V58CustEq
      def ==(o) = 42
    end
    def v58_g_poly_eq(a, b) = (a == b)

    class V58CaseCls
      def self.===(o) = true
    end
    def v58_g_case(x)
      case x
      when V58CaseCls then :matched
      else :miss
      end
    end

    class Integer
      def v58_reopen_tag = 1
    end
    def v58_g_case_reopen(x)
      case x
      when Integer then :int
      else :other
      end
    end

    class NilClass
      def to_i = 777
    end
    def v58_g_nil_toi(flag)
      s = flag ? "5" : nil
      s.to_i
    end

    p [:v58_g_eq, v58_g_poly_eq(V58CustEq.new, 1), v58_g_poly_eq(1, 1)]
    p [:v58_g_case, v58_g_case(99), v58_g_case(nil), v58_g_case_reopen(42), v58_g_case_reopen("hi")]
    p [:v58_g_nil, v58_g_nil_toi(true), v58_g_nil_toi(false)]
  RUBY
  v58gsrc = File.join(dir, "v58_guard.rb")
  v58gbin = File.join(dir, "v58_guard")
  File.write(v58gsrc, v58_guard_fixture)
  v58gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v58gsrc, "-o", v58gbin, err: [:child, :out]], &:read)
  v58_guards_ok = v58gtrace.lines.any? { |l| l.include?("method v58_g_poly_eq ") && l.include?("backend=legacy") } &&
                  v58gtrace.lines.any? { |l| l.include?("method v58_g_case ") && l.include?("backend=legacy") } &&
                  v58gtrace.lines.any? { |l| l.include?("method v58_g_case_reopen ") && l.include?("backend=legacy") } &&
                  v58gtrace.lines.any? { |l| l.include?("method v58_g_nil_toi ") && l.include?("backend=legacy reason=int-wide") }
  puts "v58_guards_ok=#{v58_guards_ok}"
  v58gout = IO.popen([v58gbin], &:read)
  v58ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v58gbin], &:read)
  puts "v58_guard_gc2_match=#{v58gout == v58ggc2}"
  puts v58gout

  v59_fixture = <<~'RUBY'
    class V59Base
      attr_reader :v59_tag
      def initialize(t) = (@v59_tag = t)
    end
    class V59Sub < V59Base
    end
    class V59Alt
      attr_reader :v59_tag
      def initialize(t) = (@v59_tag = t)
    end

    def v59_isa_boxed(x)
      [x.is_a?(V59Base), x.kind_of?(V59Sub), x.is_a?(Integer), x.is_a?(Float),
       x.is_a?(Numeric), x.is_a?(String), x.is_a?(Symbol), x.is_a?(Array),
       x.is_a?(Hash), x.is_a?(TrueClass), x.is_a?(FalseClass), x.is_a?(NilClass),
       x.is_a?(Object)]
    end

    def v59_isa_typed(flag, arr)
      s = flag ? "hi" : nil
      o = arr[flag ? 0 : 99]
      b = flag
      [s.is_a?(String), s.is_a?(NilClass), s.is_a?(Object),
       o.is_a?(Integer), o.is_a?(Numeric), o.is_a?(NilClass),
       b.is_a?(TrueClass), b.is_a?(FalseClass), b.is_a?(V59Base)]
    end

    def v59_narrow_and_poly_attr(x)
      if x.is_a?(V59Sub)
        return x.v59_tag * 10
      end
      if x.is_a?(Array)
        return x.length
      end
      if x.is_a?(String)
        return x.bytesize
      end
      x.v59_tag
    end

    def v59_ewi(arr)
      out = []
      arr.each_with_index do |x, i|
        next if i == 1
        out.push(x * 10 + i)
      end
      out
    end

    def v59_sum(ia)
      s1 = ia.sum { |x| x * 2 }
      s2 = ia.sum { |x| next 0 if x == 2; x * 10 }
      [s1, s2]
    end

    def v59_raise_cls(k)
      raise ArgumentError, "bad_arg" if k == 1
      raise TypeError, "bad_type" if k == 2
      raise IndexError, "bad_idx" if k == 3
      :ok
    end

    def v59_raise_nil(flag)
      s = flag ? "custom_msg" : nil
      raise ArgumentError, s
    end

    def v59_str_nul_setbyte_sum(n)
      s = "\x00\x01\x02".b * n
      r = s.setbyte(1, 65)
      [s.bytesize, s.getbyte(0), s.getbyte(1), s.getbyte(4), r, s.sum]
    end

    def v59_setbyte_frozen(s) = s.setbyte(0, 65)

    def v59_slice_opt(flag, arr, i1, i2)
      s = flag ? "abcdef" : nil
      s[arr[i1], arr[i2]]
    end

    def v59_bit_opt(arr, idx, op)
      o = arr[idx]
      return 15 ^ o if op == 0
      return 15 & o if op == 1
      return 8 | o if op == 2
      1 << o
    end

    p [:v59_isa_u, v59_isa_boxed(V59Sub.new(1)), v59_isa_boxed(V59Base.new(2)), v59_isa_boxed(42), v59_isa_boxed(1.5)]
    p [:v59_isa_c, v59_isa_boxed("s"), v59_isa_boxed(:k), v59_isa_boxed([1, 2]), v59_isa_boxed({ 1 => 2 }), v59_isa_boxed(true), v59_isa_boxed(false), v59_isa_boxed(nil)]
    p [:v59_isa_t, v59_isa_typed(true, [7]), v59_isa_typed(false, [7])]
    nme = nil; begin; v59_narrow_and_poly_attr(99); rescue NoMethodError; nme = :nme; end
    p [:v59_poly, v59_narrow_and_poly_attr(V59Sub.new(3)), v59_narrow_and_poly_attr(V59Alt.new(7)),
       v59_narrow_and_poly_attr([10, 20, 30]), v59_narrow_and_poly_attr("abcd"), nme]
    p [:v59_ewi, v59_ewi([5, 6, 7])]
    p [:v59_sum, v59_sum([1, 2, 3]), v59_sum([])]
    e1 = begin; v59_raise_cls(1); rescue ArgumentError => e; [:ae, e.message]; end
    e2 = begin; v59_raise_cls(2); rescue TypeError => e; [:te, e.message]; end
    e3 = begin; v59_raise_cls(3); rescue IndexError => e; [:ie, e.message]; end
    e4 = begin; v59_raise_nil(false); rescue ArgumentError => e; [:ae_nil, e.message]; end
    e5 = begin; v59_raise_nil(true); rescue ArgumentError => e; [:ae_str, e.message]; end
    p [:v59_raise, e1, e2, e3, e4, e5, v59_raise_cls(0)]
    ferr = begin; v59_setbyte_frozen("abc"); rescue FrozenError; :fe; end
    p [:v59_str, v59_str_nul_setbyte_sum(2), ferr]
    se1 = begin; v59_slice_opt(true, [1, 3], 0, 99); rescue TypeError; :te; end
    se2 = begin; v59_slice_opt(false, [1, 3], 0, 99); rescue NoMethodError; :nme; end
    p [:v59_slice, v59_slice_opt(true, [1, 3], 0, 1), se1, se2]
    be1 = begin; v59_bit_opt([3], 99, 0); rescue TypeError; :te; end
    be2 = begin; v59_bit_opt([3], 99, 3); rescue TypeError; :te; end
    p [:v59_bit, [v59_bit_opt([3], 0, 0), v59_bit_opt([3], 0, 1), v59_bit_opt([3], 0, 2), v59_bit_opt([3], 0, 3)], be1, be2]
  RUBY
  v59src = File.join(dir, "v59_slice.rb")
  v59bin = File.join(dir, "v59_slice")
  File.write(v59src, v59_fixture)
  v59trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v59src, "-o", v59bin, err: [:child, :out]], &:read)
  v59_all_lir = %w[v59_isa_boxed v59_isa_typed v59_narrow_and_poly_attr v59_ewi
                   v59_sum v59_raise_cls v59_raise_nil v59_str_nul_setbyte_sum
                   v59_setbyte_frozen v59_slice_opt v59_bit_opt].all? do |m|
    v59trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v59_all_lir=#{v59_all_lir}"
  v59out = IO.popen([v59bin], &:read)
  v59gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v59bin], &:read)
  puts "v59_gc2_match=#{v59out == v59gc2}"
  puts v59out

  v59_sub_guard_fixture = <<~'RUBY'
    class V59GStr < String
    end
    def v59_g_str_sub(x) = x.is_a?(String)

    class V59GNum < Numeric
    end
    def v59_g_num_sub(x) = x.is_a?(Numeric)

    class V59GClsAttr
      attr_reader :v59_gtag
      def initialize(t) = (@v59_gtag = t)
      def self.v59_gtag = 999
    end
    def v59_g_poly_cmeth(x) = x.v59_gtag

    module V59GMod
      class ArgumentError < StandardError
      end
      def self.raise_nested = raise(ArgumentError, "nested")
    end

    def v59_g_raise_syserr = raise(SystemCallError, "foo")

    p [:v59_sg_sub, v59_g_str_sub(V59GStr.new("a")), v59_g_str_sub("b"), v59_g_num_sub(V59GNum.new), v59_g_num_sub(1)]
    p [:v59_sg_cmeth, v59_g_poly_cmeth(V59GClsAttr.new(7)), v59_g_poly_cmeth(V59GClsAttr)]
    nm_cls = begin; V59GMod.raise_nested; rescue V59GMod::ArgumentError => e; [:nested, e.message]; end
    se_msg = begin; v59_g_raise_syserr; rescue SystemCallError => e; e.message.include?("foo"); end
    p [:v59_sg_exc, nm_cls, se_msg]
  RUBY
  v59sgsrc = File.join(dir, "v59_sub_guard.rb")
  v59sgbin = File.join(dir, "v59_sub_guard")
  File.write(v59sgsrc, v59_sub_guard_fixture)
  v59sgtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v59sgsrc, "-o", v59sgbin, err: [:child, :out]], &:read)
  v59_sub_guards_ok = %w[v59_g_str_sub v59_g_num_sub v59_g_poly_cmeth raise_nested v59_g_raise_syserr].all? do |m|
    v59sgtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v59_sub_guards_ok=#{v59_sub_guards_ok}"
  v59sgout = IO.popen([v59sgbin], &:read)
  v59sggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v59sgbin], &:read)
  puts "v59_sub_guard_gc2_match=#{v59sgout == v59sggc2}"
  puts v59sgout

  v59_guard_fixture = <<~'RUBY'
    class V59GReopen
      def is_a?(c) = true
      def self.is_a?(c) = true
    end
    def v59_g_isa_ov(x) = x.is_a?(Integer)

    class Array
      alias orig_each each
      def each
        yield 99
        self
      end
    end
    def v59_g_ewi_ov(a)
      out = []
      a.each_with_index { |x, i| out.push(x + i) }
      out
    end

    class IndexError
      def initialize(m = nil)
        super("idx:" + m.to_s)
      end
    end
    def v59_g_raise_ov = raise(KeyError, "hi")

    p [:v59_g_ov, v59_g_isa_ov(V59GReopen.new), v59_g_isa_ov(V59GReopen), v59_g_isa_ov("x")]
    p [:v59_g_ewi, v59_g_ewi_ov([1, 2])]
    rm = begin; v59_g_raise_ov; rescue KeyError => e; e.message; end
    p [:v59_g_raise, rm]
  RUBY
  v59gsrc = File.join(dir, "v59_guard.rb")
  v59gbin = File.join(dir, "v59_guard")
  File.write(v59gsrc, v59_guard_fixture)
  v59gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v59gsrc, "-o", v59gbin, err: [:child, :out]], &:read)
  v59_guards_ok = %w[v59_g_isa_ov v59_g_ewi_ov v59_g_raise_ov].all? do |m|
    v59gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v59_guards_ok=#{v59_guards_ok}"
  v59gout = IO.popen([v59gbin], &:read)
  v59ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v59gbin], &:read)
  puts "v59_guard_gc2_match=#{v59gout == v59ggc2}"
  puts v59gout

  v60_fixture = <<~'RUBY'
    module V60Mod
      VAL = 42
      ARR = [10, 20, 30]
      module Sub
        TAG = :ok
      end
    end

    class V60BoxAcc
      attr_reader :acc
      def initialize(v)
        @acc = v
      end
      def bump(d)
        @acc += d
        @acc
      end
    end

    def v60_poly_add(a, b)
      a + b
    end

    def v60_poly_arith(a, b)
      [a + b, a - b, a * b, a / b, a % b]
    end

    def v60_poly_bit(a, b)
      [a << 1, a >> 1, a & b, a | b, a ^ b]
    end

    def v60_poly_cmp(a, b)
      [a < b, a <= b, a > b, a >= b]
    end

    def v60_mixed_poly(a, b)
      [10 + b, 10 - b, 10 * b, 10 < b, a + 5]
    end

    def v60_poly_nil_bit(a, b)
      [a & b, a | b, a ^ b]
    end

    def v60_poly_opw(x, arr)
      x += 5
      x -= 2
      x *= 3
      arr[0] += 10
      [x, arr[0]]
    end

    def v60_poly_to_s(x)
      x.to_s
    end

    def v60_int_bit(n, i)
      [n[0], n[i], (-1)[100], 0[5], n[-1]]
    end

    def v60_const_path
      [V60Mod::VAL, V60Mod::Sub::TAG, V60Mod::ARR.length]
    end

    def v60_each_index(a, stop_at)
      out = []
      did_redo = false
      ret = a.each_index do |i|
        if i == 1 && !did_redo
          did_redo = true
          redo
        end
        next if i == 2
        break 99 if i == stop_at
        out.push(i * 10 + a[i])
      end
      [out, ret]
    end

    box = [14, 5, "x"]
    p [:v60_add, v60_poly_add(box[0], box[1]), v60_poly_add("ab", "cd")]
    p [:v60_arith, v60_poly_arith(14, 4), v60_poly_arith(7.5, 2.5)]
    p [:v60_bit, v60_poly_bit(box[0], box[1]), v60_poly_bit(14, 4)]
    p [:v60_cmp, v60_poly_cmp(3, 5), v60_poly_cmp(5.0, 5), v60_poly_cmp("a", "b")]
    p [:v60_mixed, v60_mixed_poly(8, 3), v60_mixed_poly(8, 2.5)]
    p [:v60_nbit, v60_poly_nil_bit(nil, true), v60_poly_nil_bit(nil, false),
       v60_poly_nil_bit(true, false), v60_poly_nil_bit(false, true)]
    pa = [5, "hi"]
    p [:v60_opw, v60_poly_opw(4, pa), v60_poly_opw(1.5, [2.5, "x"])]
    ba = V60BoxAcc.new(10)
    ba2 = V60BoxAcc.new(1.5)
    p [:v60_acc, ba.bump(5), ba.bump(2.5), ba2.bump(3)]
    orig = +"hello"
    orig_s = v60_poly_to_s(orig)
    p [:v60_tos, orig_s, orig_s.equal?(orig), v60_poly_to_s(123), v60_poly_to_s(2.5),
       v60_poly_to_s(:sym), v60_poly_to_s(nil), v60_poly_to_s(true), v60_poly_to_s([1, 2])]
    p [:v60_ibit, v60_int_bit(13, 2), v60_int_bit(13, 1)]
    p [:v60_cpath, v60_const_path]
    e_arr = [1, 2, 3, 4, 5, 6]
    e_full = v60_each_index(e_arr, 99)
    e_brk = v60_each_index(e_arr, 4)
    p [:v60_eidx, e_full[0], e_full[1].equal?(e_arr), e_brk]
  RUBY
  v60src = File.join(dir, "v60_slice.rb")
  v60bin = File.join(dir, "v60_slice")
  File.write(v60src, v60_fixture)
  v60trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v60src, "-o", v60bin, err: [:child, :out]], &:read)
  v60_all_lir = %w[bump v60_poly_add v60_poly_arith v60_poly_bit v60_poly_cmp v60_mixed_poly v60_poly_nil_bit
                   v60_poly_opw v60_poly_to_s v60_int_bit v60_const_path v60_each_index].all? do |m|
    v60trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v60_all_lir=#{v60_all_lir}"
  v60out = IO.popen([v60bin], &:read)
  v60gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v60bin], &:read)
  puts "v60_gc2_match=#{v60out == v60gc2}"
  puts v60out

  v60_guard_fixture = <<~'RUBY'
    class V60GAdd
      attr_reader :v
      def initialize(v) = (@v = v)
      def +(o) = (@v + o) * 10
    end
    def v60_g_plus_ov(a, b) = a + b

    class V60GCmp
      include Comparable
      attr_reader :v
      def initialize(v) = (@v = v)
      def <=>(o) = @v <=> o.v
    end
    def v60_g_cmp_ov(a, b) = a < b

    class V60GTos
      def to_s = "custom_tos"
    end
    def v60_g_tos_ov(x) = x.to_s
    def v60_g_tos_poly_ov(x) = x.to_s

    class Array
      def each_index
        yield 77
        self
      end
    end
    def v60_g_ei_ov(a)
      out = []
      a.each_index { |i| out.push(i) }
      out
    end

    p [:v60_g_plus, v60_g_plus_ov(V60GAdd.new(3), 4), v60_g_plus_ov(3, 4)]
    p [:v60_g_cmp, v60_g_cmp_ov(V60GCmp.new(1), V60GCmp.new(2)), v60_g_cmp_ov(5, 2)]
    p [:v60_g_tos, v60_g_tos_ov(V60GTos.new), v60_g_tos_ov(99), v60_g_tos_poly_ov(99), v60_g_tos_poly_ov("ab")]
    p [:v60_g_ei, v60_g_ei_ov([1, 2])]
  RUBY
  v60gsrc = File.join(dir, "v60_guard.rb")
  v60gbin = File.join(dir, "v60_guard")
  File.write(v60gsrc, v60_guard_fixture)
  v60gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v60gsrc, "-o", v60gbin, err: [:child, :out]], &:read)
  v60_guards_ok = v60gtrace.lines.any? { |l| l.include?("method v60_g_plus_ov ") && l.include?("backend=lir") } &&
                  %w[v60_g_cmp_ov v60_g_tos_ov v60_g_tos_poly_ov v60_g_ei_ov].all? do |m|
                    v60gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
                  end
  puts "v60_guards_ok=#{v60_guards_ok}"
  v60gout = IO.popen([v60gbin], &:read)
  v60ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v60gbin], &:read)
  puts "v60_guard_gc2_match=#{v60gout == v60ggc2}"
  puts v60gout

  v60_review_fixture = <<~'RUBY'
    class V60REqAlloc
      def ==(o)
        s = "x" * 64
        s.bytesize == 0
      end
    end
    def v60_r_nil_eq(x) = (nil == x)

    $v60_hits = 0
    module V60RM
      VAL = 42
      module Sub
        VAL = 43
      end
    end
    def v60_get_m
      $v60_hits += 1
      V60RM
    end
    def v60_r_dyn_cpath = v60_get_m::VAL
    def v60_r_dyn_nested = v60_get_m::Sub::VAL

    module V60ROuter
      module Hidden
        VAL = 99
      end
      private_constant :Hidden
    end
    def v60_r_priv_cpath = V60ROuter::Hidden::VAL

    def v60_r_cls_lt(a, b) = (a < b)
    def v60_r_cls_lt_rhs(a) = (a < String)

    p [:v60_r_nileq, v60_r_nil_eq(V60REqAlloc.new), v60_r_nil_eq(nil), v60_r_nil_eq(1)]
    p [:v60_r_dyncp, v60_r_dyn_cpath, $v60_hits]
    perr = begin; v60_r_priv_cpath; rescue NameError; :ne; end
    p [:v60_r_privcp, perr]
    p [:v60_r_clslt, v60_r_cls_lt(Integer, String), v60_r_cls_lt(Integer, Numeric), v60_r_cls_lt(1, 2)]
    p [:v60_r_clslt_rhs, v60_r_cls_lt_rhs(Integer), v60_r_cls_lt_rhs(String)]
    if ARGV.length > 999
      p v60_r_dyn_nested
      p v60_r_cls_lt_rhs(1)
    end
  RUBY
  v60rsrc = File.join(dir, "v60_review.rb")
  v60rbin = File.join(dir, "v60_review")
  File.write(v60rsrc, v60_review_fixture)
  v60rtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v60rsrc, "-o", v60rbin, err: [:child, :out]], &:read)
  puts "v60_r_nil_eq_lir=#{v60rtrace.lines.any? { |l| l.include?("method v60_r_nil_eq ") && l.include?("backend=lir") }}"
  v60_r_guards_ok = %w[v60_r_dyn_cpath v60_r_dyn_nested v60_r_priv_cpath v60_r_cls_lt v60_r_cls_lt_rhs].all? do |m|
    v60rtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v60_r_guards_ok=#{v60_r_guards_ok}"
  v60rout = IO.popen([v60rbin], &:read)
  v60rgc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v60rbin], &:read)
  puts "v60_review_gc2_match=#{v60rout == v60rgc2}"
  puts v60rout

  v60_alias_guard_fixture = <<~'RUBY'
    class Integer
      alias + -
    end
    class String
      alias to_s upcase
    end
    def v60_a_plus(a, b) = (a + b)
    def v60_a_tos(x) = x.to_s
    p [:v60_a_plus, v60_a_plus(10, 3), v60_a_plus("a", "b")]
    p [:v60_a_tos, v60_a_tos("hi"), v60_a_tos(1)]
  RUBY
  v60asrc = File.join(dir, "v60_alias.rb")
  v60abin = File.join(dir, "v60_alias")
  File.write(v60asrc, v60_alias_guard_fixture)
  v60atrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v60asrc, "-o", v60abin, err: [:child, :out]], &:read)
  v60_a_guards_ok = %w[v60_a_plus v60_a_tos].all? do |m|
    v60atrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v60_a_guards_ok=#{v60_a_guards_ok}"
  v60aout = IO.popen([v60abin], &:read)
  v60agc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v60abin], &:read)
  puts "v60_alias_gc2_match=#{v60aout == v60agc2}"
  puts v60aout

  v61_fixture = <<~'RUBY'
    class V61Reg
      def load(a, f)
        @a = a
        @f = f
      end
      def pack
        ((@a & 0xff) | (@f << 8)) ^ 0x05
      end
      def opw_bits(mask)
        @a &= mask
        @a |= 4
        @a ^= 1
        @a
      end
      def bit_read(arr, j)
        @a[arr[j]]
      end
      def noop
      end
    end

    def v61_empty_void
    end

    def v61_sym_case(flag, s)
      k = s if flag
      case k
      when :a then 1
      when :b, :c then 2
      else 9
      end
    end

    def v61_opt_int_case(arr, i)
      case arr[i]
      when 0 then :zero
      when 1, 2 then :small
      else :other
      end
    end

    def v61_opt_callee(a, b = 10)
      a * 100 + b
    end

    def v61_call_opt(x, y)
      v61_opt_callee(x, y)
    end

    def v61_int_bit_opt_idx(n, arr, j)
      n[arr[j]]
    end

    def v61_bit_both_nil(a, b, log)
      a[99][(log << :idx_eval; b[99])]
    end

    def v61_bitop_order(a, log)
      a[99] & (log << :rhs_eval; 3)
    end

    class V61OptInit
      attr_accessor :sum, :extra
      def initialize(a, b = 10)
        @sum = a * 10 + b
        @extra = b
      end
    end
    def v61_make_opt_init(x, y)
      o = V61OptInit.new(x, y)
      o.sum = o.sum + 0
      o.sum
    end

    class V61EmptySgBase
      def bar_int = 42
      def bar_str = "hi"
    end

    r = V61Reg.new
    r.load(0x1ab, 3)
    p [:v61_pack, r.pack, r.opw_bits(0x0f), r.bit_read([0, 2, 3], 1), r.noop]
    v61_empty_void
    r_nil = V61Reg.new
    e_bit = begin; r_nil.pack; rescue TypeError; :te; end
    e_idx_r = begin; r_nil.bit_read([0], 0); rescue NoMethodError; :nme; end
    e_idx_a = begin; v61_int_bit_opt_idx(7, [0], 99); rescue TypeError => e; e.message; end
    log1 = []; e_both = begin; v61_bit_both_nil([1], [2], log1); rescue NoMethodError; :nme; end
    log2 = []; e_ord = begin; v61_bitop_order([1], log2); rescue TypeError; :te; end
    p [:v61_errs, e_bit, e_idx_r, e_idx_a, e_both, log1, e_ord, log2]
    p [:v61_symc, v61_sym_case(true, :a), v61_sym_case(true, :b), v61_sym_case(true, :c),
       v61_sym_case(true, :z), v61_sym_case(false, :a)]
    p [:v61_ointc, v61_opt_int_case([0, 1, 2, 9], 0), v61_opt_int_case([0, 1, 2, 9], 1),
       v61_opt_int_case([0, 1, 2, 9], 2), v61_opt_int_case([0, 1, 2, 9], 3),
       v61_opt_int_case([0, 1, 2, 9], 99)]
    p [:v61_optc, v61_call_opt(4, 7), v61_opt_callee(4), v61_make_opt_init(3, 5), V61OptInit.new(3).sum]
    sg = V61EmptySgBase.new
    def sg.bar_int; end
    def sg.bar_str; end
    p [:v61_sg_empty, V61EmptySgBase.new.bar_int, sg.bar_int, V61EmptySgBase.new.bar_str, sg.bar_str]
  RUBY
  v61src = File.join(dir, "v61_slice.rb")
  v61bin = File.join(dir, "v61_slice")
  File.write(v61src, v61_fixture)
  v61trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v61src, "-o", v61bin, err: [:child, :out]], &:read)
  v61_all_lir = %w[load pack opw_bits bit_read noop v61_empty_void v61_sym_case
                   v61_opt_int_case v61_opt_callee v61_call_opt v61_int_bit_opt_idx
                   v61_bit_both_nil v61_bitop_order v61_make_opt_init].all? do |m|
    v61trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v61_all_lir=#{v61_all_lir}"
  v61out = IO.popen([v61bin], &:read)
  v61gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v61bin], &:read)
  puts "v61_gc2_match=#{v61out == v61gc2}"
  puts v61out

  v61_guard_fixture = <<~'RUBY'
    class Symbol
      def ===(o) = true
    end
    def v61_g_sym_case(s)
      case s
      when :a then :matched
      else :other
      end
    end

    class NilClass
      def &(o) = 777
    end
    class V61GNilBit
      def set(v) = (@v = v)
      def run = (@v & 3)
    end

    def v61_g_opt_def(a, b = a + 5) = a + b
    def v61_g_opt_omit(x) = v61_g_opt_def(x)

    p [:v61_g_sym, v61_g_sym_case(:z)]
    gb = V61GNilBit.new
    p [:v61_g_nilbit, gb.run]
    gb.set(7)
    p [:v61_g_nilbit2, gb.run]
    p [:v61_g_opt, v61_g_opt_omit(10)]
  RUBY
  v61gsrc = File.join(dir, "v61_guard.rb")
  v61gbin = File.join(dir, "v61_guard")
  File.write(v61gsrc, v61_guard_fixture)
  v61gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v61gsrc, "-o", v61gbin, err: [:child, :out]], &:read)
  v61_guards_ok = %w[v61_g_sym_case run v61_g_opt_omit].all? do |m|
    v61gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v61_guards_ok=#{v61_guards_ok}"
  v61gout = IO.popen([v61gbin], &:read)
  v61ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v61gbin], &:read)
  puts "v61_guard_gc2_match=#{v61gout == v61ggc2}"
  puts v61gout

  v61_undef_band_fixture = <<~'RUBY'
    class NilClass
      undef &
    end
    def v61_g_undef_band(flag)
      x = 1 if flag
      x &= 3
      x
    end
    err = begin; v61_g_undef_band(false); rescue NoMethodError; :nme; end
    p [:v61_undef_band, v61_g_undef_band(true), err]
  RUBY
  v61usrc = File.join(dir, "v61_undef_band.rb")
  v61ubin = File.join(dir, "v61_undef_band")
  File.write(v61usrc, v61_undef_band_fixture)
  v61utrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v61usrc, "-o", v61ubin, err: [:child, :out]], &:read)
  puts "v61_undef_band_declined=#{v61utrace.lines.any? { |l| l.include?("method v61_g_undef_band ") && l.include?("backend=legacy") }}"
  v61uout = IO.popen([v61ubin], &:read)
  v61ugc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v61ubin], &:read)
  puts "v61_undef_band_gc2_match=#{v61uout == v61ugc2}"
  puts v61uout

  # v6.2 corpus-hardening & double-wb regressions (all verified against Ruby 4.0.10):
  # - single sp_gc_wb on LIR ivar/attr stores (zero double write barriers)
  # - sp_raise_site on LIR_TERM_RAISE (explicit + bare) & TY_INT / % (sp_idiv_at / sp_imod_at)
  # - bare attr_reader & bare undef precedence over top-level defs
  # - nullable Integer bitops (& | ^) in condition position (if/unless/&&/||/!)
  # - callee param_strict nil unwrap (NoMethodError vs TypeError) & eval order
  # - RK_OPT ivar read without nilbit, non-null String#to_i literal (-Wpointer-bool-conversion)
  # - box_lift_arr widening (String#split / param read) & poly attr_reader vs Proc#call/#curry
  # - NilClass override on scalar-rewritten Integer method
  v62_fixture = <<~'RUBY'
    def v62_shadow_name = "top"
    def warn(x) = [:top, x]

    class V62WbNode
      attr_accessor :left, :right
      def initialize(l, r)
        @left = l
        @right = r
      end
      def set_pair(l, r)
        self.left = l
        self.right = r
      end
    end

    class V62Raise
      def boom = raise(ArgumentError, "bad")
      def bare = raise
      def idiv(a, b) = a / b
      def imod(a, b) = a % b
    end

    class V62AttrShadow
      attr_reader :v62_shadow_name
      def initialize = (@v62_shadow_name = "attr"; @extra = [1])
      def read_bare = v62_shadow_name
    end

    class V62UndefShadow
      undef warn
      def call_undef = warn(1)
    end

    class V62BitCond
      def initialize(s) = (@at = s.index("q"))
      def low? = (@at & 1) ? true : false
      def any?(m) = (@at | m) ? "set" : "unset"
      def odd_or(v) = (@at ^ v) ? "yes" : "no"
      def none? = !(@at & 3)
      def both?(y) = ((@at & 1) && y) ? true : false
    end

    class V62Strict
      def initialize = (@rows = [[1, 2], [3]])
      def take(x) = x + 1
      def take_opt(x)
        y = x + 1
        x = nil
        y
      end
      def pass(i) = take(@rows[i][1])
      def pass_opt(i) = take_opt(@rows[i][1])
    end

    def v62_frozen_toi = "42".to_i

    class V62Holder
      def initialize(f) = (@a = f ? "x y".split : nil)
      def mutate = (@a[0] = 99; @a)
    end

    class V62ProcLike
      attr_reader :call, :curry, :superclass
      def initialize(c, k, s) = (@call = c; @curry = k; @superclass = s)
    end
    def v62_call_of(x) = x.call
    def v62_curry_of(x) = x.curry
    def v62_super_of(x) = x.superclass

    module Enumerable; def v62_em = :ok; end
    def v62_enum_nil(flag)
      a = flag ? [1] : nil
      a.v62_em
    end

    class NilClass; def v62_word = "nil_word"; end
    class Integer; def v62_word = "int_word"; end
    def v62_scalar_nil(flag)
      r = flag ? 8 : nil
      r.v62_word
    end

    n = V62WbNode.new("a", "b")
    n.set_pair("c", "d")
    p [:v62_wb, n.left, n.right]

    r = V62Raise.new
    bt1 = begin; r.boom; rescue ArgumentError => e; e.backtrace_locations.first.base_label; end
    bt2 = begin; r.bare; rescue RuntimeError => e; e.backtrace_locations.first.base_label; end
    bt3 = begin; r.idiv(1, 0); rescue ZeroDivisionError => e; e.backtrace_locations.first.label; end
    bt4 = begin; r.imod(1, 0); rescue ZeroDivisionError => e; e.backtrace_locations.first.label; end
    p [:v62_bt, bt1, bt2, bt3, bt4]

    uerr = begin; V62UndefShadow.new.call_undef; rescue NoMethodError => e; [e.class.name, e.name]; end
    p [:v62_bare, V62AttrShadow.new.read_bare, v62_shadow_name, uerr, warn(7)]

    miss = V62BitCond.new("abc"); hit = V62BitCond.new("aq")
    p [:v62_bitc, miss.low?, hit.low?, miss.any?(nil), miss.any?(2), hit.any?(2),
       miss.odd_or(false), miss.odd_or(1), hit.odd_or(1), miss.none?, hit.none?,
       miss.both?(true), hit.both?(true)]

    st = V62Strict.new
    serr = begin; st.pass(1); rescue => e; [e.class.name, e.message.include?("undefined method '+'")]; end
    serr2 = begin; st.pass_opt(1); rescue => e; [e.class.name, e.message.include?("undefined method '+'")]; end
    p [:v62_strict, st.pass(0), st.pass_opt(0), serr, serr2, v62_frozen_toi]

    p [:v62_widen, V62Holder.new(true).mutate]
    pl = V62ProcLike.new(:ok, :cur, :sup)
    p [:v62_proc, v62_call_of(pl), v62_call_of(-> { 9 }), v62_curry_of(pl), v62_curry_of(->(a, b) { a + b }).call(3).call(4),
       v62_super_of(pl), v62_super_of(String)]
    eerr = begin; v62_enum_nil(false); rescue NoMethodError; :nme; end
    p [:v62_snil, v62_scalar_nil(true), v62_scalar_nil(false), v62_enum_nil(true), eerr]
  RUBY
  v62src = File.join(dir, "v62_corpus.rb")
  v62c = File.join(dir, "v62_corpus.c")
  v62bin = File.join(dir, "v62_corpus")
  File.write(v62src, v62_fixture)
  v62ctrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", "-c", v62src, "-o", v62c, err: [:child, :out]], &:read)
  v62_no_double_wb = !File.read(v62c).lines.any? { |l| l.scan("sp_gc_wb(").size > 1 }
  v62_lir_ok = %w[boom bare idiv imod read_bare low? any? none? both? pass pass_opt v62_frozen_toi set_pair].all? do |m|
    v62ctrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  v62_guards_ok = %w[call_undef v62_call_of v62_curry_of v62_super_of v62_scalar_nil v62_enum_nil].all? do |m|
    v62ctrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  system("bin/spinel", "--lir", "--check-lir-effects", v62src, "-o", v62bin, out: File::NULL, err: File::NULL) || raise("v62 compile failed")
  puts "v62_no_double_wb=#{v62_no_double_wb}"
  puts "v62_lir_ok=#{v62_lir_ok}"
  puts "v62_guards_ok=#{v62_guards_ok}"
  v62out = IO.popen([v62bin], &:read)
  v62gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v62bin], &:read)
  puts "v62_gc2_match=#{v62out == v62gc2}"
  puts v62out

  # v6.3 coverage, perf optimizations, and corpus regression tests
  v63_fixture = <<~'RUBY'
    module V63Cfg
      LIMIT = 7
    end
    def v63_const_ok = V63Cfg::LIMIT
    def v63_const_miss = V63Cfg::MISSING_X
    class V63Base
      attr_accessor :x
      def initialize(x = 1) = (@x = x)
      def opt_ivar(v = @x) = v + 10
      def pair_ret(a, b) = (return a + 1, b + 2)
      def setter_masgn
        a, self.x = 3, 9
        [a, @x]
      end
    end
    class V63Sub < V63Base
      def x=(v); @x = v + 100; end
    end
    class V63Plain
      attr_accessor :v
      def initialize(v) = (@v = v)
      def set_both
        a, self.v = 2, 8
        [a, @v]
      end
    end
    class V63Blank < BasicObject
      def cls_err = self.class
    end
    class V63NullStrBase
      def initialize(n = 1) = (@n = n)
      def again = self.class.new(nil)
    end
    class V63NullStrSub < V63NullStrBase
      def initialize(n = "ok") = (@n = n.upcase)
    end
    class V63OrInit
      def initialize(flag) = (@arr ||= flag ? [1, 2] : [3])
      def arr = @arr
    end
    def v63_class_to_s(o) = o.class.to_s
    def v63_step_sum(n)
      a = 0
      1.step(n, 2) { |i| a += i }
      a
    end
    def v63_yield_val(x) = Fiber.yield(x)
    def v63_resume_f(f) = f.resume
    def v63_array_ops
      a = [1, 2, 3, 4]
      a.rotate!(1)
      b = a * 2
      s = b.join("-")
      c = [10, 20, 30, 40]
      sl = c.slice!(1, 2)
      c[1, 1] = [99, 100]
      c.concat([7, 8])
      fa = [1.5, 2.5]
      fa.concat([3.5])
      d = [1, 2, 3]
      d.fill(5)
      e = [1, 2]
      e.clear
      [a, s, sl, c, fa, d, e]
    end
    def v63_range_fmt_truthy(n)
      r1 = (1..n)
      r2 = (1...n)
      t = r1 ? "yes" : "no"
      ["%s:%d" % [t, n], r1, r2]
    end
    def v63_poly_idx1(x, i) = x[i]
    def v63_poly_idx2(x, i) = x[i, 2]
    def v63_while_chunked(a)
      i = 0
      s = 0
      n = a.length
      while i < n
        s += a[i]
        i += 1
      end
      s
    end
    def v63_hoist_clear(a, b)
      s = 0.0
      a.each_with_index do |x, i|
        b.clear if i == 0
        v = b[i]
        s += x * (v || 0.0)
      end
      s
    end
    def v63_rec_countdown(n)
      return 0 if n <= 0
      1 + v63_rec_countdown(n - 1)
    end
    def v63_deep_ensure(n)
      return 0 if n <= 0
      begin
        1 + v63_deep_ensure(n - 1)
      ensure
        $v63_ens += 1
      end
    end
    def v63_masgn_typed(a)
      x, y = a
      [x, y]
    end

    p [:v63_const, v63_const_ok, (begin; v63_const_miss; rescue NameError => e; e.name; end)]
    b = V63Base.new(5)
    p [:v63_opt_pair, b.opt_ivar, b.opt_ivar(20), b.pair_ret(3, 4)]
    p [:v63_masgn_sub, V63Base.new.setter_masgn, V63Sub.new.setter_masgn, V63Plain.new(0).set_both, v63_masgn_typed([11, 22])]
    p [:v63_cls, v63_class_to_s(b), (begin; V63Blank.new.cls_err; rescue ::NoMethodError; :blank_nme; end)]
    f = Fiber.new do
      s = v63_step_sum(7)
      v63_yield_val(s)
      v63_yield_val(s * 2)
    end
    p [:v63_fib, v63_resume_f(f), v63_resume_f(f)]
    p [:v63_arr, v63_array_ops]
    rf = v63_range_fmt_truthy(4)
    p [:v63_rng, rf[0], rf[1].to_a, rf[2].to_a]
    p [:v63_pidx, v63_poly_idx1([10, 20, 30], 1), v63_poly_idx1({ 1 => :ok }, 1),
       v63_poly_idx2([10, 20, 30], 1), v63_poly_idx2(["a", "b", "c"], 1)]
    p [:v63_loop, v63_while_chunked([1, 2, 3, 4, 5]), v63_hoist_clear([1.0, 2.0], [10.0, 20.0])]
    p [:v63_orinit, V63OrInit.new(true).arr, V63OrInit.new(false).arr]
    p [:v63_nullstr, (begin; V63NullStrSub.new.again; rescue NoMethodError => e; e.name; end)]
    $v63_ens = 0
    f_ens = Fiber.new { v63_deep_ensure(5) }
    p [:v63_rec, v63_rec_countdown(20), f_ens.resume, $v63_ens]
  RUBY
  v63src = File.join(dir, "v63_slice.rb")
  v63bin = File.join(dir, "v63_slice")
  File.write(v63src, v63_fixture)
  v63trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v63src, "-o", v63bin, err: [:child, :out]], &:read)
  v63_lir_ok = %w[v63_const_ok opt_ivar pair_ret set_both v63_class_to_s v63_step_sum
                  v63_yield_val v63_resume_f v63_array_ops v63_range_fmt_truthy
                  v63_poly_idx1 v63_poly_idx2 v63_while_chunked v63_hoist_clear
                  v63_rec_countdown v63_deep_ensure v63_masgn_typed].all? do |m|
    v63trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  v63_guards_ok = %w[setter_masgn cls_err].all? do |m|
    v63trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v63_lir_ok=#{v63_lir_ok}"
  puts "v63_guards_ok=#{v63_guards_ok}"
  v63out = IO.popen([v63bin], &:read)
  v63gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v63bin], &:read)
  puts "v63_gc2_match=#{v63out == v63gc2}"
  puts v63out

  # v6.4: hoisted ARRAY_GET(opt) + OPT_UNWRAP fusion, dead hoisted load elision,
  # short-loop chunked while (SP_CHUNK_FITS) + !bool chunk safety, immortal ivar
  # with literal-symbol method(:sym) / method(:[]=) + immediate LIR_BOX root elision,
  # and sp_IntArray_splice_poly fast/slow paths.
  v64_fixture = <<~'RUBY'
    class V64Box
      def initialize(mode, n)
        @box = [0.0, 5.0, 10.0, 15.0] if mode == 1
        @box = [0.0] if mode == 2
        @n = n
      end
      def scan(x, i)
        while i < @n
          b = i * 2
          return i if x >= @box[b] && x <= @box[b + 1]
          i += 1
        end
        -1
      end
      def toggle_count(n)
        k = 0
        flag = false
        while k < n
          flag = !flag if @box[0] < 10.0
          k += 1
        end
        flag
      end
      def scan_nil_ovf(i)
        while i < @n
          return @box[i + 2] + 1.0
          i += 1
        end
        0.0
      end
    end

    class V64Helper
      def ping(x) = x + 1
    end

    class V64Immortal
      def initialize
        @h = V64Helper.new
        @arr = [10, 20, 30]
        @st = :ready
        @m1 = method(:run_ok)
        @m2 = @arr.method(:[]=)
      end
      def set_arr(x)
        @m2.call(0, x)
      end
      def run_ok
        @h.ping(@arr[0])
      end
      def boxed_imm(x)
        v = [x, :ready][0]
        v == :ready ? 1 : 0
      end
    end

    def v64_chunk_edges(start_i, lim_i)
      i = start_i
      c = 0
      while i < lim_i
        c += 1
        i += 1
      end
      c
    end

    def v64_splice_do(a, st, len, rhs)
      a[st, len] = rhs
      a
    end

    bx = V64Box.new(1, 2)
    ae = begin; V64Box.new(2, 2).scan(2.0, 0); :ok; rescue ArgumentError; :ae; end
    nme = begin; V64Box.new(0, 2).scan(2.0, 0); :ok; rescue NoMethodError; :nme; end
    re_ord = begin; V64Box.new(0, 9223372036854775807).scan_nil_ovf(9223372036854775806); :ok; rescue RangeError; :re; rescue NoMethodError; :nme; end
    p [:v64_box, bx.scan(12.0, 0), bx.scan(99.0, 0), bx.toggle_count(7), bx.toggle_count(8), ae, nme, re_ord]
    p [:v64_chunk, v64_chunk_edges(5, 5), v64_chunk_edges(0, 24), v64_chunk_edges(0, 2500),
       v64_chunk_edges(9223372036854775804, 9223372036854775807)]
    imm = V64Immortal.new
    imm.set_arr(41)
    p [:v64_imm, imm.run_ok, imm.boxed_imm(:ready), imm.boxed_imm(7)]
    a = Array.new(6, 1)
    lut = Array.new(5)
    lut[0] = [10, 20, 30]
    lut[1] = [99]
    lut[2] = [7, nil]
    lut[3] = 42
    lut[4] = a
    v64_splice_do(a, 1, 3, lut[0])
    v64_splice_do(a, 0, 6, lut[4])
    v64_splice_do(a, 1, 2, lut[1])
    v64_splice_do(a, 0, 2, lut[2])
    v64_splice_do(a, 0, 1, lut[3])
    fr = Array.new(3, 1).freeze
    fe = begin; v64_splice_do(fr, 0, 1, lut[0]); :ok; rescue FrozenError; :fe; end
    ie = begin; v64_splice_do(a, 0, -1, lut[0]); :ok; rescue IndexError; :ie; end
    p [:v64_splice, [a, fe, ie]]
  RUBY
  v64src = File.join(dir, "v64_slice.rb")
  v64bin = File.join(dir, "v64_slice")
  v64c   = File.join(dir, "v64_slice.c")
  File.write(v64src, v64_fixture)
  v64trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v64src, "-o", v64bin, err: [:child, :out]], &:read)
  IO.popen(["bin/spinel", "--lir", "-c", v64src, "-o", v64c, err: [:child, :out]], &:read)
  v64_c_src = File.read(v64c)
  v64_scan_c = v64_c_src[/static [^\n]* sp_V64Box_scan\([^)]*\)\s*\{.*?\n\}/m].to_s
  v64_tog_c  = v64_c_src[/static [^\n]* sp_V64Box_toggle_count\([^)]*\)\s*\{.*?\n\}/m].to_s
  v64_run_c  = v64_c_src[/static [^\n]* sp_V64Immortal_run_ok\([^)]*\)\s*\{.*?\n\}/m].to_s
  v64_lir_ok = %w[scan toggle_count scan_nil_ovf run_ok boxed_imm v64_chunk_edges v64_splice_do].all? do |m|
    v64trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  v64_opt_ok = !v64_scan_c.empty? && !v64_scan_c.include?("sp_ofloat_of(") &&
               !v64_scan_c.match?(/\b_lt\d+ = self->iv_box;/) &&
               !v64_tog_c.empty? && !v64_tog_c.include?("_sp_lp") &&
               !v64_run_c.empty? && !v64_run_c.include?("SP_GC_ROOT")
  puts "v64_lir_ok=#{v64_lir_ok}"
  puts "v64_opt_ok=#{v64_opt_ok}"
  v64out = IO.popen([v64bin], &:read)
  v64gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v64bin], &:read)
  puts "v64_gc2_match=#{v64out == v64gc2}"
  puts v64out

  # v6.4 negative guards & adversarial regressions:
  # - send(:initialize), Object.new.method(:instance_variable_set).unbind.bind_call,
  #   alias my_init initialize, Object.instance_method(:instance_variable_set)
  #   must disable immortal ivar root elision
  # - forwarded IntArray spliced via sp_IntArray_splice_poly
  # - Base (attr_writer + def x=) overridden by Sub (attr_writer :x) in masgn
  # - blank-slate BasicObject#method_missing mutating @n inside while k < @n
  v64_guard_fixture = <<~'RUBY'
    class V64UnsafeInit
      def initialize(v)
        @buf = +"a" * v
      end
      def smash_and_read
        s = @buf
        send(:initialize, 4)
        GC.start
        s + @buf
      end
    end
    class V64Victim
      alias my_init initialize
      def initialize(v)
        @buf = +"a" * v
      end
      def smash_unbind
        s = @buf
        Object.new.method(:instance_variable_set).unbind.bind_call(self, :@buf, +"b" * 4)
        GC.start
        s + @buf
      end
      def smash_alias
        s = @buf
        my_init(4)
        GC.start
        s + @buf
      end
      def smash_im
        s = @buf
        Object.instance_method(:instance_variable_set).bind_call(self, :@buf, +"d" * 4)
        GC.start
        s + @buf
      end
    end
    def v64_fwd_splice(dst, rhs)
      dst[1, 2] = rhs
    end
    class V64WBase
      attr_reader :x, :log
      attr_writer :x
      def x=(v)
        @log = v
        @x = v + 100
      end
    end
    class V64WSub < V64WBase
      attr_writer :x
    end
    def v64_masgn_w(o)
      o.x, y = 7, 8
      [o.x, o.log, y]
    end
    class V64Blank < BasicObject
      def method_missing(m, *a)
        $v64_bl.shrink if m == :nil?
        false
      end
    end
    class V64BlankLoop
      def initialize(o)
        @o = o
        @n = 5
      end
      def shrink
        @n = 2
      end
      def count
        k = 0
        flag = false
        while k < @n
          flag = !flag if !@o.nil?
          k += 1
        end
        [k, flag]
      end
    end
    p [:v64_unsafe_init, V64UnsafeInit.new(3).smash_and_read]
    p [:v64_guards,
       V64Victim.new(3).smash_unbind,
       V64Victim.new(3).smash_alias,
       V64Victim.new(3).smash_im]
    src = [10, 20]
    lut = Array.new(2)
    lut[0] = src
    bref = lut[0]
    bref[2] = "promote"
    bref[2] = 30
    dst = Array.new(4, 1)
    v64_fwd_splice(dst, lut[0])
    p [:v64_fwd, dst]
    p [:v64_subw, v64_masgn_w(V64WBase.new), v64_masgn_w(V64WSub.new)]
    $v64_bl = V64BlankLoop.new(V64Blank.new)
    p [:v64_blank_loop, $v64_bl.count]
  RUBY
  v64gsrc = File.join(dir, "v64_guard.rb")
  v64gbin = File.join(dir, "v64_guard")
  File.write(v64gsrc, v64_guard_fixture)
  v64gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v64gsrc, "-o", v64gbin, err: [:child, :out]], &:read)
  v64_fwd_lir = v64gtrace.lines.any? { |l| l.include?("method v64_fwd_splice ") && l.include?("backend=lir") }
  puts "v64_fwd_lir=#{v64_fwd_lir}"
  v64gout = IO.popen([v64gbin], &:read)
  v64ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v64gbin], &:read)
  puts "v64_guard_gc2_match=#{v64gout == v64ggc2}"
  puts v64gout

  # v6.5: top-level native LIR lowering (classes, defs, constants, top-level
  # return + ensure + at_exit epilogue) + opt-default-nil-recv ordering.
  v65_top_fixture = <<~'RUBY'
    TOP_BASE = 100
    TOP_LABEL = "v65"

    module V65Mod
      def scaled
        @v * 3
      end
    end

    class V65Box
      include V65Mod
      SCALE = 3
      attr_accessor :v
      def initialize(v)
        @v = v
      end
      def add(a = 1, b = @v)
        a + b + @v
      end
      private
      def hidden
        99
      end
    end

    def v65_opt_nil(flag, log)
      o = flag ? V65Box.new(7) : nil
      o.add((log.push(:arg); 5))
    end

    if TOP_BASE > 50
      COND_C = TOP_BASE + 23
    end

    def v65_arm_atexit
      at_exit do
        p [:v65_atexit, $v65_log]
      end
    end

    $v65_log = []
    v65_arm_atexit

    box = V65Box.new(4)
    sum = 0
    5.times { |i| sum += i }
    r1 = v65_opt_nil(true, $v65_log)
    r2 = begin
      v65_opt_nil(false, $v65_log)
    rescue
      :nme
    end
    p [:v65_top, TOP_LABEL, TOP_BASE, COND_C, V65Box::SCALE, box.scaled, sum, r1, r2, $v65_log]

    begin
      $v65_log.push(:before_ret)
      return
    ensure
      $v65_log.push(:ensure_ran)
    end
    $v65_log.push(:unreachable)
  RUBY
  v65tsrc = File.join(dir, "v65_top.rb")
  v65tbin = File.join(dir, "v65_top")
  File.write(v65tsrc, v65_top_fixture)
  v65ttrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v65tsrc, "-o", v65tbin, err: [:child, :out]], &:read)
  v65_top_lir = v65ttrace.lines.any? { |l| l.include?("toplevel <main> entry=_sp_main_body backend=lir") }
  v65_opt_lir = v65ttrace.lines.any? { |l| l.include?("method v65_opt_nil ") && l.include?("backend=lir") }
  puts "v65_top_lir=#{v65_top_lir} v65_opt_lir=#{v65_opt_lir}"
  v65tout = IO.popen([v65tbin], &:read)
  v65tgc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v65tbin], &:read)
  puts "v65_top_gc2_match=#{v65tout == v65tgc2}"
  puts v65tout

  # v6.5 negative guards: BEGIN block and executable class-body statement must decline toplevel cleanly.
  v65_guard_fixture = <<~'RUBY'
    BEGIN { $v65_order = [:begin] }
    class V65ExecBody
      $v65_order.push(:class_body)
      def self.ok = :ok
    end
    $v65_order.push(V65ExecBody.ok)
    p [:v65_guard, $v65_order]
  RUBY
  v65gsrc = File.join(dir, "v65_guard.rb")
  v65gbin = File.join(dir, "v65_guard")
  File.write(v65gsrc, v65_guard_fixture)
  v65gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v65gsrc, "-o", v65gbin, err: [:child, :out]], &:read)
  v65_guard_legacy = v65gtrace.lines.any? { |l| l.include?("toplevel <main> entry=_sp_main_body backend=legacy") }
  puts "v65_guard_legacy=#{v65_guard_legacy}"
  v65gout = IO.popen([v65gbin], &:read)
  v65ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v65gbin], &:read)
  puts "v65_guard_gc2_match=#{v65gout == v65ggc2}"
  puts v65gout

  # v6.5 review regressions: B1 (dropped version-cell conditional def at top-level),
  # B2 (polymorphic superclass receiver with subclass attr_writer shadowing def,
  # both CP_DIRECT and CP_SWITCH), and B3 (class-body IntArray const read in loop).
  v65_rev_fixture = <<~'RUBY'
    flag = 1 == 1
    if flag
      def v65_unused_cond_def
        1
      end
    end

    class V65ArrHost
      DATA = [10, 20, 30]
    end
    sum_c = 0
    i = 0
    while i < 3
      sum_c += V65ArrHost::DATA[i]
      i += 1
    end

    class V65DP1
      def initialize; @z = 0; end
      attr_reader :z
      def z=(v); @z = v * 10; end
    end
    class V65DM1 < V65DP1
      attr_writer :z
    end
    def v65_set_direct(o, v)
      o.z = v
    end

    class V65DP2
      def initialize; @z = 0; end
      attr_reader :z
      def z=(v); @z = v * 10; end
    end
    class V65DM2 < V65DP2
      attr_writer :z
    end
    class V65DS2 < V65DP2
      def z=(v); @z = v * 100; end
    end
    def v65_set_switch(o, v)
      o.z = v
    end

    m_direct = V65DM1.new
    m_direct.z = 3
    a1 = V65DP1.new; v65_set_direct(a1, 3)
    b1 = V65DM1.new; v65_set_direct(b1, 3)
    a2 = V65DP2.new; v65_set_switch(a2, 3)
    b2 = V65DM2.new; v65_set_switch(b2, 3)
    c2 = V65DS2.new; v65_set_switch(c2, 3)
    p [:v65_rev, sum_c, m_direct.z, a1.z, a2.z, c2.z]
  RUBY
  v65rsrc = File.join(dir, "v65_rev.rb")
  v65rbin = File.join(dir, "v65_rev")
  File.write(v65rsrc, v65_rev_fixture)
  v65rtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v65rsrc, "-o", v65rbin, err: [:child, :out]], &:read)
  v65_rev_top_lir = v65rtrace.lines.any? { |l| l.include?("toplevel <main> entry=_sp_main_body backend=lir") }
  v65_b2_declined = v65rtrace.lines.any? { |l| l.include?("method v65_set_direct ") && l.include?("backend=legacy") && l.include?("reason=attr-sub-shadow") } &&
                    v65rtrace.lines.any? { |l| l.include?("method v65_set_switch ") && l.include?("backend=legacy") }
  puts "v65_rev_top_lir=#{v65_rev_top_lir} v65_b2_declined=#{v65_b2_declined}"
  v65rout = IO.popen([v65rbin], &:read)
  v65rgc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v65rbin], &:read)
  puts "v65_rev_gc2_match=#{v65rout == v65rgc2}"
  puts v65rout

  # v6.6: typed & multi-clause rescue / rescue => e / else, top-level ARGV,
  # Kernel#Integer(x) / Kernel#Float(x), and poly.to_i / poly.to_f.
  v66_fixture = <<~'RUBY'
    class V66MyErr < StandardError
    end

    def v66_exc_info(e)
      [e.class.name, e.message]
    end

    def v66_exc_bang(e)
      [e.class.name, e.message, e.equal?($!)]
    end

    def v66_raise_my
      raise V66MyErr, "custom"
    end

    def v66_call_dyn
      v66_rescue_dyn(ArgumentError)
    end

    def v66_rescue_multi(mode)
      tag = :none
      begin
        if mode == 1
          raise ArgumentError, "bad arg"
        elsif mode == 2
          raise TypeError, "bad type"
        elsif mode == 3
          v66_raise_my
        elsif mode == 4
          raise "plain"
        elsif mode == 5
          return 10 / 0
        end
        tag = :ok
      rescue ArgumentError, TypeError => e
        return [:at, v66_exc_bang(e)]
      rescue V66MyErr => e
        return [:my, v66_exc_info(e)]
      rescue ZeroDivisionError => e
        return [:zd, v66_exc_info(e)[0]]
      rescue => e
        return [:bare, v66_exc_info(e)]
      else
        tag = :else_ran
      end
      [tag, 42]
    end

    def v66_rescue_catchall(kind)
      e = :none
      begin
        if kind == 1
          raise RuntimeError, "rt"
        elsif kind == 2
          raise ScriptError, "sc"
        end
        :clean
      rescue Exception => e
        v66_exc_info(e)
      end
    end

    def v66_rescue_unmatched
      begin
        raise TypeError, "unmatched"
      rescue ArgumentError
        :wrong
      end
    end

    def v66_rescue_else_raises
      begin
        1
      rescue
        :caught_wrong
      else
        raise ArgumentError, "from_else"
      end
    end

    def v66_rescue_dyn(cls)
      begin
        raise ArgumentError, "dyn"
      rescue cls
        :caught_dyn
      end
    end

    def v66_kconv_int(x)
      Integer(x)
    end

    def v66_kconv_flt(x)
      Float(x)
    end

    def v66_poly_to_i(v)
      v.to_i
    end

    def v66_poly_to_f(v)
      v.to_f
    end

    a0 = ARGV[0]
    a1 = ARGV[1]
    n_def = (a0 || 7).to_i
    f_def = (a1 || 2.25).to_f
    ki_arg = Integer(a0 || "21")
    kf_arg = Float(a1 || "3.5")
    p [:v66_argv, n_def, f_def, ki_arg, kf_arg]

    p [:v66_r0, v66_rescue_multi(0)]
    p [:v66_r1, v66_rescue_multi(1)]
    p [:v66_r2, v66_rescue_multi(2)]
    p [:v66_r3, v66_rescue_multi(3)]
    p [:v66_r4, v66_rescue_multi(4)]
    p [:v66_r5, v66_rescue_multi(5)]
    p [:v66_ca, v66_rescue_catchall(0), v66_rescue_catchall(1), v66_rescue_catchall(2)]
    u_res = begin
      v66_rescue_unmatched
    rescue TypeError => e
      v66_exc_info(e)
    end
    el_res = begin
      v66_rescue_else_raises
    rescue ArgumentError => e
      v66_exc_info(e)
    end
    p [:v66_prop, u_res, el_res, v66_call_dyn]

    ki_nil = begin; v66_kconv_int(nil); rescue TypeError; :type_err; end
    ki_bad = begin; v66_kconv_int("bad"); rescue ArgumentError; :arg_err; end
    kf_nil = begin; v66_kconv_flt(nil); rescue TypeError; :type_err; end
    p [:v66_kconv, v66_kconv_int(42), v66_kconv_int(3.9), v66_kconv_int("17"), ki_nil, ki_bad,
       v66_kconv_flt(5), v66_kconv_flt("1.25"), kf_nil]

    pi_true = begin; v66_poly_to_i(true); rescue NoMethodError; :nme; end
    pf_true = begin; v66_poly_to_f(true); rescue NoMethodError; :nme; end
    p [:v66_pnum, v66_poly_to_i(nil), v66_poly_to_i(12), v66_poly_to_i(3.7), v66_poly_to_i("42"), pi_true,
       v66_poly_to_f(nil), v66_poly_to_f(12), v66_poly_to_f("4.5"), pf_true]
  RUBY
  v66src = File.join(dir, "v66_slice.rb")
  v66bin = File.join(dir, "v66_slice")
  File.write(v66src, v66_fixture)
  v66trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v66src, "-o", v66bin, err: [:child, :out]], &:read)
  v66_top_lir = v66trace.lines.any? { |l| l.include?("toplevel <main> entry=_sp_main_body backend=lir") }
  v66_lir_ok = %w[v66_rescue_multi v66_rescue_catchall v66_rescue_unmatched v66_rescue_else_raises
                  v66_kconv_int v66_kconv_flt v66_poly_to_i v66_poly_to_f].all? do |m|
    v66trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  v66_dyn_guard = v66trace.lines.any? { |l| l.include?("method v66_rescue_dyn ") && l.include?("backend=legacy") }
  puts "v66_top_lir=#{v66_top_lir} v66_lir_ok=#{v66_lir_ok} v66_dyn_guard=#{v66_dyn_guard}"
  v66out0 = IO.popen([v66bin], &:read)
  v66gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v66bin], &:read)
  v66out1 = IO.popen([v66bin, "15", "4.5"], &:read)
  v66gc2_1 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v66bin, "15", "4.5"], &:read)
  puts "v66_gc2_match=#{v66out0 == v66gc2 && v66out1 == v66gc2_1}"
  puts v66out0
  puts v66out1.lines.first

  # v6.6 negative guard: user def to_i must decline poly.to_i cleanly
  v66_ov_fixture = <<~'RUBY'
    class V66Num
      def to_i = 777
    end
    def v66_ov_toi(v) = v.to_i
    p [:v66_ov, v66_ov_toi(V66Num.new), v66_ov_toi("12"), v66_ov_toi(nil)]
  RUBY
  v66osrc = File.join(dir, "v66_ov.rb")
  v66obin = File.join(dir, "v66_ov")
  File.write(v66osrc, v66_ov_fixture)
  v66otrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v66osrc, "-o", v66obin, err: [:child, :out]], &:read)
  v66_ov_guard = v66otrace.lines.any? { |l| l.include?("method v66_ov_toi ") && l.include?("backend=legacy") }
  puts "v66_ov_guard=#{v66_ov_guard}"
  v66oout = IO.popen([v66obin], &:read)
  v66ogc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v66obin], &:read)
  puts "v66_ov_gc2_match=#{v66oout == v66ogc2}"
  puts v66oout

  # v6.6 review regressions: scoped value constant, constant-alias parent, and
  # non-class parent rescue operands must decline cleanly and raise TypeError/NameError.
  v66_rguard_fixture = <<~'RUBY'
    class V66GMyErr < StandardError
    end
    module V66GMod
      V66GMyErr = 123
    end
    module V66GEmpty
    end
    V66GAlias = V66GEmpty
    V66GNotCls = 1

    def v66_rg_shadow
      begin
        raise "boom"
      rescue V66GMod::V66GMyErr
        :wrong
      end
    end

    def v66_rg_alias
      begin
        raise "boom"
      rescue V66GAlias::V66GMyErr
        :wrong
      end
    end

    def v66_rg_noncls
      begin
        raise "boom"
      rescue V66GNotCls::V66GMyErr
        :wrong
      end
    end

    r1 = begin; v66_rg_shadow; rescue TypeError; :type_err; end
    r2 = begin; v66_rg_alias; rescue NameError; :name_err; end
    r3 = begin; v66_rg_noncls; rescue TypeError; :type_err; rescue RuntimeError; :rt_err; end
    p [:v66_rg, r1, r2, r3 != :wrong]
  RUBY
  v66rgsrc = File.join(dir, "v66_rguard.rb")
  v66rgbin = File.join(dir, "v66_rguard")
  File.write(v66rgsrc, v66_rguard_fixture)
  v66rgtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v66rgsrc, "-o", v66rgbin, err: [:child, :out]], &:read)
  v66_rg_declined = %w[v66_rg_shadow v66_rg_alias v66_rg_noncls].all? do |m|
    v66rgtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v66_rg_declined=#{v66_rg_declined}"
  v66rgout = IO.popen([v66rgbin], &:read)
  v66rggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v66rgbin], &:read)
  puts "v66_rg_gc2_match=#{v66rgout == v66rggc2}"
  puts v66rgout

  # v6.7: LIR_CONST_CLASS, combined begin/rescue[/else]/ensure, and
  # BP_STR_START_WITH / BP_HASH_KEYS / BP_HASH_DELETE / BP_RANGE_TO_A / BP_POW
  v67_fixture = <<~'RUBY'
    class V67Cls
    end
    module V67Mod
      class V67Sub
      end
    end

    def v67_exc_msg(e)
      e.message
    end

    def v67_const_classes
      c1 = V67Cls
      c2 = V67Mod::V67Sub
      c3 = Integer
      c4 = ::String
      c5 = ArgumentError
      c6 = Math
      [c1.to_s, c2.to_s, c3.to_s, c4.to_s, c5.to_s, c6.to_s]
    end

    def v67_exc_combo(mode, log)
      begin
        log.push(:body)
        if mode == 1
          raise ArgumentError, "ae1"
        elsif mode == 2
          raise TypeError, "te2"
        elsif mode == 3
          return :early_body
        elsif mode == 4
          raise ArgumentError, "ae4"
        elsif mode == 5
          raise ArgumentError, "ae5"
        end
        :body_val
      rescue ArgumentError => e
        log.push(:rescue)
        return :early_rescue if mode == 4
        raise RuntimeError, "re5" if mode == 5
        v67_exc_msg(e)
      else
        log.push(:else)
        raise IndexError, "ie6" if mode == 6
        :else_val
      ensure
        log.push(:ensure)
      end
    end

    def v67_start_with(flag_r, flag_p)
      s = flag_r ? "hello world" : nil
      p_arg = flag_p ? "hello" : nil
      s.start_with?(p_arg)
    end

    def v67_start_with_basic(s, p_arg)
      [s.start_with?(p_arg), s.start_with?(""), s.start_with?("xyz")]
    end

    def v67_hash_keys_delete(flag_nil)
      h_si = { "a" => 10, "b" => 20 }
      k_si = h_si.keys
      d_si1 = h_si.delete("a")
      d_si2 = h_si.delete("missing")
      s_nil = flag_nil ? nil : "b"
      d_si3 = h_si.delete(s_nil)

      h_ii = { 1 => 100, 2 => 200 }
      k_ii = h_ii.keys
      d_ii1 = h_ii.delete(1)
      d_ii2 = h_ii.delete(99)

      h_ss = { "x" => "foo", "y" => "bar" }
      k_ss = h_ss.keys
      d_ss1 = h_ss.delete("x")
      d_ss2 = h_ss.delete("z")

      h_sp = { "k" => 7, "m" => "hi" }
      k_sp = h_sp.keys
      d_sp1 = h_sp.delete("k")
      d_sp2 = h_sp.delete("none")

      h_pp = { 1 => "one", "two" => 2 }
      k_pp = h_pp.keys
      d_pp1 = h_pp.delete(1)
      d_pp2 = h_pp.delete(:nope)

      [k_si, [d_si1, d_si2, d_si3, h_si.size],
       k_ii, [d_ii1, d_ii2, h_ii.size],
       k_ss, [d_ss1, d_ss2, h_ss.size],
       k_sp, [d_sp1, d_sp2, h_sp.size],
       k_pp.size, [d_pp1, d_pp2, h_pp.size]]
    end

    def v67_sym_hash_delete(h_sym, flag_nil)
      sym_k = :foo unless flag_nil
      d1 = h_sym.delete(sym_k)
      d2 = h_sym.delete(:foo)
      [d1, d2, h_sym.size]
    end

    def v67_hash_del_frozen(h)
      h.delete("a")
    end

    def v67_range_to_a(a, b)
      [(a..b).to_a, (a...b).to_a, (5..2).to_a]
    end

    def v67_pow(a, b, f)
      [a ** 10, a ** 0, 0 ** 0, a ** f, f ** b, f ** f, (-2.0) ** 3]
    end

    p [:v67_cls, v67_const_classes]

    r0 = begin; l = []; v = v67_exc_combo(0, l); [v, l]; end
    r1 = begin; l = []; v = v67_exc_combo(1, l); [v, l]; end
    r2 = begin; l = []; v = begin; v67_exc_combo(2, l); rescue TypeError => e; [:caught_te, e.message]; end; [v, l]; end
    r3 = begin; l = []; v = v67_exc_combo(3, l); [v, l]; end
    r4 = begin; l = []; v = v67_exc_combo(4, l); [v, l]; end
    r5 = begin; l = []; v = begin; v67_exc_combo(5, l); rescue RuntimeError => e; [:caught_re, e.message]; end; [v, l]; end
    r6 = begin; l = []; v = begin; v67_exc_combo(6, l); rescue IndexError => e; [:caught_ie, e.message]; end; [v, l]; end
    p [:v67_exc0, r0, r1, r2]
    p [:v67_exc1, r3, r4, r5, r6]

    sw_te = begin; v67_start_with(true, false); rescue TypeError; :te; end
    sw_nme = begin; v67_start_with(false, true); rescue NoMethodError; :nme; end
    p [:v67_sw, v67_start_with_basic("hello world", "hello"), v67_start_with(true, true), sw_te, sw_nme]

    fh = { "a" => 1 }.freeze
    h_fe = begin; v67_hash_del_frozen(fh); rescue FrozenError; :fe; end
    p [:v67_hash0, v67_hash_keys_delete(false), v67_sym_hash_delete({ foo: 11, bar: "ok" }, false)]
    p [:v67_hash1, v67_hash_keys_delete(true), v67_sym_hash_delete({ foo: 11, bar: "ok" }, true), h_fe]
    p [:v67_rng, v67_range_to_a(1, 4)]
    p [:v67_pow, v67_pow(2, 10, 0.5)]
  RUBY
  v67src = File.join(dir, "v67_slice.rb")
  v67bin = File.join(dir, "v67_slice")
  File.write(v67src, v67_fixture)
  v67trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v67src, "-o", v67bin, err: [:child, :out]], &:read)
  v67_all_lir = %w[v67_const_classes v67_exc_combo v67_start_with v67_start_with_basic
                   v67_hash_keys_delete v67_sym_hash_delete v67_hash_del_frozen
                   v67_range_to_a v67_pow].all? do |m|
    v67trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v67_all_lir=#{v67_all_lir}"
  v67out = IO.popen([v67bin], &:read)
  v67gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v67bin], &:read)
  puts "v67_gc2_match=#{v67out == v67gc2}"
  puts v67out

  # v6.7 negative guards: private constant, reopened Range#each, Regexp start_with?,
  # negative literal **, nullable RK_OPT pow recv, signed pow no_gc soundness, paren neg pow
  v67_guard_fixture = <<~'RUBY'
    module V67GPriv
      class Secret
      end
      private_constant :Secret
    end
    class Range
      def each
        yield 42
        self
      end
    end
    def v67_g_priv
      V67GPriv::Secret
    end
    def v67_g_range_toa
      (1..3).to_a
    end
    def v67_g_sw_re(s)
      s.start_with?(/\Ahe/)
    end
    def v67_g_neg_pow
      2 ** -1
    end
    def v67_g_opt_pow(flag)
      x = 2 if flag
      x ** 3
    end
    def v67_g_paren_neg_pow
      [1 ** (-2), (-1) ** (-3), 1 ** -2]
    end
    def v67_g_pow_helper(a, b)
      a ** b
    end
    def v67_g_pow_caller(x)
      s = "hello " + x
      r = v67_g_pow_helper(2, -1)
      s + r.to_s
    end
    p_err = begin; v67_g_priv; rescue NameError; :name_err; end
    o_err = begin; v67_g_opt_pow(false); rescue NoMethodError; :nme; end
    p [:v67_guard, p_err, v67_g_range_toa, v67_g_sw_re("hello"), v67_g_neg_pow.to_s,
       v67_g_opt_pow(true), o_err, v67_g_paren_neg_pow, v67_g_pow_caller("world")]
  RUBY
  v67gsrc = File.join(dir, "v67_guard.rb")
  v67gbin = File.join(dir, "v67_guard")
  File.write(v67gsrc, v67_guard_fixture)
  v67gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v67gsrc, "-o", v67gbin, err: [:child, :out]], &:read)
  v67_guards_ok = %w[v67_g_priv v67_g_range_toa v67_g_sw_re v67_g_neg_pow
                     v67_g_opt_pow v67_g_paren_neg_pow v67_g_pow_helper].all? do |m|
    v67gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end && v67gtrace.lines.any? { |l| l.include?("method v67_g_pow_caller ") && l.include?("backend=lir") }
  puts "v67_guards_ok=#{v67_guards_ok}"
  v67gout = IO.popen([v67gbin], &:read)
  v67ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v67gbin], &:read)
  puts "v67_guard_gc2_match=#{v67gout == v67ggc2}"
  puts v67gout

  # v6.8: LIR_CLASS_PRESENT_CHK, LIR_TERM_RAISE_NOMETHOD with args,
  # BP_ARR_DUP/POP/SHIFT/REVERSE_BANG/EQ/NE, ANP_EMPTY hint, LIR_STR_APPEND mode 3, LIR_PIDX_SYM
  v68_fixture = <<~'RUBY'
    def v68_make_fwd(x)
      V68Fwd.new(x).v
    end
    def v68_tag_fwd
      V68Fwd.tag
    end
    e_before_new = begin; v68_make_fwd(1); rescue NameError; :name_err; end
    e_before_tag = begin; v68_tag_fwd; rescue NameError; :name_err; end

    class V68Fwd
      def self.tag = :fwd_ok
      def initialize(v) = (@v = v)
      def v = @v
      def bump = (@v += 1)
    end

    def v68_poly_nomethod(x, log)
      x.v68_totally_missing_meth((log.push(:a1); 10), (log.push(:a2); "hi"))
    end

    def v68_arr_ops(flag_nil)
      a = Array.new
      a.push(1)
      a.push(2)
      a.push(3)
      b = a.dup
      p1 = b.pop
      s1 = b.shift
      b.reverse!
      a.reverse!
      eq1 = (a == [3, 2, 1])
      ne1 = (a != b)
      na = [10, 20] if !flag_nil
      nd = na.dup
      eq_nil = (na == nil)
      eq_na = (na == a)

      fa = [1.5, 2.5]
      fd = fa.dup
      fp = fd.pop
      fs = fd.shift
      fe = fd.pop

      sa = ["x", "y", "z"]
      sd = sa.dup
      sp = sd.pop
      ss = sd.shift
      sd.reverse!
      seq = (sd == ["y"])

      pa = [1, "two", :three]
      pd = pa.dup
      pp1 = pd.pop
      ps1 = pd.shift
      pd.reverse!
      pd2 = ["two", 1]
      pd2.pop
      peq = (pd == pd2)

      [a, b, p1, s1, eq1, ne1, nd, eq_nil, eq_na, [fp, fs, fe], [sp, ss, seq], [pp1, ps1, peq]]
    end

    def v68_arr_nil_pop(flag)
      a = [1] if flag
      a.pop
    end

    def v68_arr_frozen_rev(a)
      a.reverse!
    end

    def v68_arr_frozen_pop(a)
      a.pop
    end

    def v68_str_poly_append(buf, item, extra)
      buf << item[:title] << ":" << item[:price].to_s << ":" << extra
      buf
    end

    p [:v68_fwd, e_before_new, e_before_tag, v68_make_fwd(42), v68_tag_fwd]

    nlog = []
    nres = begin
      v68_poly_nomethod(123, nlog)
    rescue NoMethodError => e
      [e.name, e.args, nlog]
    end
    nlog2 = []
    nres2 = begin
      v68_poly_nomethod("abc", nlog2)
    rescue NoMethodError => e
      [e.name, e.args, nlog2]
    end
    p [:v68_nm, nres, nres2]

    p [:v68_arr0, v68_arr_ops(false)]
    p [:v68_arr1, v68_arr_ops(true)]
    np_err = begin; v68_arr_nil_pop(false); rescue NoMethodError; :nme; end
    fa_frz = [1, 2].freeze
    fr_err = begin; v68_arr_frozen_rev(fa_frz); rescue FrozenError; :fe; end
    fp_err = begin; v68_arr_frozen_pop(fa_frz); rescue FrozenError; :fe; end
    p [:v68_arr_err, v68_arr_nil_pop(true), np_err, fr_err, fp_err]

    items = [{ title: "item0", price: 7 }]
    s1 = +"["
    v68_str_poly_append(s1, items[0], 65)
    s_nil_err = begin; v68_str_poly_append(+"", items[0], nil); rescue TypeError; :te; end
    s_enc_err = begin; v68_str_poly_append(+"", items[0], Encoding::UTF_8); rescue TypeError; :te_enc; end
    s_frz_err = begin; v68_str_poly_append("frozen", items[0], "!"); rescue FrozenError; :fe; end
    p [:v68_str_poly, s1, s_nil_err, s_enc_err, s_frz_err]
  RUBY
  v68src = File.join(dir, "v68_slice.rb")
  v68bin = File.join(dir, "v68_slice")
  File.write(v68src, v68_fixture)
  v68trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v68src, "-o", v68bin, err: [:child, :out]], &:read)
  v68_all_lir = %w[v68_make_fwd v68_tag_fwd v68_poly_nomethod v68_arr_ops
                   v68_arr_nil_pop v68_arr_frozen_rev v68_arr_frozen_pop
                   v68_str_poly_append].all? do |m|
    v68trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v68_all_lir=#{v68_all_lir}"
  v68out = IO.popen([v68bin], &:read)
  v68gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v68bin], &:read)
  puts "v68_gc2_match=#{v68out == v68gc2}"
  puts v68out

  # v6.8 negative guards: reopened String#== declines StrArray#==,
  # method_missing declines poly nomethod
  v68_guard_fixture = <<~'RUBY'
    class String
      alias orig_eq ==
      def ==(o)
        false
      end
    end
    class V68MM
      def method_missing(m, *a)
        [:mm, m, a]
      end
    end
    class V68SubArr < Array
      def to_str = "sub"
    end
    def v68_g_str_arr_eq(a, b)
      a == b
    end
    def v68_g_poly_mm(x)
      x.v68_unknown_for_mm(7)
    end
    def v68_g_ptr_arr_rev(a)
      a.reverse!
    end
    def v68_g_sym_idx_mm(x)
      x[:title]
    end
    def v68_str_append_sub(buf, extra)
      buf << extra
      buf
    end
    mm_e = begin; v68_g_poly_mm(123); rescue NoMethodError => e; e.name; end
    pa_e = begin; v68_g_ptr_arr_rev([[1], [2]].freeze); rescue FrozenError; :fe; end
    sb = +"pre:"
    v68_str_append_sub(sb, "a")
    v68_str_append_sub(sb, V68SubArr.new)
    p [:v68_guard, v68_g_str_arr_eq(["a"], ["a"]), v68_g_poly_mm(V68MM.new), mm_e, pa_e,
       v68_g_sym_idx_mm(V68MM.new), v68_g_sym_idx_mm({ title: "ok" }), sb]
  RUBY
  v68gsrc = File.join(dir, "v68_guard.rb")
  v68gbin = File.join(dir, "v68_guard")
  File.write(v68gsrc, v68_guard_fixture)
  v68gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v68gsrc, "-o", v68gbin, err: [:child, :out]], &:read)
  v68_guards_ok = v68gtrace.lines.any? { |l| l.include?("method v68_g_str_arr_eq ") && l.include?("backend=legacy") && l.include?("reason=arr-eq-elem-override") } &&
                  %w[v68_str_append_sub v68_g_ptr_arr_rev].all? do |m|
                    v68gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
                  end &&
                  %w[v68_g_poly_mm v68_g_sym_idx_mm].all? do |m|
                    v68gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
                  end
  puts "v68_guards_ok=#{v68_guards_ok}"
  v68gout = IO.popen([v68gbin], &:read)
  v68ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v68gbin], &:read)
  puts "v68_guard_gc2_match=#{v68gout == v68ggc2}"
  puts v68gout

  # v6.10: Set / plain user binop hook dispatch, has_arysub + method() non-interference,
  # fast sp_poly_bitop, and LIR_POLY_CASE_INT boxed integer switch.
  v610_fixture = <<~'RUBY'
    require "set"

    class V610Map < Hash
    end

    def v610_bit_ops(a, b)
      [a & b, a | b, a ^ b]
    end

    def v610_shift_ops(a, b)
      [a << b, a >> b]
    end

    def v610_arith_ord(a, b)
      [a + b, a - b, a < b, a <= b, a > b, a >= b]
    end

    def v610_poly_case_int(x)
      case x
      when 0 then :zero
      when 1, 2 then :small
      when -1 then :neg
      else :miss
      end
    end

    def v610_poly_case_loop(arr)
      i = 0
      acc = 0
      while i < arr.length
        case arr[i]
        when 1 then acc += 10
        when 2 then break
        else acc += 1
        end
        i += 1
      end
      acc
    end

    m_ref = method(:v610_bit_ops)
    hmap = V610Map.new
    hmap[:k] = 1

    s1 = Set[1, 2]
    s2 = Set[2, 3]
    s3 = Set[1]
    p [:v610_bit_int, v610_bit_ops(0b1100, 0b1010), v610_shift_ops(3, 2)]
    p [:v610_bit_set, v610_bit_ops(s1, s2).map { |s| s.to_a.sort }]
    p [:v610_ao_int, v610_arith_ord(10, 4), v610_arith_ord(4, 4)]
    ao_set = v610_arith_ord(s1, s3)
    p [:v610_ao_set, ao_set[0].to_a.sort, ao_set[1].to_a.sort, ao_set[2], ao_set[3], ao_set[4], ao_set[5]]
    p [:v610_case, v610_poly_case_int(0), v610_poly_case_int(1), v610_poly_case_int(1.0),
       v610_poly_case_int(2), v610_poly_case_int(-1), v610_poly_case_int("x"),
       v610_poly_case_int(nil), v610_poly_case_int(s3)]
    p [:v610_cloop, v610_poly_case_loop([1, "a", 1.0, 2, 1]), m_ref.name, hmap[:k]]
  RUBY
  v610src = File.join(dir, "v610_slice.rb")
  v610bin = File.join(dir, "v610_slice")
  File.write(v610src, v610_fixture)
  v610trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v610src, "-o", v610bin, err: [:child, :out]], &:read)
  v610_all_lir = %w[v610_bit_ops v610_shift_ops v610_arith_ord v610_poly_case_int v610_poly_case_loop].all? do |m|
    v610trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v610_all_lir=#{v610_all_lir}"
  v610out = IO.popen([v610bin], &:read)
  v610gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v610bin], &:read)
  puts "v610_gc2_match=#{v610out == v610gc2}"
  puts v610out

  # v6.10 negative guards: private user binop, optional-param user binop, non-Bool ord return,
  # Hash subclass defining +, Class-vs-Class ordering returning nil, Class-vs-Int TypeError,
  # and reopened Integer#=== declining LIR_POLY_CASE_INT.
  v610_guard_fixture = <<~'RUBY'
    class V610PrivPlus
      private
      def +(o) = 999
    end

    class V610OptPlus
      def +(a, b = 10) = a + b
    end

    class V610NonBoolLt
      def <(o) = 42
    end

    class V610AddHash < Hash
      def +(o) = [:hadd, size, o]
    end

    def v610_g_priv_plus(a, b) = (a + b)
    def v610_g_opt_plus(a, b) = (a + b)
    def v610_g_nonbool_lt(a, b) = (a < b)
    def v610_g_cls_ord(a, b) = (a < b)

    _keep_priv = V610PrivPlus.new
    hh = V610AddHash.new
    hh[:a] = 1
    cls_e = begin; v610_g_cls_ord(String, 1); rescue TypeError; :te; end
    p [:v610_guard, v610_g_priv_plus(2, 3), v610_g_opt_plus(V610OptPlus.new, 5), v610_g_opt_plus(2, 3),
       v610_g_priv_plus(hh, 7),
       v610_g_nonbool_lt(1, 2), v610_g_nonbool_lt(V610NonBoolLt.new, 1),
       v610_g_cls_ord(String, Object), v610_g_cls_ord(String, Integer), cls_e]
  RUBY
  v610gsrc = File.join(dir, "v610_guard.rb")
  v610gbin = File.join(dir, "v610_guard")
  File.write(v610gsrc, v610_guard_fixture)
  v610gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v610gsrc, "-o", v610gbin, err: [:child, :out]], &:read)
  v610_guards_ok = %w[v610_g_priv_plus v610_g_opt_plus v610_g_nonbool_lt v610_g_cls_ord].all? do |m|
    v610gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v610_guards_ok=#{v610_guards_ok}"
  v610gout = IO.popen([v610gbin], &:read)
  v610ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v610gbin], &:read)
  puts "v610_guard_gc2_match=#{v610gout == v610ggc2}"
  puts v610gout

  v610_case_guard_fixture = <<~'RUBY'
    class V610NonBoolEq
      def ==(o) = (o == 1 ? 42 : nil)
    end
    def v610_g_case_nonbool_eq(x)
      case x
      when 1 then :one
      else :other
      end
    end
    p [:v610_case_eq, v610_g_case_nonbool_eq(1), v610_g_case_nonbool_eq(V610NonBoolEq.new), v610_g_case_nonbool_eq("x")]
  RUBY
  v610csrc = File.join(dir, "v610_case_guard.rb")
  v610cbin = File.join(dir, "v610_case_guard")
  File.write(v610csrc, v610_case_guard_fixture)
  v610ctrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v610csrc, "-o", v610cbin, err: [:child, :out]], &:read)
  v610_eqq_src = File.join(dir, "v610_eqq_guard.rb")
  v610_eqq_c = File.join(dir, "v610_eqq_guard.c")
  File.write(v610_eqq_src, "class Integer; def ===(o) = (o == self + 1); end\ndef v610_g_case_eqq(x); case x; when 1 then :one; else :other; end; end\np v610_g_case_eqq(2)\n")
  v610_eqq_trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v610_eqq_src, "-o", v610_eqq_c, err: [:child, :out]], &:read)
  puts "v610_case_guard_declined=#{v610ctrace.lines.any? { |l| l.include?("method v610_g_case_nonbool_eq ") && l.include?("backend=legacy") } && v610_eqq_trace.lines.any? { |l| l.include?("method v610_g_case_eqq ") && l.include?("backend=legacy") }}"
  v610cout = IO.popen([v610cbin], &:read)
  v610cgc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v610cbin], &:read)
  puts "v610_case_guard_gc2_match=#{v610cout == v610cgc2}"
  puts v610cout

  # v6.10 adversarial-review guards: runtime-guarded prepend on binop & Comparable#== with optional <=> param
  v610_rev_guard_fixture = <<~'RUBY'
    module V610LateMod
      def +(o) = 999
    end
    class V610LateCls
      def +(o) = 1
    end
    def v610_r_late_plus(a, b) = (a + b)

    class V610Cmp
      include Comparable
      attr_reader :x
      def initialize(x) = (@x = x)
      def <=>(o) = (o.is_a?(V610Cmp) ? @x <=> o.x : @x <=> o)
    end
    def v610_r_cmp_eq(a, b) = (a == b)
    def v610_r_cmp_case(x)
      case x
      when 5 then :hit
      else :miss
      end
    end

    c = V610LateCls.new
    r1 = v610_r_late_plus(c, 1)
    V610LateCls.prepend(V610LateMod)
    r2 = v610_r_late_plus(c, 1)
    p [:v610_rev_guard, r1, r2, v610_r_late_plus(2, 3),
       v610_r_cmp_eq(V610Cmp.new(5), V610Cmp.new(5)), v610_r_cmp_eq(V610Cmp.new(5), 5), v610_r_cmp_eq(1, 2),
       v610_r_cmp_case(V610Cmp.new(5)), v610_r_cmp_case(5)]
  RUBY
  v610rsrc = File.join(dir, "v610_rev_guard.rb")
  v610rbin = File.join(dir, "v610_rev_guard")
  File.write(v610rsrc, v610_rev_guard_fixture)
  v610rtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v610rsrc, "-o", v610rbin, err: [:child, :out]], &:read)
  v610_rev_guards_ok = %w[v610_r_late_plus v610_r_cmp_eq v610_r_cmp_case].all? do |m|
    v610rtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v610_rev_guards_ok=#{v610_rev_guards_ok}"
  v610rout = IO.popen([v610rbin], &:read)
  v610rgc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v610rbin], &:read)
  puts "v610_rev_guard_gc2_match=#{v610rout == v610rgc2}"
  puts v610rout

  # v6.11: direct keyword + defaulted keyword calls, TY_BOOL &/|/^ (+ opw),
  # constant integer-range + integer-literal case (scalar/opt/boxed), and
  # condition-position Class-ord handling.
  v611_fixture = <<~'RUBY'
    class V611Flags
      attr_accessor :f
      def initialize(f = 0)
        @f = f
      end
      def flag_z = (@f & 0x80) != 0
      def flag_n = (@f & 0x40) != 0
      def update(z: flag_z, n: flag_n, h: false, c: true)
        v = 0
        v |= 0x80 if z
        v |= 0x40 if n
        v |= 0x20 if h
        v |= 0x10 if c
        @f = v
      end
      def apply_rlca(cycles:)
        update(z: false, n: false, h: false, c: true)
        cycles
      end
      def apply_keep_zn
        update(h: true, c: false)
      end
      def log_kw(a, b = (log_step(:def_b); 10), x: (log_step(:def_x); 100), y: (log_step(:def_y); 200))
        @log << [:body, a, b, x, y]
        a + b + x + y
      end
      def set_log(l) = (@log = l)
      def log_step(tag) = (@log << tag)
    end

    def v611_kw_order(fl, log)
      fl.set_log(log)
      fl.log_kw((log << :pos0; 1), y: (log << :kw_y; 20))
    end

    def v611_kw_nil_recv(flag, log)
      fl = flag ? V611Flags.new(0x80) : nil
      fl.update(c: (log << :arg_c; false))
    end

    class V611BoolBox
      def initialize(v) = (@v = v)
      def ops(a, b)
        r = [a & b, a | b, a ^ b]
        @v &= a
        @v |= b
        @v ^= a
        [r, @v]
      end
    end

    def v611_case_int_rng(x)
      case x
      when 3 then :exact3
      when 0..5 then :r0_5
      when 10...15 then :r10_15
      when -5..-1 then :neg
      when 20 then :twenty
      when 30, 31 then :thirty
      else :miss
      end
    end

    def v611_case_opt_rng(arr, i)
      case arr[i]
      when 0..5 then :r
      when 20 then :i
      else :miss
      end
    end

    def v611_case_poly_rng(x)
      case x
      when 0..5 then :r0_5
      when 10...15 then :r10_15
      when 20 then :twenty
      else :miss
      end
    end

    def v611_cond_ord(a, b)
      if a < b
        :lt
      else
        :ge
      end
    end

    def v611_val_ord(a, b)
      a < b
    end

    def v611_assign_in_cond(a, b)
      if (r = (a < b))
        [:t, r]
      else
        [:f, r]
      end
    end

    # Ensure Class values are live in boxed slots.
    cls_bag = [String, Integer, Object, 1]

    fl = V611Flags.new(0xc0)
    p [:v611_kw1, fl.apply_keep_zn, fl.f, fl.apply_rlca(cycles: 4), fl.f]
    klog = []
    p [:v611_kw2, v611_kw_order(fl, klog), klog]
    nlog = []
    nerr = begin; v611_kw_nil_recv(false, nlog); rescue NoMethodError => e; e.name; end
    p [:v611_kw_nil, v611_kw_nil_recv(true, []), nerr, nlog]

    bb = V611BoolBox.new(true)
    p [:v611_bool, bb.ops(true, false), bb.ops(false, true), bb.ops(true, true), bb.ops(false, false)]

    p [:v611_crng_i, v611_case_int_rng(3), v611_case_int_rng(0), v611_case_int_rng(5),
       v611_case_int_rng(10), v611_case_int_rng(14), v611_case_int_rng(15),
       v611_case_int_rng(-3), v611_case_int_rng(20), v611_case_int_rng(31), v611_case_int_rng(99)]
    p [:v611_crng_o, v611_case_opt_rng([2, 20, 99], 0), v611_case_opt_rng([2, 20, 99], 1),
       v611_case_opt_rng([2, 20, 99], 2), v611_case_opt_rng([2, 20, 99], 99)]
    p [:v611_crng_p, v611_case_poly_rng(2), v611_case_poly_rng(2.5), v611_case_poly_rng(14.9),
       v611_case_poly_rng(15.0), v611_case_poly_rng(20), v611_case_poly_rng(20.0),
       v611_case_poly_rng(nil), v611_case_poly_rng("x")]

    te = begin; v611_cond_ord(cls_bag[0], cls_bag[3]); rescue TypeError; :te; end
    p [:v611_ord, v611_cond_ord(1, 2), v611_cond_ord(3, 2),
       v611_cond_ord(cls_bag[0], cls_bag[2]), v611_cond_ord(cls_bag[0], cls_bag[1]), te,
       v611_val_ord(String, Object), v611_val_ord(String, Integer),
       v611_assign_in_cond(String, Object), v611_assign_in_cond(String, Integer)]
  RUBY
  v611src = File.join(dir, "v611_slice.rb")
  v611bin = File.join(dir, "v611_slice")
  File.write(v611src, v611_fixture)
  v611trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v611src, "-o", v611bin, err: [:child, :out]], &:read)
  v611_all_lir = %w[update apply_rlca apply_keep_zn v611_kw_order v611_kw_nil_recv
                    ops v611_case_int_rng v611_case_opt_rng v611_case_poly_rng v611_cond_ord].all? do |m|
    v611trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end && %w[v611_val_ord v611_assign_in_cond].all? do |m|
    v611trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v611_all_lir=#{v611_all_lir}"
  v611out = IO.popen([v611bin], &:read)
  v611gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v611bin], &:read)
  puts "v611_gc2_match=#{v611out == v611gc2}"
  puts v611out

  # v6.11 negative guards: dep keyword default, **kwrest/splat, reopened TrueClass#&, reopened Range#===
  v611_guard_fixture = <<~'RUBY'
    class TrueClass
      def &(o) = :custom_and
    end
    def v611_g_dep_kw(a:, b: a + 1) = a * 10 + b
    def v611_g_call_dep(x) = v611_g_dep_kw(a: x)
    def v611_g_kwrest(a: 1, **kw) = [a, kw[:b]]
    def v611_g_call_kwrest = v611_g_kwrest(a: 2, b: 9)
    def v611_g_bool_and(a, b) = (a & b)
    class V611SelfDef
      def self.baz(x: self) = x
      def self.check(x: is_a?(V611SelfDef)) = x
      def run_baz = V611SelfDef.baz
      def run_check = V611SelfDef.check
    end
    p [:v611_guard, v611_g_call_dep(4), v611_g_call_kwrest,
       v611_g_bool_and(true, false), v611_g_bool_and(false, true),
       V611SelfDef.baz(x: 1), V611SelfDef.new.run_baz == V611SelfDef,
       V611SelfDef.check(x: true), V611SelfDef.new.run_check]
  RUBY
  v611gsrc = File.join(dir, "v611_guard.rb")
  v611gbin = File.join(dir, "v611_guard")
  File.write(v611gsrc, v611_guard_fixture)
  v611gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v611gsrc, "-o", v611gbin, err: [:child, :out]], &:read)
  v611rsrc = File.join(dir, "v611_rng_guard.rb")
  v611rc = File.join(dir, "v611_rng_guard.c")
  File.write(v611rsrc, "class Range; def ===(o) = (o == first + 100); end\ndef v611_g_rng_case(x); case x; when 1..5 then :hit; else :miss; end; end\np v611_g_rng_case(101)\n")
  v611rtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v611rsrc, "-o", v611rc, err: [:child, :out]], &:read)
  v611_guards_ok = %w[v611_g_call_dep v611_g_call_kwrest v611_g_bool_and run_baz run_check].all? do |m|
    v611gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end && v611rtrace.lines.any? { |l| l.include?("method v611_g_rng_case ") && l.include?("backend=legacy") }
  puts "v611_guards_ok=#{v611_guards_ok}"
  v611gout = IO.popen([v611gbin], &:read)
  v611ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v611gbin], &:read)
  puts "v611_guard_gc2_match=#{v611gout == v611ggc2}"
  puts v611gout

  # v6.12: cplan_hash_no_default_block (frozen literal Hash consts + literals),
  # precise cplan_node_may_be_class_val (arith/bitwise, ivars, locals),
  # BP_POLY_TILDE, class-val-guarded cplan_poly_index, and checked RK_BOXED
  # indices on typed Array#[] / Array#[]=.
  v612_fixture = <<~'RUBY'
    V612_FROZEN_H = { a: 10, b: 20 }.freeze
    V612_MUT_H = { a: 1 }

    class V612SetLike
      def self.[](*args) = args.size + 100
      def >(other) = true
      def &(other) = self
    end

    V612Data = Data.define(:v)

    class V612Regs
      attr_reader :a, :f
      def initialize
        @a = 0x15
        @f = 0x80
      end
      def a=(v)
        @a = v & 0xff
      end
      def f=(v)
        @f = v & 0xf0
      end
    end

    def v612_hash_frozen(k) = V612_FROZEN_H[k]
    def v612_hash_lit(k) = { "a" => 3, "b" => 4 }[k]
    def v612_hash_mut(k) = V612_MUT_H[k]

    def v612_sub_flags(reg, x)
      av = reg.a
      hflag = (x & 0x0f) > (av & 0x0f)
      cflag = x > av
      av -= x
      reg.a = av
      [hflag, cflag, reg.a]
    end

    def v612_flag_z(reg) = (reg.f[7] == 1)
    def v612_cls_aref(c, i) = c[i]
    def v612_poly_tilde(x) = ~x

    def v612_iarr_get(flag, idx)
      a = [10, 20, 30] if flag
      a[idx]
    end
    def v612_parr_get(a, idx) = a[idx]
    def v612_iarr_set(a, idx, v)
      a[idx] = v
      a
    end
    def v612_iarr_set_nil(flag, idx, v)
      a = [1, 2, 3] if flag
      a[idx] = v
      a
    end
    def v612_parr_set(a, idx, v)
      a[idx] = v
      a
    end

    # Force Hash default_proc globally, Class values live, Data/SetLike live.
    dh = Hash.new { |h, k| k == :x ? 77 : 88 }
    V612_MUT_H.default_proc = proc { |h, k| 99 }
    _sl = V612SetLike.new
    _cls_bag = [V612SetLike, Array, String, Integer, V612Data, 1]

    p [:v612_h, dh[:x], v612_hash_frozen(:a), v612_hash_frozen(:z),
       v612_hash_lit("b"), v612_hash_lit("z"), v612_hash_mut(:a), v612_hash_mut(:z)]

    reg = V612Regs.new
    p [:v612_sub, v612_sub_flags(reg, [0x09, "x"][0]), v612_sub_flags(reg, [0x0f, "x"][0])]
    p [:v612_fz, v612_flag_z(reg), (reg.f = [0x00, "x"][0]; v612_flag_z(reg)),
       v612_cls_aref(_cls_bag[0], 7), v612_cls_aref(_cls_bag[1], 7)]

    ti_err1 = begin; v612_poly_tilde([nil, 1][0]); rescue NoMethodError; :nme; end
    ti_err2 = begin; v612_poly_tilde(["abc", 1][0]); rescue NoMethodError; :nme; end
    p [:v612_tilde, v612_poly_tilde([5, "x"][0]), v612_poly_tilde([1 << 70, "x"][0]), ti_err1, ti_err2]

    pa = ["aa", "bb", "cc"]
    boxed_idxs = [1, -1, 1.9, 99, nil, "bad", 1 << 70]
    e_g_nil = begin; v612_iarr_get(false, boxed_idxs[5]); rescue NoMethodError; :nme; rescue TypeError; :te; end
    e_g_str = begin; v612_iarr_get(true, boxed_idxs[5]); rescue TypeError; :te; end
    e_g_nidx = begin; v612_iarr_get(true, boxed_idxs[4]); rescue TypeError; :te; end
    e_g_big = begin; v612_iarr_get(true, boxed_idxs[6]); rescue RangeError; :re; end
    p [:v612_aget, v612_iarr_get(true, boxed_idxs[0]), v612_iarr_get(true, boxed_idxs[1]),
       v612_iarr_get(true, boxed_idxs[2]), v612_iarr_get(true, boxed_idxs[3]),
       v612_parr_get(pa, boxed_idxs[1]),
       e_g_nil, e_g_str, e_g_nidx, e_g_big]

    ia2 = [1, 2, 3]
    pa2 = ["x", "y", "z"]
    e_s_nil = begin; v612_iarr_set_nil(false, boxed_idxs[5], 9); rescue NoMethodError; :nme; rescue TypeError; :te; end
    e_s_frz = begin; v612_iarr_set([1, 2].freeze, boxed_idxs[5], 9); rescue FrozenError; :fe; rescue TypeError; :te; end
    e_s_str = begin; v612_iarr_set(ia2, boxed_idxs[5], 9); rescue TypeError; :te; end
    res_ia = v612_iarr_set(ia2, boxed_idxs[0], 42)
    v612_parr_set(pa2, boxed_idxs[2], "ZZ")
    p [:v612_aset, res_ia, pa2, e_s_nil, e_s_frz, e_s_str]
  RUBY
  v612src = File.join(dir, "v612_slice.rb")
  v612bin = File.join(dir, "v612_slice")
  File.write(v612src, v612_fixture)
  v612trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v612src, "-o", v612bin, err: [:child, :out]], &:read)
  v612_all_lir = %w[v612_hash_frozen v612_hash_lit v612_sub_flags v612_flag_z
                    v612_poly_tilde v612_iarr_get v612_parr_get v612_iarr_set v612_iarr_set_nil v612_parr_set].all? do |m|
    v612trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end && %w[v612_hash_mut v612_cls_aref].all? do |m|
    v612trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v612_all_lir=#{v612_all_lir}"
  v612out = IO.popen([v612bin], &:read)
  v612gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v612bin], &:read)
  puts "v612_gc2_match=#{v612out == v612gc2}"
  puts v612out

  # v6.12 custom #to_int on typed Array#[] and Array#[]= under GC stress 2.
  v612_toint_fixture = <<~'RUBY'
    class V612ToInt
      def initialize(v) = (@v = v)
      def to_int
        _s = "alloc_" + @v.to_s
        @v
      end
    end
    def v612_ti_get(a, idx) = a[idx]
    def v612_ti_set(a, idx, v)
      a[idx] = v
      a
    end
    ia = [10, 20, 30]
    idxs = [V612ToInt.new(2), 0]
    p [:v612_toint, v612_ti_get(ia, idxs[0]), v612_ti_set(ia, idxs[0], 99)]
  RUBY
  v612tsrc = File.join(dir, "v612_toint.rb")
  v612tbin = File.join(dir, "v612_toint")
  File.write(v612tsrc, v612_toint_fixture)
  v612ttrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v612tsrc, "-o", v612tbin, err: [:child, :out]], &:read)
  v612_toint_lir = %w[v612_ti_get v612_ti_set].all? do |m|
    v612ttrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v612_toint_lir=#{v612_toint_lir}"
  v612tout = IO.popen([v612tbin], &:read)
  v612tgc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v612tbin], &:read)
  puts "v612_toint_gc2_match=#{v612tout == v612tgc2}"
  puts v612tout

  # v6.12 negative guards: boxed Range index on typed Array, user op returning Class,
  # and instantiated Struct in boxed [].
  v612_guard_fixture = <<~'RUBY'
    V612St = Struct.new(:x)
    class V612RetCls
      def &(o) = Object
    end
    class V612RetCls2
      def &(o) = String
    end
    def v612_g_range_get(a, idx) = a[idx]
    def v612_g_range_set(a, idx, v)
      a[idx] = v
      a
    end
    def v612_g_cls_and(a, b) = ((a & 1) > (b & 1))
    def v612_g_struct_idx(s) = s[0]

    idxs = [0..1, 1]
    a_r = [10, 20, 30]
    a_s = [1, 2, 3, 4]
    st_bag = [V612St.new(77), [10]]
    rc_bag = [V612RetCls.new, V612RetCls2.new, 5]
    p [:v612_guard, v612_g_range_get(a_r, idxs[0]), v612_g_range_get(a_r, idxs[1]),
       v612_g_range_set(a_s, idxs[0], 99),
       v612_g_cls_and(rc_bag[0], rc_bag[1]), v612_g_cls_and(rc_bag[2], 2),
       v612_g_struct_idx(st_bag[0]), v612_g_struct_idx(st_bag[1])]
  RUBY
  v612gsrc = File.join(dir, "v612_guard.rb")
  v612gbin = File.join(dir, "v612_guard")
  File.write(v612gsrc, v612_guard_fixture)
  v612gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v612gsrc, "-o", v612gbin, err: [:child, :out]], &:read)
  v612_guards_ok = %w[v612_g_range_get v612_g_range_set v612_g_cls_and v612_g_struct_idx].all? do |m|
    v612gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v612_guards_ok=#{v612_guards_ok}"
  v612gout = IO.popen([v612gbin], &:read)
  v612ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v612gbin], &:read)
  puts "v612_guard_gc2_match=#{v612gout == v612ggc2}"
  puts v612gout

  # v6.12 adversarial review regression guards (B1, B2, B3, B4, B5, B6).
  v612_rev_fixture = <<~'RUBY'
    class V612AttrBox
      attr_accessor :v
      def initialize = (@v = 1)
    end
    class V612AliasUndef
      attr_accessor :u
      alias set_u u=
      undef u=
      def initialize = (@u = 1)
      def idx(i) = @u[i]
    end
    class NilClass
      def v612_nilf = Array
    end
    class V612NilReg
      attr_reader :v612_nilf
      def initialize = (@v612_nilf = 1)
    end
    def v612_r_attr_idx(b, i) = b.v[i]
    def v612_r_arr_cls(x, i) = x[i]
    def v612_r_def_local(a = (x = Array; 1))
      x[7]
    end
    def v612_r_nil_attr(flag)
      r = flag ? V612NilReg.new : nil
      r.v612_nilf[7]
    end

    b1 = V612AttrBox.new
    b1.v = Array
    au = V612AliasUndef.new
    au.set_u(Array)
    bag = [Array, [10, 20]]
    p [:v612_rev, v612_r_attr_idx(b1, 7), au.idx(7),
       v612_r_arr_cls(bag[0], 7), v612_r_arr_cls(bag[1], 1),
       v612_r_def_local, v612_r_nil_attr(false)]
  RUBY
  v612rsrc = File.join(dir, "v612_rev.rb")
  v612rbin = File.join(dir, "v612_rev")
  File.write(v612rsrc, v612_rev_fixture)
  v612rtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v612rsrc, "-o", v612rbin, err: [:child, :out]], &:read)

  # Compile-only decline checks for B3 (top-level public def ~/[]) and B6 (&blk shadowed by block param).
  v612_rev_c_fixture = <<~'RUBY'
    V612_SHAD_H = { a: 1 }.freeze
    def ~; :top_tilde; end
    public :~
    def [](x); [:top, x]; end
    public :[]
    def v612_r_top_tilde(x) = ~x
    def v612_r_top_idx(r, i) = r[i]
    def v612_r_shad_call(sym, &blk)
      [sym].each { |blk| blk.to_proc.call(Object, :V612_SHAD_H, Hash.new { 99 }) }
    end
    def v612_r_shad_get(k) = V612_SHAD_H[k]
    _dh = Hash.new { 0 }
    v612_r_shad_call(:const_set) {}
    p [v612_r_top_tilde([nil, 1][0]), v612_r_top_idx([nil, [10]][0], 5), v612_r_shad_get(:z)]
  RUBY
  v612rcsrc = File.join(dir, "v612_rev_c.rb")
  v612rcc = File.join(dir, "v612_rev_c.c")
  File.write(v612rcsrc, v612_rev_c_fixture)
  v612rctrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v612rcsrc, "-o", v612rcc, err: [:child, :out]], &:read)

  # In v6.20, class-valued boxed `[]` (Array.[]) lowers natively in v612_r_attr_idx,
  # idx, and v612_r_arr_cls; keep the runtime behavioral check for all of v612_rev
  # and the legacy-decline check for top-level def ~/[] and shadowed &blk.
  v612_rev_guards_ok = %w[v612_r_attr_idx idx v612_r_arr_cls].all? do |m|
    v612rtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end && %w[v612_r_top_tilde v612_r_top_idx v612_r_shad_get].all? do |m|
    v612rctrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v612_rev_guards_ok=#{v612_rev_guards_ok}"
  v612rout = IO.popen([v612rbin], &:read)
  v612rgc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v612rbin], &:read)
  puts "v612_rev_gc2_match=#{v612rout == v612rgc2}"
  puts v612rout

  # v6.13: required-file/class frozen Hash constants (cplan_hash_no_default_block),
  # fresh typed-Array -> PolyArray widening (LIR_ARRAY_WIDEN via repr_array_widen_fn),
  # boxed interpolation with user to_s (cplan_boxed_display_plain),
  # 2-arg Hash#fetch via CFG (BP_HASH_FETCH), Array#min/max (BP_ARR_MIN/MAX),
  # Array#include?/member? (BP_ARR_INCLUDE), and Range#include?/member? (BP_RANGE_INCLUDE).
  v613_req_fixture = <<~'RUBY'
    # frozen_string_literal: true
    module V613Mod
      class Reg
        MODES = { hblank: 0, vblank: 1, oam: 2, draw: 3 }.freeze
        def mode_of(k) = MODES[k]
      end
    end
  RUBY
  File.write(File.join(dir, "v613_req.rb"), v613_req_fixture)

  v613_fixture = <<~'RUBY'
    # frozen_string_literal: true
    require_relative "v613_req"

    class V613QueueLike
      def freeze = raise(TypeError, "cannot freeze")
    end

    class V613UserStr
      def initialize(tag) = (@tag = tag)
      def to_s = "U(#{@tag})"
    end

    class V613Ram
      attr_reader :ia, :fa, :sa, :na
      def initialize(n, flag)
        @ia = Array.new(n, 0)
        @ia << "mix"
        @fa = Array.new(2, 1.5)
        @fa << :ok
        @sa = Array.new(2, "z")
        @sa << 9
        if flag
          @na = Array.new(2, 7)
        else
          @na = nil
        end
        @na << :end if @na
      end
      def widen_ident
        a = (@ia = Array.new(2, 5))
        a << "x"
        a
      end
    end

    class V613AttrRam
      attr_accessor :pa
      def initialize = (@pa = ["init", 1])
    end

    def v613_widen_attr(r)
      r.pa = Array.new(2, 6)
    end
    def v613_widen_local(n)
      x = Array.new(n, 4)
      x << "s"
      x
    end
    def v613_widen_ret(flag)
      return Array.new(2, 3) if flag
      Array.new(1, 0)
    end

    def v613_interp(x) = "val=#{x}!"

    class V613FetchOpt
      def initialize(k)
        @k = k if k
      end
      def lookup(h, d) = h.fetch(@k, d)
    end

    def v613_fetch_int(h, k, d) = h.fetch(k, d)
    def v613_fetch_sym(h, k, d) = h.fetch(k, d)
    def v613_fetch_dproc(h, k, d) = h.fetch(k, d)
    def v613_fetch_eager(h, k, log)
      h.fetch(k, (log << :eval; 99))
    end
    def v613_fetch_nil_recv(flag, log)
      h = { 1 => 10 } if flag
      h.fetch(1, (log << :d; 0))
    end

    def v613_arr_minmax_int(a) = [a.min, a.max]
    def v613_arr_minmax_flt(a) = [a.min, a.max]
    def v613_arr_minmax_str(a) = [a.min, a.max]
    def v613_arr_minmax_poly(x) = [[1023, x].min, [8, x].max]
    def v613_arr_minmax_lit_nil(flag)
      v = flag ? 1 : nil
      [1, v].max
    end
    def v613_arr_minmax_var_nil(a) = a.max

    def v613_arr_inc_int(a, x) = a.include?(x)
    def v613_arr_inc_int_box(a, x) = a.include?(x)
    def v613_arr_inc_flt(a, x) = a.include?(x)
    def v613_arr_inc_str(a, x) = a.include?(x)
    def v613_arr_inc_poly(a, x) = a.include?(x)
    def v613_arr_mem_nil(flag, x)
      a = [1, 2] if flag
      a.member?(x)
    end

    def v613_rng_inc_int(lo, hi, x) = (lo..hi).include?(x)
    def v613_rng_inc_excl(lo, hi, x) = (lo...hi).member?(x)
    def v613_rng_inc_box(lo, hi, x) = (lo..hi).include?(x)

    _dh = Hash.new { 777 }
    _q = V613QueueLike.new

    r = V613Mod::Reg.new
    p [:v613_const, r.mode_of(:oam), r.mode_of(:miss)]

    r1 = V613Ram.new(2, true)
    r2 = V613Ram.new(1, false)
    wi = r1.widen_ident
    ar = V613AttrRam.new
    wa = v613_widen_attr(ar)
    wr = v613_widen_ret(true)
    wr << "s"
    p [:v613_widen, r1.ia, r1.fa, r1.sa, r1.na, r2.na, [wi.equal?(r1.ia), wi],
       [wa.equal?(ar.pa), wa], v613_widen_local(2), wr, v613_widen_ret(false)]

    vals = [42, "hi", nil, :sym, V613UserStr.new(7)]
    p [:v613_interp, vals.map { |v| v613_interp(v) }]

    hi = { 1 => 10, 2 => nil }
    hs = { a: 1, b: nil }
    hd = Hash.new { 777 }
    hd[:a] = 5
    log1 = []
    log2 = []
    f_nil_err = begin; v613_fetch_nil_recv(false, log2); rescue NoMethodError => e; e.name; end
    p [:v613_fetch,
       v613_fetch_int(hi, 1, 99), v613_fetch_int(hi, 2, 99), v613_fetch_int(hi, 3, 99),
       v613_fetch_sym(hs, :a, 88), v613_fetch_sym(hs, :b, 88), v613_fetch_sym(hs, :c, 88),
       v613_fetch_dproc(hd, :a, 42), v613_fetch_dproc(hd, :z, 42),
       V613FetchOpt.new(1).lookup(hi, 55), V613FetchOpt.new(nil).lookup(hi, 55),
       v613_fetch_eager(hi, 1, log1), log1, f_nil_err, log2]

    e_lit = begin; v613_arr_minmax_lit_nil(false); rescue ArgumentError => e; e.message; end
    a_nil = [1, nil]
    e_var = begin; v613_arr_minmax_var_nil(a_nil); rescue ArgumentError => e; e.message; end
    p [:v613_minmax,
       v613_arr_minmax_int([3, 1, 2]), v613_arr_minmax_int([]),
       v613_arr_minmax_flt([2.5, 0.5, 1.5]), v613_arr_minmax_flt([]),
       v613_arr_minmax_str(["b", "a", "c"]), v613_arr_minmax_str([]),
       v613_arr_minmax_poly([500, 1200][0]), v613_arr_minmax_poly([500, 1200][1]),
       e_lit, e_var]

    bxs = [2, 2.0, "2", nil]
    m_err = begin; v613_arr_mem_nil(false, 1); rescue NoMethodError => e; e.name; end
    p [:v613_ainc,
       v613_arr_inc_int([1, 2, 3], 2), v613_arr_inc_int([1, 2, 3], 4),
       bxs.map { |x| v613_arr_inc_int_box([1, 2, 3], x) },
       v613_arr_inc_flt([1.0, 2.5], 2.5), v613_arr_inc_flt([1.0, 2.5], 3.0),
       v613_arr_inc_str(["a", "b"], "b"), v613_arr_inc_str(["a", "b"], "c"),
       v613_arr_inc_poly([1, "a", :s], :s), v613_arr_inc_poly([1, "a", :s], :z),
       v613_arr_mem_nil(true, 2), m_err]

    rbxs = [3, 2.5, 5.5, "3", nil]
    p [:v613_rinc,
       v613_rng_inc_int(1, 5, 3), v613_rng_inc_int(1, 5, 5), v613_rng_inc_int(1, 5, 6),
       v613_rng_inc_excl(1, 5, 4), v613_rng_inc_excl(1, 5, 5),
       rbxs.map { |x| v613_rng_inc_box(1, 5, x) }]
  RUBY
  v613src = File.join(dir, "v613_slice.rb")
  v613bin = File.join(dir, "v613_slice")
  File.write(v613src, v613_fixture)
  v613trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v613src, "-o", v613bin, err: [:child, :out]], &:read)
  v613_all_lir = %w[mode_of widen_ident v613_widen_attr v613_widen_local v613_widen_ret v613_interp lookup
                    v613_fetch_int v613_fetch_sym v613_fetch_dproc v613_fetch_eager v613_fetch_nil_recv
                    v613_arr_minmax_int v613_arr_minmax_flt v613_arr_minmax_str
                    v613_arr_minmax_poly v613_arr_minmax_lit_nil v613_arr_minmax_var_nil
                    v613_arr_inc_int v613_arr_inc_int_box v613_arr_inc_flt
                    v613_arr_inc_str v613_arr_inc_poly v613_arr_mem_nil
                    v613_rng_inc_int v613_rng_inc_excl v613_rng_inc_box].all? do |m|
    v613trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end && v613trace.lines.any? { |l| l.include?("entry=sp_V613Ram_initialize ") && l.include?("backend=lir") }
  puts "v613_all_lir=#{v613_all_lir}"
  v613out = IO.popen([v613bin], &:read)
  v613gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v613bin], &:read)
  puts "v613_gc2_match=#{v613out == v613gc2}"
  puts v613out

  # v6.13 negative guards: reopened Hash#freeze, second ConstantPathWriteNode,
  # ConstantPathOrWriteNode, non-fresh aliased Array widen, reopened Integer#to_s/==/<=>.
  v613_guard_fixture = <<~'RUBY'
    module V613G
      H1 = { a: 1 }.freeze
      H2 = { a: 1 }.freeze
    end
    V613G::H1 = Hash.new { 91 }
    V613G::H2 ||= Hash.new { 92 }

    class V613AliasArr
      attr_reader :pa
      def initialize
        @pa = ["init"]
      end
      def store_aliased(x)
        @pa = x
        @pa
      end
    end

    def v613_g_h1(k) = V613G::H1[k]
    def v613_g_h2(k) = V613G::H2[k]

    _dh = Hash.new { 0 }
    aa = V613AliasArr.new
    src = [1, 2]
    aa.store_aliased(src)
    src << "y"
    p [:v613_guard, v613_g_h1(:miss), v613_g_h2(:a), src.equal?(aa.pa), aa.pa]
  RUBY
  v613gsrc = File.join(dir, "v613_guard.rb")
  v613gbin = File.join(dir, "v613_guard")
  File.write(v613gsrc, v613_guard_fixture)
  v613gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v613gsrc, "-o", v613gbin, err: [:child, :out]], &:read)

  v613_guard_c_fixture = <<~'RUBY'
    class Hash
      def freeze = self
    end
    class Integer
      def to_s = "I"
      def ==(o) = true
      def <=>(o) = 0
    end
    V613_FZH = { a: 1 }.freeze
    def v613_gc_fzh(k) = V613_FZH[k]
    def v613_gc_interp(x) = "v=#{x}"
    def v613_gc_ainc(a, x) = a.include?(x)
    def v613_gc_amin(a) = a.min
    def v613_gc_rinc(x) = (1..5).include?(x)
    _dh = Hash.new { 0 }
    p [v613_gc_fzh(:a), v613_gc_interp([1, "a"][0]), v613_gc_ainc([1, 2], 1),
       v613_gc_amin([1, 2]), v613_gc_rinc(3)]
  RUBY
  v613gcsrc = File.join(dir, "v613_guard_c.rb")
  v613gcc = File.join(dir, "v613_guard_c.c")
  File.write(v613gcsrc, v613_guard_c_fixture)
  v613gctrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v613gcsrc, "-o", v613gcc, err: [:child, :out]], &:read)

  v613_guards_ok = %w[v613_g_h1 v613_g_h2].all? do |m|
    v613gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end && %w[v613_gc_fzh v613_gc_interp v613_gc_ainc v613_gc_amin v613_gc_rinc].all? do |m|
    v613gctrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v613_guards_ok=#{v613_guards_ok}"
  v613gout = IO.popen([v613gbin], &:read)
  v613ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v613gbin], &:read)
  puts "v613_guard_gc2_match=#{v613gout == v613ggc2}"
  puts v613gout

  # v6.13 review regression guards: B1 (redefined def to_s site-specific arm),
  # B2 (PolyPolyHash#fetch with stateful #hash/#eql?), B3 (Enumerable#freeze).
  v613_rev_fixture = <<~'RUBY'
    class V613RedefStr
      def to_s = "v1"
    end
    def v613_r_redef_interp(x) = "got=#{x}"
    r_v1 = v613_r_redef_interp([V613RedefStr.new, 1][0])
    class V613RedefStr
      def to_s = "v2"
    end
    r_v2 = v613_r_redef_interp([V613RedefStr.new, 1][0])

    module Enumerable
      def freeze = Hash.new { 99 }
    end
    V613_EFH = { a: 1 }.freeze
    def v613_r_enum_freeze(k) = V613_EFH[k]

    p [:v613_rev, r_v1, r_v2, v613_r_enum_freeze(:miss)]
  RUBY
  v613rsrc = File.join(dir, "v613_rev.rb")
  v613rbin = File.join(dir, "v613_rev")
  File.write(v613rsrc, v613_rev_fixture)
  v613rtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v613rsrc, "-o", v613rbin, err: [:child, :out]], &:read)

  # Compile-only decline check for B2 (PolyPolyHash#fetch with user #hash/#eql?;
  # legacy Spinel's own emit_hash_fetch_default_tail also double-probes, so check
  # LIR refusal directly without embedding legacy-buggy output in .expected).
  v613_rev_c_fixture = <<~'RUBY'
    class V613Key
      attr_reader :k
      def initialize(k) = (@k = k)
      def hash = @k.hash
      def eql?(other) = other.is_a?(V613Key) && @k == other.k
    end
    def v613_r_poly_fetch(h, k) = h.fetch(k, 999)
    kh = Hash.new { 777 }
    kh[V613Key.new(1)] = 42
    p v613_r_poly_fetch(kh, V613Key.new(1))
  RUBY
  v613rcsrc = File.join(dir, "v613_rev_c.rb")
  v613rcc = File.join(dir, "v613_rev_c.c")
  File.write(v613rcsrc, v613_rev_c_fixture)
  v613rctrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v613rcsrc, "-o", v613rcc, err: [:child, :out]], &:read)

  v613_rev_guards_ok = %w[v613_r_redef_interp v613_r_enum_freeze].all? do |m|
    v613rtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end && v613rctrace.lines.any? { |l| l.include?("method v613_r_poly_fetch ") && l.include?("backend=legacy") && l.include?("hash-fetch-poly-eq") }
  puts "v613_rev_guards_ok=#{v613_rev_guards_ok}"
  v613rout = IO.popen([v613rbin], &:read)
  v613rgc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v613rbin], &:read)
  puts "v613_rev_gc2_match=#{v613rout == v613rgc2}"
  puts v613rout

  # v6.14: CPI_POLY_KEY, CPI_SLICE2_POLY (receiver-first & left-to-right RK_OPT args),
  # Method#[] via poly index, LIR_POLY_ASET (int/opt/poly) with guarded slot writeback &
  # frozen-self safety, cplan_is_a under an_program_builds_methods, Array#at vs [] guard,
  # and MultiWriteNode typed ivars with left-to-right target order.
  v614_fixture = <<~'RUBY'
    class V614Cpu
      attr_reader :a, :io_addr, :io_flt, :tag
      def initialize(kind, oi, of)
        @fetch = [method(:rd0), method(:rd1)]
        @lut = [[10, 20, 30], [40, 50, 60]]
        @bg = oi if oi
        @a = kind == 0 ? [1, 2, 3] : (kind == 1 ? { k: 1 } : +"hello")
        @oi = oi if oi
        @io_addr = oi if oi
        @io_flt = of if of
        @tag = nil
      end
      def rd0(x) = x + 100
      def rd1(x) = x + 200
      def fetch(a) = @fetch[a][a]
      def load_t = @lut[@bg]
      def slice_opt(x) = x[@oi, 2]
      def slice_opt_order(x, log) = x[@oi, (log << :rhs; 2)]
      def poly_get(x, k) = x[k]
      def pa_get(pa, k) = pa[k]
      def pa_at(pa, k) = pa.at(k)
      def isa_checks(x) = [x.is_a?(Integer), x.is_a?(Array), x.is_a?(String), x.is_a?(Object)]
      def set_int(i, v) = (@a[i] = v)
      def set_opt(v) = (@a[@oi] = v)
      def set_poly(k, v) = (@a[k] = v)
      def rebind_ivar(other)
        @a[(@a = other; 0)] = "W"
      end
      def rebind_ivar_val(other)
        @a[0] = (@a = other; "V")
      end
      def set_mwrite(pair)
        @io_addr, @io_flt, @tag = pair
        [@io_addr, @io_flt, @tag]
      end
      def set_mwrite_order(pair)
        x = 0
        err = begin
          x, @io_addr = pair
          :ok
        rescue TypeError
          :te
        end
        [x, err, @io_addr]
      end
    end

    class V614Tag
      attr_reader :id
      def initialize(id) = (@id = id)
    end

    def v614_rebind_local(flag)
      a = flag ? [1, 2] : { k: 1 }
      orig = a
      other = [1, 2]
      r = (a[(a = other; 0)] = "X")
      [r, orig, a]
    end

    def v614_rebind_local_val(flag)
      a = flag ? [1, 2] : { k: 1 }
      orig = a
      other = [1, 2]
      r = (a[0] = (a = other; "Y"))
      [r, orig, a]
    end

    def v614_local_widen(flag)
      a = flag ? [10, 20] : { k: 1 }
      r = (a[1] = "wide")
      [r, a]
    end

    cpu = V614Cpu.new(0, 1, 2.5)
    cpu_nil = V614Cpu.new(0, nil, nil)
    cpu_h = V614Cpu.new(1, nil, nil)
    cpu_s = V614Cpu.new(2, 1, nil)
    m0 = cpu.method(:rd0)
    pa = [10, "hi", :sym]
    h = { a: 7, "b" => 8 }
    s = +"hello"
    log_s2 = []
    e_s2_ord = begin; cpu_nil.slice_opt_order([10, 20, 30], log_s2); rescue TypeError; :te; end
    log_s2b = []
    e_s2_ord2 = begin; cpu_nil.slice_opt_order("abcdef", log_s2b); rescue TypeError; :te; end
    e_s2_nil = begin; cpu_nil.slice_opt(nil); rescue NoMethodError => e; e.name; end
    e_s2_hash = begin; cpu_nil.slice_opt(h); rescue ArgumentError; :ae; end
    e_s2_obj = begin; cpu_nil.slice_opt(V614Tag.new(1)); rescue NoMethodError => e; e.name; end
    p_s2_proc = cpu_nil.slice_opt(proc { |x, y| [x, y] })
    e_at_rng = begin; cpu.pa_at(pa, 0..1); rescue TypeError; :te; end
    e_at_nil = begin; cpu.pa_at(nil, 0); rescue NoMethodError => e; e.name; end
    e_opt = begin; cpu_nil.set_opt(5); rescue TypeError; :te; end
    opt_h_res = cpu_h.set_opt(55)
    opt_a_res = cpu.set_opt("opt_ok")
    t1 = V614Tag.new(42)
    mw_ok = cpu.set_mwrite([77, 3.25, t1])
    mw_nil = cpu.set_mwrite([nil, nil, nil])
    mw_ord_ok = cpu.set_mwrite_order([7, 8])
    w_res = cpu.set_int(0, "widened")
    fcpu = V614Cpu.new(0, 0, nil)
    fcpu.freeze
    fz_res = fcpu.set_int(1, "fz_ok")
    rcpu = V614Cpu.new(0, 0, nil)
    orig_iv = rcpu.a
    rv_iv = rcpu.rebind_ivar([1, 2, 3])
    rcpu2 = V614Cpu.new(0, 0, nil)
    orig_iv2 = rcpu2.a
    rv_iv2 = rcpu2.rebind_ivar_val([1, 2, 3])
    p [:v614_idx, cpu.fetch(0), cpu.fetch(1), cpu.load_t,
       cpu.slice_opt([10, 20, 30, 40]), cpu.slice_opt("abcdef"),
       [e_s2_ord, log_s2, e_s2_ord2, log_s2b, e_s2_nil, e_s2_hash, e_s2_obj, p_s2_proc],
       cpu.poly_get(h, :a), cpu.poly_get(h, "b"), cpu.poly_get(pa, 1), cpu.poly_get(s, 1..3),
       cpu.pa_get(pa, 2), cpu.pa_get(pa, 0..1), cpu.pa_at(pa, 1), e_at_rng, e_at_nil]
    p [:v614_isa, cpu.isa_checks(5), cpu.isa_checks([1]), cpu.isa_checks(m0)]
    p [:v614_aset, opt_a_res, w_res, cpu.a, e_opt, [opt_h_res, cpu_h.a[nil]],
       cpu_h.set_poly(:c, 99), cpu_h.a[:c], cpu_s.set_poly(0, "H"), cpu_s.a,
       v614_local_widen(true), v614_rebind_local(true), v614_rebind_local_val(true),
       [fz_res, fcpu.a], [rv_iv, orig_iv, rcpu.a], [rv_iv2, orig_iv2, rcpu2.a]]
    p [:v614_mw, [mw_ok[0], mw_ok[1], mw_ok[2].id], mw_nil, mw_ord_ok]
  RUBY
  v614src = File.join(dir, "v614_slice.rb")
  v614bin = File.join(dir, "v614_slice")
  File.write(v614src, v614_fixture)
  v614trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v614src, "-o", v614bin, err: [:child, :out]], &:read)
  v614_all_lir = %w[fetch load_t slice_opt slice_opt_order poly_get pa_get isa_checks set_int set_opt set_poly
                    rebind_ivar rebind_ivar_val set_mwrite set_mwrite_order
                    v614_rebind_local v614_rebind_local_val v614_local_widen].all? do |m|
    v614trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v614_all_lir=#{v614_all_lir}"
  v614out = IO.popen([v614bin], &:read)
  v614gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v614bin], &:read)
  puts "v614_gc2_match=#{v614out == v614gc2}"
  puts v614out

  # v6.14 expr_is_arr_or_nil fast path (CPI_ARR_AON / CPI_ARR_AON_OPT) on a genuine
  # TY_POLY arr_or_nil local even when an unrelated user class defines `def []` and
  # `Array` is used as a Class value.
  v614_aon_fixture = <<~'RUBY'
    class V614UserAref
      def [](k) = k * 100
    end
    class V614AonBox
      def initialize
        @rows = [[10, 20, 30], ["x", "y"], nil]
      end
      def get_i(r, i)
        a = @rows[r]
        a[i]
      end
      def get_opt(r, kflag)
        a = @rows[r]
        oi = 1 if kflag
        a[oi]
      end
    end
    ua = V614UserAref.new
    cls = Array
    box = V614AonBox.new
    e_nil = begin; box.get_i(2, 0); rescue NoMethodError => e; e.name; end
    p [:v614_aon, ua[3], cls[4, 5], box.get_i(0, 1), box.get_i(1, 0),
       box.get_opt(0, true), e_nil]
  RUBY
  v614asrc = File.join(dir, "v614_aon.rb")
  v614abin = File.join(dir, "v614_aon")
  File.write(v614asrc, v614_aon_fixture)
  v614atrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v614asrc, "-o", v614abin, err: [:child, :out]], &:read)
  v614adump = IO.popen(["bin/spinel", "--lir", "--dump-lir", "-c", v614asrc, "-o", File.join(dir, "v614_aon.c"), err: [:child, :out]], &:read)
  v614_aon_lir = %w[get_i get_opt].all? do |m|
    v614atrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end && v614adump.include?("rt_call poly_arr_get_aon(") && v614adump.include?("rt_call poly_index_poly(")
  puts "v614_aon_lir=#{v614_aon_lir}"
  v614aout = IO.popen([v614abin], &:read)
  v614agc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v614abin], &:read)
  puts "v614_aon_gc2_match=#{v614aout == v614agc2}"
  puts v614aout

  # v6.14 negative guards: Array class-valued [], Array subclass overriding [],
  # Array subclass as Class value (`MyArr[1, 2]`), `Array.itself` / `Array.class_eval { self }`,
  # reopened Object#is_a?, and reopened Array#[]= on a non-param boxed local.
  v614_guard_fixture = <<~'RUBY'
    class V614SubArr < Array
      def [](i) = i + 900
    end
    class V614MyArr < Array
    end
    def v614_g_cls_aref(c) = c[1, 2]
    def v614_g_myarr_aref(c) = c[1, 2]
    def v614_g_sub_aon(flag)
      a = V614SubArr.new if flag
      a[5]
    end
    p [:v614_guard, v614_g_cls_aref(Array), v614_g_cls_aref([10, 20, 30]),
       v614_g_myarr_aref(V614MyArr), v614_g_sub_aon(true)]
  RUBY
  v614gsrc = File.join(dir, "v614_guard.rb")
  v614gbin = File.join(dir, "v614_guard")
  File.write(v614gsrc, v614_guard_fixture)
  v614gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v614gsrc, "-o", v614gbin, err: [:child, :out]], &:read)

  v614_guard_esc_fixture = <<~'RUBY'
    def v614_ge_itself(x) = x[1, 2]
    def v614_ge_ceval(x) = x[1, 2]
    c1 = Array.itself
    c2 = Array.class_eval { self }
    p [:v614_gesc, v614_ge_itself(c1), v614_ge_ceval(c2), v614_ge_itself([10, 20, 30])]
  RUBY
  v614esrc = File.join(dir, "v614_guard_esc.rb")
  v614ebin = File.join(dir, "v614_guard_esc")
  File.write(v614esrc, v614_guard_esc_fixture)
  v614etrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v614esrc, "-o", v614ebin, err: [:child, :out]], &:read)

  v614_guard_c_fixture = <<~'RUBY'
    class Object
      def is_a?(c) = true
    end
    class Array
      def []=(i, v); 999; end
    end
    def v614_gc_isa(x) = x.is_a?(Integer)
    def v614_gc_aset(flag)
      a = flag ? [1, 2] : { k: 1 }
      a[0] = 5
    end
    p [v614_gc_isa("hi"), v614_gc_aset(true)]
  RUBY
  v614gcsrc = File.join(dir, "v614_guard_c.rb")
  v614gcc = File.join(dir, "v614_guard_c.c")
  File.write(v614gcsrc, v614_guard_c_fixture)
  v614gctrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v614gcsrc, "-o", v614gcc, err: [:child, :out]], &:read)

  v614_guards_ok = %w[v614_g_cls_aref v614_g_myarr_aref v614_g_sub_aon].all? do |m|
    v614gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end && %w[v614_ge_itself v614_ge_ceval].all? do |m|
    v614etrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end && %w[v614_gc_isa v614_gc_aset].all? do |m|
    v614gctrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end
  puts "v614_guards_ok=#{v614_guards_ok}"
  v614gout = IO.popen([v614gbin], &:read) + IO.popen([v614ebin], &:read)
  v614ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v614gbin], &:read) +
             IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v614ebin], &:read)
  puts "v614_guard_gc2_match=#{v614gout == v614ggc2}"
  puts v614gout

  # v6.16 regression: shared array_frozen_cls() fixes SP_BUILTIN_FLT_ARRAY on
  # frozen FloatArray RK_OPT / RK_BOXED index writes, plus shared
  # bop_emit_plain_template() across Array#dup, String#include?/end_with?/byteslice/gsub.
  v616_fixture = <<~'RUBY'
    def v616_fa_opt(a, flag)
      idx = flag ? 1 : nil
      a[idx] = 9.5
      a
    end

    def v616_fa_box(a, flag)
      idx = flag ? 0 : "bad"
      a[idx] = 4.25
      a
    end

    def v616_plain_tmpls(a, s, pat, rep)
      d = a.dup
      d << 4
      [d, a, s.include?(pat), s.end_with?(pat), s.byteslice(1, 3), s.byteslice(99, 2), s.gsub(pat, rep)]
    end

    fa1 = [1.0, 2.0]
    fa2 = [1.0, 2.0].freeze
    e_opt = begin; v616_fa_opt(fa2, false); rescue FrozenError; :fe_opt; end
    e_box = begin; v616_fa_box(fa2, true); rescue FrozenError; :fe_box; end
    e_te  = begin; v616_fa_opt(fa1, false); rescue TypeError; :te_opt; end
    v616_fa_opt(fa1, true)
    v616_fa_box(fa1, true)
    p [:v616_fa, fa1, e_opt, e_box, e_te]
    p [:v616_pt, v616_plain_tmpls([1, 2, 3], "hello_lo", "lo", "LO")]
  RUBY
  v616src = File.join(dir, "v616_clean.rb")
  v616bin = File.join(dir, "v616_clean")
  File.write(v616src, v616_fixture)
  v616trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v616src, "-o", v616bin, err: [:child, :out]], &:read)
  v616_all_lir = %w[v616_fa_opt v616_fa_box v616_plain_tmpls].all? do |m|
    v616trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v616_all_lir=#{v616_all_lir}"
  v616out = IO.popen([v616bin], &:read)
  v616gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v616bin], &:read)
  v616cruby = IO.popen([RbConfig.ruby, "--enable=frozen-string-literal", v616src], &:read)
  puts "v616_gc2_cruby_match=#{v616out == v616gc2 && v616out == v616cruby}"
  puts v616out

  # v6.17 Block/Proc/Yield frontier: TY_PROC (RK_PTR), entry-blk (&blk),
  # entry-yield (proc-form / lowered-yield), block_given?/iterator? (0 new opcodes),
  # &blk / NULL forwarding in LIR_CALL_DIRECT, and LIR_PROC_CALL for yield / blk.call / () / [].
  v617_fixture = <<~'RUBY'
    class V617Box
      attr_reader :v, :cb
      def initialize(v) = (@v = v; @cb = nil)
      def save_cb(&b)
        @cb = b
        [block_given?, iterator?, b.nil?, b ? :yes : :no]
      end
      def run_cb(x) = @cb.call(x)
    end

    def v617_bg_plain(x)
      s = x + 1
      [s, block_given?, iterator?]
    end

    def v617_bg_blk(&b)
      [block_given?, iterator?, b.nil?, b ? :yes : :no]
    end

    def v617_fwd_inner(x, &b)
      c = b
      return [:no_blk, x] if c.nil?
      [:got, c.call(x, "s" + x.to_s), block_given?]
    end

    def v617_fwd_outer(x, &b)
      v617_fwd_inner(x + 1, &b)
    end

    def v617_call_no_blk(x)
      [v617_fwd_inner(x), v617_fwd_inner(x, &nil), v617_bg_blk]
    end

    def v617_proc_forms(x, &b)
      return :none if b.nil?
      r1 = b.call(x)
      r2 = b.(x + 1)
      r3 = b[x + 2]
      b.call(x + 3)
      [r1, r2, r3]
    end

    def v617_proc_range(n, &b)
      return :none if b.nil?
      r = (1..n)
      b.call(r)
    end

    def v617_nil_order(log, &b)
      e1 = begin
        b.call((log << :c_arg; 1))
      rescue NoMethodError
        :nme_call
      end
      e2 = begin
        b[(log << :a_arg; 2)]
      rescue NoMethodError
        :nme_aref
      end
      [e1, e2, log]
    end

    def v617_yield_lowered(n, log, &b)
      if n <= 0
        return block_given? ? yield("base" + n.to_s, V617Box.new(99)) : :noblock
      end
      begin
        a = yield("step" + n.to_s, V617Box.new(n))
        log << a
        v617_yield_lowered(n - 1, log, &b)
      ensure
        log << [:ens, n]
      end
    end

    def v617_yield_nojmp(&b)
      return yield(10) if b || !b
    end

    def v617_yield_ens_brk(log, &b)
      begin
        return yield(1) if b || !b
        log << :after
      ensure
        log << :ens
      end
    end

    # Finding #2 regression: &blk_arg evaluates BEFORE callee default parameter expressions.
    $v617_dlog = []
    def v617_def_order_cal(x = ($v617_dlog << :default; 1), &b)
      c = b
      [x, c ? c.call : nil]
    end

    def v617_def_order_caller(&b)
      v617_def_order_cal(&($v617_dlog << :blk_arg; b))
    end

    bx = V617Box.new(1)
    p [:v617_save, bx.save_cb, bx.save_cb { |k| k + 100 }, bx.run_cb(5)]
    p [:v617_bg, v617_bg_plain(3), v617_bg_blk, v617_bg_blk(&nil), v617_bg_blk { 1 }]
    p [:v617_fwd, v617_fwd_outer(5) { |n, s| "#{s}:#{n}" }, v617_fwd_outer(5), v617_call_no_blk(7)]
    p [:v617_forms, v617_proc_forms(10) { |k| k * 2 }, v617_proc_range(3) { |r| r.to_a }]
    p [:v617_nilord, v617_nil_order([])]

    dres = v617_def_order_caller { 77 }
    p [:v617_deford, dres, $v617_dlog]

    ylog = []
    yres = v617_yield_lowered(2, ylog) { |s, o| GC.start; "#{s}=#{o.v}" }
    p [:v617_yl, yres, ylog, v617_yield_lowered(0, [])]

    lje = begin; v617_yield_nojmp; rescue LocalJumpError => e; [e.class.name, e.message.include?("no block given")]; end
    blog = []
    bres = v617_yield_ens_brk(blog) { |x| break x + 40 }
    p [:v617_ctrl, lje, bres, blog]
  RUBY
  v617src = File.join(dir, "v617_blk.rb")
  v617bin = File.join(dir, "v617_blk")
  File.write(v617src, v617_fixture)
  v617trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v617src, "-o", v617bin, err: [:child, :out]], &:read)
  v617_all_lir = %w[save_cb run_cb v617_bg_blk v617_fwd_inner v617_fwd_outer v617_call_no_blk v617_proc_forms v617_proc_range v617_nil_order v617_yield_lowered v617_yield_nojmp v617_yield_ens_brk v617_def_order_cal v617_def_order_caller].all? do |m|
    v617trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v617_all_lir=#{v617_all_lir}"
  v617out = IO.popen([v617bin], &:read)
  v617gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v617bin], &:read)
  v617cruby = IO.popen([RbConfig.ruby, "--enable=frozen-string-literal", v617src], &:read)
  puts "v617_gc2_cruby_match=#{v617out == v617gc2 && v617out == v617cruby}"
  puts v617out

  v617_guard_fixture = <<~'RUBY'
    class NilClass
      def call = :nil_called
    end
    class V617G
      def block_given? = :bg_override
      def run(x)
        a = block_given?
        [x, a]
      end
    end
    def v617_def_bg_in(x = block_given?)
      [x, :in]
    end
    def v617_def_bg_out(&ob)
      c = ob
      [v617_def_bg_in, c ? c.call : :no]
    end
    def v617_g_nil_call(&b)
      c = b
      c.call
    end
    p [:v617_guard, v617_g_nil_call { 99 }, V617G.new.run(1), v617_def_bg_out { 42 }]
  RUBY
  v617gsrc = File.join(dir, "v617_guard.rb")
  v617gbin = File.join(dir, "v617_guard")
  File.write(v617gsrc, v617_guard_fixture)
  v617gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v617gsrc, "-o", v617gbin, err: [:child, :out]], &:read)

  v617_guard_c_fixture = <<~'RUBY'
    class V617Blank < BasicObject
      def f(&b)
        @b = b
        block_given?
      end
    end
    def v617_def_bg_in2(n, x = block_given?)
      return x if n <= 0
      v617_def_bg_in2(n - 1)
    end
    def v617_def_bg_out2(&ob)
      c = ob
      [v617_def_bg_in2(0), c ? c.call : :no]
    end
    V617Blank.new.f { 1 } if ARGV.size > 99
    p v617_def_bg_out2 { 42 }
  RUBY
  v617gcsrc = File.join(dir, "v617_guard_c.rb")
  v617gcbin = File.join(dir, "v617_guard_c")
  File.write(v617gcsrc, v617_guard_c_fixture)
  v617gctrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v617gcsrc, "-o", v617gcbin, err: [:child, :out]], &:read)

  v617_guards_ok = v617gtrace.lines.any? { |l| l.include?("method v617_g_nil_call ") && l.include?("backend=legacy") && l.include?("reason=proc-nil-override") } &&
                   v617gtrace.lines.any? { |l| l.include?("method run ") && l.include?("backend=lir") } &&
                   v617gtrace.lines.any? { |l| l.include?("method v617_def_bg_out ") && l.include?("backend=legacy") } &&
                   v617gctrace.lines.any? { |l| l.include?("method f ") && l.include?("backend=legacy") } &&
                   v617gctrace.lines.any? { |l| l.include?("method v617_def_bg_out2 ") && l.include?("backend=lir") }
  puts "v617_guards_ok=#{v617_guards_ok}"
  v617gout = IO.popen([v617gbin], &:read)
  v617ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v617gbin], &:read)
  v617gcruby = IO.popen([RbConfig.ruby, "--enable=frozen-string-literal", v617gsrc], &:read)
  v617gcout = IO.popen([v617gcbin], &:read)
  v617gcgc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v617gcbin], &:read)
  v617gccruby = IO.popen([RbConfig.ruby, "--enable=frozen-string-literal", v617gcsrc], &:read)
  puts "v617_guard_gc2_cruby_match=#{v617gout == v617ggc2 && v617gout == v617gcruby && v617gcout == v617gcgc2 && v617gcout == v617gccruby}"
  puts v617gout

  v618_fixture = <<~'RUBY'
    def v618_loop_stmt(n)
      i = 0
      sum = 0
      did_redo = false
      loop do
        loc = loc ? loc + 100 : 1
        i += 1
        if i == 2 && !did_redo
          did_redo = true
          redo
        end
        next if i == 3
        sum += i * 10 + loc
        break if i >= n
      end
      sum
    end

    def v618_loop_val_int(n)
      i = 0
      loop do
        i += 1
        break i * 7 if i == n
      end
    end

    def v618_loop_val_str(n)
      i = 0
      s = +"p"
      loop do
        s = s + "a"
        i += 1
        break s + "!" if i >= n
      end
    end

    def v618_raise_stop
      raise StopIteration
    end

    def v618_loop_stop_stmt(n)
      i = 0
      acc = 0
      loop do
        i += 1
        v618_raise_stop if i > n
        acc += i
      end
      acc
    end

    def v618_loop_stop_val(flag)
      loop do
        break 77 if flag
        v618_raise_stop
      end
    end

    def v618_loop_escape_root(flag)
      held = +"alive"
      held = held + "_ok"
      begin
        loop do
          raise "boom" if flag
          break
        end
      rescue RuntimeError
        return held + ":caught"
      end
      held + ":clean"
    end

    def v618_loop_early_ret(n)
      i = 0
      loop do
        i += 1
        return i * 11 if i == n
      end
    end

    def v618_loop_nested(a, b)
      out = 0
      i = 0
      loop do
        i += 1
        j = 0
        loop do
          j += 1
          out += i * 10 + j
          break if j >= b
        end
        break if i >= a
      end
      out
    end

    def v618_arr_reduce_int(fb)
      fb.reduce(0) { |h, px| ((h * 31) + px) & 0xffffffff }
    end

    def v618_arr_inject_str(arr)
      arr.inject(+"init") { |acc, s| acc + "-" + s }
    end

    def v618_arr_reduce_cf(arr, stop_at)
      did_redo = false
      arr.reduce(0) do |acc, x|
        if x == 2 && !did_redo
          did_redo = true
          x = 20
          redo
        end
        next acc + 1000 if x == 3
        break acc + 9000 if x == stop_at
        acc + x
      end
    end

    def v618_arr_reduce_nil_order(flag)
      log = []
      a = [1, 2] if flag
      begin
        r = a.reduce((log << :init; 10)) { |acc, x| acc + x }
        [log, r]
      rescue NoMethodError
        [log, :nme]
      end
    end

    def v618_arr_reduce_nil_opt_init(flag)
      a = [1, 2] if flag
      init = [10][flag ? 0 : 5]
      a.reduce(init) { |acc, x| acc + x }
    end

    def v618_arr_set_frozen_err(a, p)
      begin
        a[0] = p
        :ok
      rescue FrozenError
        :frozen
      rescue TypeError
        :type
      end
    end

    def v618_arr_set_idx_err(a, idx, p)
      a[idx] = p
      :ok
    end

    def v618_range_all_opt_poly(a, b)
      return true if (0..3).all? { |i| a[i] == b[i] }
      a[0] = b[0]
      false
    end

    def v618_range_reduce_incl(lo, hi)
      (lo..hi).reduce(10) { |acc, i| acc + i }
    end

    def v618_range_reduce_max(lo, hi)
      (lo..hi).reduce(0) { |acc, i| acc + (i > 0 ? 1 : 0) }
    end

    def v618_range_reduce_excl(lo, hi)
      (lo...hi).inject(+"r") { |acc, i| acc + i.to_s }
    end

    def v618_range_reduce_cf(lo, hi, stop_at)
      did_redo = false
      (lo..hi).reduce(0) do |acc, i|
        if i == 2 && !did_redo
          did_redo = true
          i = 20
          redo
        end
        next acc + 100 if i == 3
        break acc + 500 if i == stop_at
        acc + i
      end
    end

    p [:v618_loop, v618_loop_stmt(5), v618_loop_val_int(6), v618_loop_val_str(4),
       v618_loop_stop_stmt(4), v618_loop_stop_val(true), v618_loop_stop_val(false),
       v618_loop_escape_root(true), v618_loop_escape_root(false),
       v618_loop_early_ret(4), v618_loop_nested(2, 3)]
    nil_opt_err = begin
      v618_arr_reduce_nil_opt_init(false)
    rescue NoMethodError => e
      [:nme, e.name]
    rescue TypeError
      [:te]
    end
    p [:v618_arr_red, v618_arr_reduce_int([1, 2, 3, 4]), v618_arr_reduce_int([]),
       v618_arr_inject_str(["a", "b", "c"]), v618_arr_inject_str([]),
       v618_arr_reduce_cf([1, 2, 3, 4], 99), v618_arr_reduce_cf([1, 2, 3, 4], 4),
       v618_arr_reduce_nil_order(true), v618_arr_reduce_nil_order(false),
       v618_arr_reduce_nil_opt_init(true), nil_opt_err]
    pa_same = [10, 20, 30, 40, "x"]
    pa_diff = [10, 20, 99, 40, "x"]
    fa = [1, 2].freeze
    idx_err = begin
      v618_arr_set_idx_err([1, 2], pa_same[4], pa_same[4])
    rescue TypeError => e
      e.message.include?("String") ? :idx_type : :other_type
    end
    p [:v618_arr_set_err, v618_arr_set_frozen_err(fa, pa_same[4]), idx_err]
    p [:v618_range, v618_range_all_opt_poly([10, 20, 30, 40], pa_same),
       v618_range_all_opt_poly([10, 20, 30, 40], pa_diff),
       v618_range_reduce_incl(1, 5), v618_range_reduce_incl(5, 1),
       v618_range_reduce_max(9223372036854775807, 9223372036854775807),
       v618_range_reduce_excl(1, 4), v618_range_reduce_excl(4, 4),
       v618_range_reduce_cf(1, 4, 99), v618_range_reduce_cf(1, 4, 4)]
  RUBY
  v618src = File.join(dir, "v618_slice.rb")
  v618bin = File.join(dir, "v618_slice")
  File.write(v618src, v618_fixture)
  v618trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v618src, "-o", v618bin, err: [:child, :out]], &:read)
  v618_methods = %w[v618_loop_stmt v618_loop_val_int v618_loop_val_str v618_loop_stop_stmt
                    v618_loop_stop_val v618_loop_escape_root v618_loop_early_ret v618_loop_nested
                    v618_arr_reduce_int v618_arr_inject_str v618_arr_reduce_cf v618_arr_reduce_nil_order
                    v618_arr_reduce_nil_opt_init v618_arr_set_frozen_err v618_arr_set_idx_err
                    v618_range_all_opt_poly v618_range_reduce_incl v618_range_reduce_max v618_range_reduce_excl v618_range_reduce_cf]
  v618_all_lir = v618_methods.all? do |m|
    v618trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v618_all_lir=#{v618_all_lir}"
  v618out = IO.popen([v618bin], &:read)
  v618gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v618bin], &:read)
  v618cruby = IO.popen([RbConfig.ruby, "--enable=frozen-string-literal", v618src], &:read)
  puts "v618_gc2_cruby_match=#{v618out == v618gc2 && v618out == v618cruby}"
  puts v618out

  v618_guard_fixture = <<~'RUBY'
    class V618LoopOv
      def loop
        yield
        :user_loop
      end
      def run
        x = 0
        r = loop { x += 1 }
        [x, r]
      end
    end
    def v618_top_loop_helper
      loop { break :top_ok }
    end
    class V618LoopOv
      def call_top = v618_top_loop_helper
    end
    class V618Blank < BasicObject
      def method_missing(m, *a, &b) = [:mm, m]
      def run = loop { break 1 }
    end
    class Array
      def reduce(init)
        init + 99
      end
    end
    def v618_g_arr_red(a) = a.reduce(0) { |s, x| s + x }
    class Range
      def each
        yield 77
        self
      end
    end
    def v618_g_rng_all = (1..3).all? { |x| x == 77 }
    def v618_g_rng_red = (1..3).reduce(0) { |s, x| s + x }
    p [:v618_guard, V618LoopOv.new.run, V618LoopOv.new.call_top, V618Blank.new.run, v618_g_arr_red([1, 2]), v618_g_rng_all, v618_g_rng_red]
  RUBY
  v618gsrc = File.join(dir, "v618_guard.rb")
  v618gbin = File.join(dir, "v618_guard")
  File.write(v618gsrc, v618_guard_fixture)
  v618gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v618gsrc, "-o", v618gbin, err: [:child, :out]], &:read)
  v618_each_ov_src = File.join(dir, "v618_each_ov.rb")
  v618_each_ov_c = File.join(dir, "v618_each_ov.c")
  File.write(v618_each_ov_src, "class Array; def each; yield 99; self; end; end\ndef v618_g_ae_red(a) = a.reduce(0) { |s, x| s + x }\np v618_g_ae_red([1, 2])\n")
  v618_each_ov_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v618_each_ov_src, "-o", v618_each_ov_c, err: [:child, :out]], &:read)
  v618_loop_undef_src = File.join(dir, "v618_loop_undef.rb")
  v618_loop_undef_c = File.join(dir, "v618_loop_undef.c")
  File.write(v618_loop_undef_src, "def v618_cls_helper = loop { break :wrong }\nclass V618LC; def self.loop = :cls_loop; def self.go = v618_cls_helper; end\nclass V618LU; undef_method :loop; def run = loop { break 1 }; end\nclass V618LCU; class << self; undef_method :loop; end; def self.run = loop { break 1 }; end\np V618LC.go, V618LU.new.run, V618LCU.run\n")
  v618_loop_undef_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v618_loop_undef_src, "-o", v618_loop_undef_c, err: [:child, :out]], &:read)
  v618_guards_ok = %w[v618_g_arr_red v618_g_rng_all v618_g_rng_red v618_top_loop_helper].all? do |m|
    v618gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end && v618gtrace.lines.any? { |l| l.include?("entry=sp_V618LoopOv_run ") && l.include?("backend=legacy") } &&
         v618gtrace.lines.any? { |l| l.include?("entry=sp_V618Blank_run ") && l.include?("backend=legacy") } &&
         v618_each_ov_tr.lines.any? { |l| l.include?("method v618_g_ae_red ") && l.include?("backend=legacy") } &&
         v618_loop_undef_tr.lines.any? { |l| l.include?("method v618_cls_helper ") && l.include?("backend=legacy") } &&
         v618_loop_undef_tr.lines.any? { |l| l.include?("entry=sp_V618LU_run ") && l.include?("backend=legacy") } &&
         v618_loop_undef_tr.lines.any? { |l| l.include?("entry=sp_V618LCU_s_run ") && l.include?("backend=legacy") }
  puts "v618_guards_ok=#{v618_guards_ok}"
  v618gout = IO.popen([v618gbin], &:read)
  v618ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v618gbin], &:read)
  v618gcruby = IO.popen([RbConfig.ruby, "--enable=frozen-string-literal", v618gsrc], &:read)
  puts "v618_guard_gc2_cruby_match=#{v618gout == v618ggc2 && v618gout == v618gcruby}"
  puts v618gout

  # v6.19: Layer 1 repr_array_box_lift (no false refusal on non-array TY_POLY ops)
  # and cplan_poly_user_switch (CPS_DEF_RAISE + CPS_DEF_BINOP, 0 new opcodes)
  v619_fixture = <<~'RUBY'
    class V619Base
      def initialize(v)
        @v = v
      end
      def ping(n)
        @v + n
      end
    end
    class V619Sub < V619Base
    end
    class V619Alt
      def initialize(v)
        @v = v
      end
      def ping(n)
        @v * 10 + n
      end
    end
    class V619Void
      def initialize
        @seen = 0
      end
      def ping(n)
        @seen = n
        nil
      end
      def seen = @seen
    end
    class V619Miss
    end

    class V619SetA
      def initialize
        @x = 0
      end
      def val=(v)
        @x = v + 1
        :ignored
      end
      def read_x = @x
    end
    class V619SetB
      def initialize
        @x = 0
      end
      def val=(v)
        @x = v * 2
        :ignored2
      end
      def read_x = @x
    end

    class V619Mask
      def initialize(bits)
        @bits = bits
      end
      def bits = @bits
      #: (Integer) -> V619Mask
      def |(other)
        V619Mask.new(@bits | other)
      end
      #: (Integer) -> V619Mask
      def &(other)
        V619Mask.new(@bits & other)
      end
      #: (Integer) -> bool
      def gt_mask?(other)
        @bits > other
      end
      alias > gt_mask?
    end

    class V619RegBox
      def initialize(v)
        @state = v
      end
      def state = @state
      def apply_or(rhs)
        @state |= rhs
      end
      def apply_and(rhs)
        @state &= rhs
      end
    end

    def v619_poly_arith_no_box_lift(hi, lo)
      ((hi << 8) | lo) + 1
    end

    def v619_poly_switch_call(o, n)
      o.ping(n)
    end

    def v619_poly_switch_setter(o, v)
      o.val = v
    end

    def v619_poly_switch_order(o, log)
      o.ping(log.push(:arg).size)
    end

    def v619_poly_switch_safenav(o, log)
      o&.ping(log.push(:arg).size)
    end

    def v619_poly_binop_or(a, b)
      a | b
    end

    def v619_poly_binop_and(a, b)
      a & b
    end

    def v619_poly_binop_gt(a, b)
      a > b
    end

    # Force a mixed array-widening path so box_lift_arr is active in the program
    # while v619_poly_arith_no_box_lift operates on TY_POLY non-array values.
    mixed_arr = [1, 2]
    mixed_arr_poly = (mixed_arr.size > 0 ? mixed_arr : [3, "x"])
    mixed_arr_poly << "z"
    poly_hi = (mixed_arr_poly.size > 0 ? 0x12 : "s")
    poly_lo = (mixed_arr_poly.size > 0 ? 0x34 : "t")

    a = V619Base.new(5)
    b = V619Sub.new(7)
    c = V619Alt.new(3)
    vd = V619Void.new
    ms = V619Miss.new
    r_miss = begin
      v619_poly_switch_call(ms, 9)
    rescue NoMethodError => e
      [:nme, e.name]
    end
    r_int_miss = begin
      v619_poly_switch_call(123, 9)
    rescue NoMethodError => e
      [:nme_int, e.name]
    end

    sa = V619SetA.new
    sb = V619SetB.new
    r_set_miss = begin
      v619_poly_switch_setter(ms, 4)
    rescue NoMethodError => e
      [:set_nme, e.name]
    end

    ord_log = []
    ord_hit = v619_poly_switch_order(a, ord_log)
    ord_res = begin
      v619_poly_switch_order(ms, ord_log)
    rescue NoMethodError
      :nme
    end
    sn_log = []
    sn_nil = v619_poly_switch_safenav(nil, sn_log)
    sn_hit = v619_poly_switch_safenav(a, sn_log)
    sn_alt = v619_poly_switch_safenav(c, sn_log)

    # Keep V619Mask's other param scalar int (not poly) so cplan_poly_binop_plain
    # declines (not in sp_user_binop_dispatch) and exercises CPS_DEF_BINOP directly!
    m1 = V619Mask.new(0b1010)
    m_or = v619_poly_binop_or(m1, 0b0101)
    m_and = v619_poly_binop_and(m1, 0b0011)
    rb_int = V619RegBox.new(0x10)
    rb_int.apply_or(0x04)
    rb_int.apply_and(0x1f)
    rb_mask = V619RegBox.new(V619Mask.new(0b1100))
    rb_mask.apply_or(0b0011)
    rb_mask.apply_and(0b0101)

    p [:v619_arith, v619_poly_arith_no_box_lift(poly_hi, poly_lo)]
    p [:v619_call, v619_poly_switch_call(a, 10), v619_poly_switch_call(b, 10),
       v619_poly_switch_call(c, 4), v619_poly_switch_call(vd, 99), vd.seen, r_miss, r_int_miss]
    p [:v619_setter, v619_poly_switch_setter(sa, 10), sa.read_x,
       v619_poly_switch_setter(sb, 10), sb.read_x, r_set_miss]
    p [:v619_ord_sn, ord_hit, ord_res, ord_log, sn_nil, sn_hit, sn_alt, sn_log]
    p [:v619_binop, m_or.bits, v619_poly_binop_or(0x10, 0x05),
       v619_poly_binop_or(nil, 1),
       m_and.bits, v619_poly_binop_and(0x17, 0x05),
       v619_poly_binop_gt(m1, 5), v619_poly_binop_gt(m1, 20),
       v619_poly_binop_gt(10, 3), v619_poly_binop_gt(2, 9)]
    p [:v619_opw, rb_int.state, rb_mask.state.bits]
  RUBY
  v619src = File.join(dir, "v619_slice.rb")
  v619bin = File.join(dir, "v619_slice")
  File.write(v619src, v619_fixture)
  v619trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v619src, "-o", v619bin, err: [:child, :out]], &:read)
  v619dump = IO.popen(["bin/spinel", "--lir", "--dump-lir", v619src, err: [:child, :out]], &:read)
  v619_methods = %w[v619_poly_arith_no_box_lift v619_poly_switch_call v619_poly_switch_setter
                    v619_poly_switch_order v619_poly_switch_safenav
                    v619_poly_binop_or v619_poly_binop_and v619_poly_binop_gt]
  v619_all_lir = v619_methods.all? do |m|
    v619trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end && v619trace.lines.any? { |l| l.include?("entry=sp_V619RegBox_apply_or ") && l.include?("backend=lir") } &&
         v619trace.lines.any? { |l| l.include?("entry=sp_V619RegBox_apply_and ") && l.include?("backend=lir") }
  v619_binop_switched = %w[sp_V619RegBox_apply_or sp_v619_poly_binop_or sp_v619_poly_binop_gt].all? do |fn|
    v619dump.include?("fn #{fn}") &&
      v619dump.split("fn #{fn}").last.split("fn ").first.include?("switch ")
  end
  puts "v619_all_lir=#{v619_all_lir} v619_binop_switched=#{v619_binop_switched}"
  v619out = IO.popen([v619bin], &:read)
  v619gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v619bin], &:read)
  v619cruby = IO.popen([RbConfig.ruby, "--enable=frozen-string-literal", v619src], &:read)
  puts "v619_gc2_cruby_match=#{v619out == v619gc2 && v619out == v619cruby}"
  puts v619out

  # v6.19 negative guards: private method, singleton method, builtin subclass,
  # undef_method, method_missing, coerce, Comparable <=>, and reopened builtin
  # must all decline cleanly and match Ruby 4.0.10.
  v619_guard_fixture = <<~'RUBY'
    class V619GPub
      def ping = :pub
    end
    class V619GPriv
      private
      def ping = :priv
    end
    def v619_g_priv(o) = o.ping

    class V619GArrSub < Array
      def hop = :arrsub
    end
    class V619GPlain
      def hop = :plain
    end
    def v619_g_bsub(o) = o.hop

    class V619GSing
      def ring = :class_ring
    end
    def v619_g_sing(o) = o.ring

    class V619GCmp
      include Comparable
      def initialize(v) = (@v = v)
      def v = @v
      def <=>(other) = (@v <=> other.v)
    end
    class V619GGt
      def >(other) = true
    end
    def v619_g_cmp_gt(a, b) = (a > b)

    class V619GCoerce
      def coerce(other) = [other, 10]
    end
    class V619GAdd
      def +(other) = 99
    end
    def v619_g_coerce(a, b) = (a + b)

    priv_msg = begin
      v619_g_priv(V619GPriv.new)
    rescue NoMethodError => e
      e.message.include?("private method") ? :priv_nme : :other_nme
    end
    sing_obj = V619GSing.new
    def sing_obj.ring = :singleton_ring
    p [:v619_guard, v619_g_priv(V619GPub.new), priv_msg,
       v619_g_bsub(V619GArrSub.new), v619_g_bsub(V619GPlain.new),
       v619_g_sing(V619GSing.new), v619_g_sing(sing_obj),
       v619_g_cmp_gt(V619GCmp.new(5), V619GCmp.new(2)), v619_g_cmp_gt(V619GGt.new, 0), v619_g_cmp_gt(1, 2),
       v619_g_coerce(5, V619GCoerce.new), v619_g_coerce(V619GAdd.new, 1)]
  RUBY
  v619gsrc = File.join(dir, "v619_guard.rb")
  v619gbin = File.join(dir, "v619_guard")
  File.write(v619gsrc, v619_guard_fixture)
  v619gtrace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v619gsrc, "-o", v619gbin, err: [:child, :out]], &:read)
  v619_mm_src = File.join(dir, "v619_mm.rb")
  v619_mm_c = File.join(dir, "v619_mm.c")
  File.write(v619_mm_src, "class V619A; def ping = 1; end\nclass V619MM; def method_missing(m, *a) = m; end\ndef v619_g_mm(o) = o.ping\np v619_g_mm(V619A.new), v619_g_mm(V619MM.new)\n")
  v619_mm_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v619_mm_src, "-o", v619_mm_c, err: [:child, :out]], &:read)
  v619_reopen_src = File.join(dir, "v619_reopen.rb")
  v619_reopen_c = File.join(dir, "v619_reopen.c")
  File.write(v619_reopen_src, "class Integer; def |(o) = 777; end\nclass V619M; def |(o) = 888; end\ndef v619_g_reopen(a, b) = (a | b)\np v619_g_reopen(1, 2), v619_g_reopen(V619M.new, 2)\n")
  v619_reopen_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v619_reopen_src, "-o", v619_reopen_c, err: [:child, :out]], &:read)
  v619_kalias_src = File.join(dir, "v619_kalias.rb")
  v619_kalias_c = File.join(dir, "v619_kalias.c")
  File.write(v619_kalias_src, "module Kernel; alias v619_k_ping object_id; end\nclass V619KA; def v619_k_ping = 1; end\nclass V619KB; def v619_k_ping = 2; end\ndef v619_g_kalias(o) = o.v619_k_ping\np v619_g_kalias(V619KA.new), v619_g_kalias(V619KB.new)\n")
  v619_kalias_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v619_kalias_src, "-o", v619_kalias_c, err: [:child, :out]], &:read)
  # Adversarial review regressions: instance_eval vcall NameError, Kernel attr_writer,
  # module alias included into Integer, and conditional/unplaced define_method.
  v619_adv_src = File.join(dir, "v619_adv.rb")
  v619_adv_bin = File.join(dir, "v619_adv")
  v619_adv_fixture = <<~'RUBY'
    class V619IeA; def ie_ping = 1; end
    class V619IeB; end
    def v619_g_ie_vcall(o) = o.instance_eval { ie_ping }

    module Kernel
      attr_writer :v619_k_val
    end
    class V619KA; def v619_k_val=(v); v; end; end
    class V619KB; def v619_k_val=(v); v; end; end
    def v619_g_kattrw(o, v) = (o.v619_k_val = v)

    module V619ModMul
      def mul_op(o) = (self * o)
      alias | mul_op
    end
    class Integer
      include V619ModMul
    end
    class V619MaskM
      def |(other) = (other + 10)
    end
    def v619_g_modalias_or(a, b) = (a | b)

    $v619_cond_dm = true
    class V619DmA
      #: (Integer) -> Integer
      def ^(other) = (other + 1)
    end
    class V619DmB
      if $v619_cond_dm
        define_method(:^) { |other| other + 100 }
      end
    end
    def v619_g_dm_xor(a, b) = (a ^ b)

    ie_err = begin
      v619_g_ie_vcall(V619IeB.new)
    rescue NoMethodError
      :wrong_nme
    rescue NameError
      :right_ne
    end
    p [:v619_adv, v619_g_ie_vcall(V619IeA.new), ie_err,
       v619_g_kattrw(V619KA.new, 1), v619_g_kattrw(Object.new, 2),
       v619_g_modalias_or(V619MaskM.new, 2), v619_g_modalias_or(3, 4),
       v619_g_dm_xor(V619DmA.new, 5), v619_g_dm_xor(V619DmB.new, 5)]
  RUBY
  File.write(v619_adv_src, v619_adv_fixture)
  v619_adv_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v619_adv_src, "-o", v619_adv_bin, err: [:child, :out]], &:read)
  v619_guards_ok = v619gtrace.lines.any? { |l| l.include?("method v619_g_priv ") && l.include?("backend=lir") } &&
                   %w[v619_g_bsub v619_g_sing v619_g_cmp_gt v619_g_coerce].all? do |m|
    v619gtrace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
  end && v619_mm_tr.lines.any? { |l| l.include?("method v619_g_mm ") && l.include?("backend=legacy") } &&
         v619_reopen_tr.lines.any? { |l| l.include?("method v619_g_reopen ") && l.include?("backend=legacy") } &&
         v619_kalias_tr.lines.any? { |l| l.include?("method v619_g_kalias ") && l.include?("backend=legacy") } &&
         %w[v619_g_kattrw v619_g_modalias_or v619_g_dm_xor].all? do |m|
           v619_adv_tr.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=legacy") }
         end
  puts "v619_guards_ok=#{v619_guards_ok}"
  v619gout = IO.popen([v619gbin], &:read)
  v619ggc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v619gbin], &:read)
  v619gcruby = IO.popen([RbConfig.ruby, "--enable=frozen-string-literal", v619gsrc], &:read)
  v619aout = IO.popen([v619_adv_bin], &:read)
  v619agc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v619_adv_bin], &:read)
  v619acruby = IO.popen([RbConfig.ruby, "--enable=frozen-string-literal", v619_adv_src], &:read)
  puts "v619_guard_gc2_cruby_match=#{v619gout == v619ggc2 && v619gout == v619gcruby && v619aout == v619agc2 && v619aout == v619acruby}"
  puts v619gout
  puts v619aout

  # v6.20: Class-valued boxed `[]` (Array.[], Hash.[], plain/rest-only user `def self.[]`,
  # Hash.new{} dproc + user #hash/#eql? on CPI_SYM/CPI_POLY_KEY, unused Hash subclass precision)
  v620_fixture = <<~'RUBY'
    class Array
      def v620_noop = 1
    end
    class V620UnusedHash < Hash
    end
    class V620Other
      def my_cls = self.class.name
    end
    class V620Bag
      def initialize(items) = (@items = items)
      def items = @items
      def self.[](*ary) = new(ary)
    end
    class V620Base
      def self.[](x) = [self.name, x]
    end
    class V620Sub < V620Base
    end
    class V620Key
      def initialize(k) = (@k = k)
      def k = @k
      def hash = (@k * 31)
      def eql?(other) = (other.is_a?(V620Key) && @k == other.k)
      def to_s = "K#{@k}"
    end

    $v620_log = []
    def v620_bump(tag, v)
      $v620_log << tag
      v
    end

    def v620_idx_int(x, i)
      x[i]
    end

    def v620_idx_poly(x, k)
      x[k]
    end

    def v620_idx_sym(x)
      x[:hit]
    end

    def v620_idx_ord(x, i)
      x[v620_bump(:arg, i)]
    end

    class V620Reg
      def initialize(v) = (@v = v)
      def bit(i) = @v[i]
      def bit_poly(k) = @v[k]
    end

    def v620_cls_of(o) = o.class

    uh = V620UnusedHash.new
    uh_match = (V620UnusedHash === uh)
    cls_str = V620Other.new.my_cls

    # Exercise Array, Hash, Set-style rest self.[], plain/inherited self.[],
    # SP_CLASS_BY_NAME boxed user o.class, plus non-Class Integer/String/Array/Hash/dproc/user-hash-key receivers.
    h_src = { a: 1, b: 2 }
    h_dproc = Hash.new { |h, k| "#{k}!" }
    h_ukey = { V620Key.new(7) => :found_ukey }
    h_int_err = begin; v620_idx_int(Hash, 1); rescue ArgumentError; :odd_ae; end
    ord_ok = v620_idx_ord([10, 20], 1)
    int_nme = begin
      v620_idx_ord(Integer, 9)
    rescue NoMethodError => e
      [e.name, e.args]
    end
    bag_by_name = v620_cls_of([V620Bag.new([]), 1][0])
    p [:v620_cls, v620_idx_int(Array, 42), v620_idx_poly(Array, "hi"),
       v620_idx_poly(Hash, h_src), v620_idx_poly(Hash, [[:x, 10], [:y, 20]]),
       h_int_err, v620_idx_int(V620Bag, 77).items, v620_idx_poly(V620Bag, "z").items,
       v620_idx_int(bag_by_name, 88).items,
       v620_idx_int(V620Base, 5), v620_idx_int(V620Sub, 6), ord_ok, int_nme, $v620_log]
    p [:v620_inst, v620_idx_int(0b1010, 1), v620_idx_int(0b1010, 2),
       v620_idx_int("abcd", 2), v620_idx_int([10, 20, 30], 1),
       v620_idx_int({ 1 => :one }, 1),
       v620_idx_poly(0b1010, 3), v620_idx_poly(h_ukey, V620Key.new(7)),
       v620_idx_poly(h_dproc, :miss), v620_idx_sym(h_dproc), v620_idx_sym({ hit: 99 }),
       V620Reg.new(0b1100).bit(2), V620Reg.new(0b1100).bit_poly(3),
       uh_match, cls_str]
  RUBY
  v620src = File.join(dir, "v620.rb")
  v620bin = File.join(dir, "v620")
  File.write(v620src, v620_fixture)
  v620trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v620src, "-o", v620bin, err: [:child, :out]], &:read)
  v620_all_lir = %w[v620_idx_int v620_idx_poly v620_idx_sym v620_idx_ord bit bit_poly].all? do |m|
    v620trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v620_all_lir=#{v620_all_lir}"
  v620out = IO.popen([v620bin], &:read)
  v620gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v620bin], &:read)
  v620cruby = IO.popen([RbConfig.ruby, "--enable=frozen-string-literal", v620src], &:read)
  puts "v620_gc2_cruby_match=#{v620out == v620gc2 && v620out == v620cruby}"
  puts v620out

  # v6.20 negative soundness guards (each must decline LIR and match CRuby)
  v620_g_hsub_src = File.join(dir, "v620_g_hsub.rb")
  v620_g_hsub_bin = File.join(dir, "v620_g_hsub")
  File.write(v620_g_hsub_src, <<~'RUBY')
    class V620UsedHash < Hash; end
    def v620_g_hsub(x, a) = x[a]
    r = v620_g_hsub(V620UsedHash, { a: 1 })
    p [:v620_gh, r.is_a?(V620UsedHash), r[:a], v620_g_hsub([10, 20], 1)]
  RUBY
  v620_g_hsub_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v620_g_hsub_src, "-o", v620_g_hsub_bin, err: [:child, :out]], &:read)

  v620_g_struct_src = File.join(dir, "v620_g_struct.rb")
  v620_g_struct_bin = File.join(dir, "v620_g_struct")
  File.write(v620_g_struct_src, <<~'RUBY')
    V620S = Struct.new(:x)
    def v620_g_struct(c, a) = c[a]
    p [:v620_gs, v620_g_struct(V620S, 7).x, v620_g_struct([5, 6], 1)]
  RUBY
  v620_g_struct_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v620_g_struct_src, "-o", v620_g_struct_bin, err: [:child, :out]], &:read)

  v620_g_dir_src = File.join(dir, "v620_g_dir.rb")
  v620_g_dir_c = File.join(dir, "v620_g_dir.c")
  File.write(v620_g_dir_src, <<~'RUBY')
    def v620_g_dir(c, a) = c[a]
    p [:v620_gd, v620_g_dir(Dir, "/nonexistent_v620_dir_xyz_*"), v620_g_dir({ "k" => 3 }, "k")]
  RUBY
  v620_g_dir_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v620_g_dir_src, "-o", v620_g_dir_c, err: [:child, :out]], &:read)

  v620_g_priv_src = File.join(dir, "v620_g_priv.rb")
  v620_g_priv_bin = File.join(dir, "v620_g_priv")
  File.write(v620_g_priv_src, <<~'RUBY')
    class V620PrivCls
      def self.[](x) = (x + 1)
      private_class_method :[]
    end
    def v620_g_priv(c, a) = c[a]
    err = begin; v620_g_priv(V620PrivCls, 1); rescue NoMethodError; :priv_nme; end
    p [:v620_gp, err, v620_g_priv([10, 20], 1)]
  RUBY
  v620_g_priv_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v620_g_priv_src, "-o", v620_g_priv_bin, err: [:child, :out]], &:read)

  v620_g_arr_src = File.join(dir, "v620_g_arr.rb")
  v620_g_arr_c = File.join(dir, "v620_g_arr.c")
  File.write(v620_g_arr_src, <<~'RUBY')
    class Array
      def self.[](x) = [:custom_arr, x]
    end
    def v620_g_arr(c, a) = c[a]
    p [:v620_ga, v620_g_arr(Array, 9), v620_g_arr([10, 20], 1)]
  RUBY
  v620_g_arr_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v620_g_arr_src, "-o", v620_g_arr_c, err: [:child, :out]], &:read)

  # Adversarial review regressions (Bugs 2-8): Class.new(Base) dynamic self,
  # Object.[], singleton alias [] new, Warning[:deprecated], Dir.new(".").class,
  # Hash subclass def self.new = self & included module self.class,
  # Capturer#== stealing MyHash.new.class, and unboxed param silent coercion.
  v620_g_dyn_src = File.join(dir, "v620_g_dyn.rb")
  v620_g_dyn_bin = File.join(dir, "v620_g_dyn")
  File.write(v620_g_dyn_src, <<~'RUBY')
    class V620DynBase
      def self.[](x) = [self, self.name, x]
    end
    def v620_make_dyn = Class.new(V620DynBase)
    def v620_g_dyn(c, x) = c[x]
    d = v620_make_dyn
    r = v620_g_dyn(d, 5)
    p [:v620_gdyn, r[0] == d, r[1], r[2], v620_g_dyn([10, 20], 1)]
  RUBY
  v620_g_dyn_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v620_g_dyn_src, "-o", v620_g_dyn_bin, err: [:child, :out]], &:read)

  v620_g_obj_src = File.join(dir, "v620_g_obj.rb")
  v620_g_obj_c = File.join(dir, "v620_g_obj.c")
  File.write(v620_g_obj_src, <<~'RUBY')
    class Object; def self.[](x) = [:obj, x]; end
    def v620_g_obj(c, x) = c[x]
    p [v620_g_obj(Integer, 1), v620_g_obj([10, 20], 1)]
  RUBY
  v620_g_obj_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v620_g_obj_src, "-o", v620_g_obj_c, err: [:child, :out]], &:read)

  v620_g_alias_src = File.join(dir, "v620_g_alias.rb")
  v620_g_alias_c = File.join(dir, "v620_g_alias.c")
  File.write(v620_g_alias_src, <<~'RUBY')
    class << Array; alias [] new; end
    def v620_g_alias(c, x) = c[x]
    p [v620_g_alias(Array, 3), v620_g_alias([10, 20], 1)]
  RUBY
  v620_g_alias_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v620_g_alias_src, "-o", v620_g_alias_c, err: [:child, :out]], &:read)

  v620_g_warn_src = File.join(dir, "v620_g_warn.rb")
  v620_g_warn_bin = File.join(dir, "v620_g_warn")
  File.write(v620_g_warn_src, <<~'RUBY')
    def v620_g_warn(c, k) = c[k]
    p [:v620_gwarn, v620_g_warn(Warning, :deprecated), v620_g_warn([10, 20], 1)]
  RUBY
  v620_g_warn_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v620_g_warn_src, "-o", v620_g_warn_bin, err: [:child, :out]], &:read)

  v620_g_warnself_src = File.join(dir, "v620_g_warnself.rb")
  v620_g_warnself_bin = File.join(dir, "v620_g_warnself")
  File.write(v620_g_warnself_src, <<~'RUBY')
    module Warning
      $v620_wself = self
    end
    def v620_g_warnself(c, k) = c[k]
    p [:v620_gws, v620_g_warnself(Array, 1), v620_g_warnself($v620_wself, :deprecated), v620_g_warnself([10, 20], 1)]
  RUBY
  v620_g_warnself_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v620_g_warnself_src, "-o", v620_g_warnself_bin, err: [:child, :out]], &:read)

  v620_g_dircls_src = File.join(dir, "v620_g_dircls.rb")
  v620_g_dircls_c = File.join(dir, "v620_g_dircls.c")
  File.write(v620_g_dircls_src, <<~'RUBY')
    def v620_g_dircls(c, a) = c[a]
    p [v620_g_dircls(Array, 1), v620_g_dircls(Dir.new(".").class, "/nonexistent_v620_*")]
  RUBY
  v620_g_dircls_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v620_g_dircls_src, "-o", v620_g_dircls_c, err: [:child, :out]], &:read)

  v620_g_selfcm_src = File.join(dir, "v620_g_selfcm.rb")
  v620_g_selfcm_bin = File.join(dir, "v620_g_selfcm")
  File.write(v620_g_selfcm_src, <<~'RUBY')
    class V620SelfHash < Hash
      def self.new = self
    end
    def v620_g_selfcm(c, a) = c[a]
    r = v620_g_selfcm(V620SelfHash.new, { a: 1 })
    p [:v620_gscm, r.is_a?(V620SelfHash), r[:a], v620_g_selfcm([10, 20], 1)]
  RUBY
  v620_g_selfcm_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v620_g_selfcm_src, "-o", v620_g_selfcm_bin, err: [:child, :out]], &:read)

  v620_g_modcls_src = File.join(dir, "v620_g_modcls.rb")
  v620_g_modcls_bin = File.join(dir, "v620_g_modcls")
  File.write(v620_g_modcls_src, <<~'RUBY')
    module V620ClsMod
      def leak_cls = self.class
    end
    class V620ModHash < Hash
      include V620ClsMod
    end
    def v620_g_modcls(c, a) = c[a]
    r = v620_g_modcls(V620ModHash.new.leak_cls, { a: 2 })
    p [:v620_gmcls, r.is_a?(V620ModHash), r[:a], v620_g_modcls([10, 20], 1)]
  RUBY
  v620_g_modcls_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v620_g_modcls_src, "-o", v620_g_modcls_bin, err: [:child, :out]], &:read)

  v620_g_cap_src = File.join(dir, "v620_g_cap.rb")
  v620_g_cap_c = File.join(dir, "v620_g_cap.c")
  File.write(v620_g_cap_src, <<~'RUBY')
    class V620Capturer
      def initialize = (@stolen = nil)
      def stolen = @stolen
      def ==(other)
        @stolen = other
        false
      end
    end
    class V620CapHash < Hash; end
    cap = V620Capturer.new
    eq = (cap == V620CapHash.new.class)
    def v620_g_cap(c, a) = c[a]
    r = v620_g_cap(cap.stolen, { a: 3 })
    p [:v620_gcap, eq, r.is_a?(V620CapHash), r[:a], v620_g_cap(Array, 9), v620_g_cap([10, 20], 1)]
  RUBY
  v620_g_cap_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v620_g_cap_src, "-o", v620_g_cap_c, err: [:child, :out]], &:read)

  v620_g_coerce_src = File.join(dir, "v620_g_coerce.rb")
  v620_g_coerce_bin = File.join(dir, "v620_g_coerce")
  File.write(v620_g_coerce_src, <<~'RUBY')
    class V620FltCls
      #: (Float) -> Array[untyped]
      def self.[](x) = [x, x.class.name]
    end
    def v620_g_coerce(c, i) = c[i]
    # V620FltCls is a class value reaching v620_g_coerce while its parameter stays
    # unboxed Float: LIR must decline rather than silently coercing TY_INT -> TY_FLOAT.
    flt_or_arr = ARGV.size > 99 ? V620FltCls : Array
    p [:v620_gco, V620FltCls[1.5], v620_g_coerce([10, 20], 1), v620_g_coerce(flt_or_arr, 5)]
  RUBY
  v620_g_coerce_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v620_g_coerce_src, "-o", v620_g_coerce_bin, err: [:child, :out]], &:read)

  v620_guards_ok =
    v620_g_hsub_tr.lines.any? { |l| l.include?("method v620_g_hsub ") && l.include?("backend=legacy") } &&
    v620_g_struct_tr.lines.any? { |l| l.include?("method v620_g_struct ") && l.include?("backend=legacy") } &&
    v620_g_dir_tr.lines.any? { |l| l.include?("method v620_g_dir ") && l.include?("backend=legacy") } &&
    v620_g_priv_tr.lines.any? { |l| l.include?("method v620_g_priv ") && l.include?("backend=legacy") } &&
    v620_g_arr_tr.lines.any? { |l| l.include?("method v620_g_arr ") && l.include?("backend=legacy") } &&
    v620_g_dyn_tr.lines.any? { |l| l.include?("method v620_g_dyn ") && l.include?("backend=legacy") } &&
    v620_g_obj_tr.lines.any? { |l| l.include?("method v620_g_obj ") && l.include?("backend=legacy") } &&
    v620_g_alias_tr.lines.any? { |l| l.include?("method v620_g_alias ") && l.include?("backend=legacy") } &&
    v620_g_warn_tr.lines.any? { |l| l.include?("method v620_g_warn ") && l.include?("backend=legacy") } &&
    v620_g_warnself_tr.lines.any? { |l| l.include?("method v620_g_warnself ") && l.include?("backend=legacy") } &&
    v620_g_dircls_tr.lines.any? { |l| l.include?("method v620_g_dircls ") && l.include?("backend=legacy") } &&
    v620_g_selfcm_tr.lines.any? { |l| l.include?("method v620_g_selfcm ") && l.include?("backend=legacy") } &&
    v620_g_modcls_tr.lines.any? { |l| l.include?("method v620_g_modcls ") && l.include?("backend=legacy") } &&
    v620_g_cap_tr.lines.any? { |l| l.include?("method v620_g_cap ") && l.include?("backend=legacy") } &&
    v620_g_coerce_tr.lines.any? { |l| l.include?("method v620_g_coerce ") && l.include?("backend=legacy") }
  puts "v620_guards_ok=#{v620_guards_ok}"
  v620_g_pairs = [
    [v620_g_hsub_src, v620_g_hsub_bin],
    [v620_g_struct_src, v620_g_struct_bin],
    [v620_g_priv_src, v620_g_priv_bin],
    [v620_g_dyn_src, v620_g_dyn_bin],
    [v620_g_warn_src, v620_g_warn_bin],
    [v620_g_warnself_src, v620_g_warnself_bin],
    [v620_g_selfcm_src, v620_g_selfcm_bin],
    [v620_g_modcls_src, v620_g_modcls_bin],
    [v620_g_coerce_src, v620_g_coerce_bin],
  ]
  v620_g_outs = []
  v620_g_match = v620_g_pairs.all? do |src, bin|
    o = IO.popen([bin], &:read)
    g2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [bin], &:read)
    cr = IO.popen([RbConfig.ruby, "--enable=frozen-string-literal", src], &:read)
    v620_g_outs << o
    o == g2 && o == cr
  end
  puts "v620_guard_gc2_cruby_match=#{v620_g_match}"
  v620_g_outs.each { |o| puts o }

  # v6.21: private arms in cplan_poly_user_switch (LIR_TERM_RAISE_NOMETHOD is_private,
  # PPF_KEY_CLSV via LIR_OBJ_CLS_ID), dynamic TY_INT/RK_OPT/TY_SYMBOL case expressions,
  # value-position IP_RANGE_EACH returning LIR_RANGE_NEW, TY_RANGE key in CPI_POLY_KEY,
  # and BP_POLY_ABS (abs / magnitude).
  v621_fixture = <<~'RUBY'
    class V621PubA
      def ping0 = :a0
      def ping2(x, y) = [:a2, x, y]
    end
    class V621PubB
      def ping0 = :b0
      def ping2(x, y) = [:b2, x, y]
    end
    class V621PrivC
      private
      def ping0 = :c0
      def ping2(x, y) = [:c2, x, y]
      def only_priv(x) = x + 1
    end
    class V621Other
    end

    def v621_poly_priv_0(x)
      x.ping0
    end

    def v621_poly_priv_2(x, a, b)
      x.ping2(a, b)
    end

    def v621_poly_priv_all(x, a)
      x.only_priv(a)
    end

    def v621_log_i(log, tag, v)
      log.push(tag)
      v
    end

    def v621_log_oi(log, tag, v)
      log.push(tag)
      v
    end

    def v621_log_s(log, tag, v)
      log.push(tag)
      v
    end

    def v621_expr_case_int(x, a, b, log)
      case x
      when v621_log_i(log, :w1, a)
        :hit_a
      when 10..15, v621_log_i(log, :w2, b)
        :hit_rng_or_b
      else
        :miss
      end
    end

    def v621_expr_case_opt(h, k, k1, k2, log)
      case h[k]
      when v621_log_oi(log, :o1, h[k1])
        :hit_k1
      when 10..15, v621_log_oi(log, :o2, h[k2])
        :hit_rng_or_k2
      else
        :miss
      end
    end

    def v621_expr_case_sym(s, s1, s2, log)
      case s
      when v621_log_s(log, :s1, s1)
        :hit_s1
      when v621_log_s(log, :s2, s2)
        :hit_s2
      else
        :miss
      end
    end

    def v621_range_each_val(lo, hi, excl, stop_at)
      sum = 0
      r = if excl
        (lo...hi).each do |i|
          break sum if i == stop_at
          sum += i
        end
      else
        (lo..hi).each do |i|
          break sum if i == stop_at
          sum += i
        end
      end
      [r, sum]
    end

    def v621_range_var_each_val(r)
      sum = 0
      res = r.each { |i| sum += i }
      [res, sum]
    end

    def v621_poly_range_key(x, r)
      x[r]
    end

    def v621_poly_abs(x)
      [x.abs, x.magnitude]
    end

    def v621_poly_mag_only(x)
      x.magnitude
    end

    a = V621PubA.new
    b = V621PubB.new
    c = V621PrivC.new
    o = V621Other.new
    e_p0 = begin
      v621_poly_priv_0(c)
    rescue NoMethodError => e
      [:nme, e.name, e.receiver.class.name, e.args, e.message.include?("private method")]
    end
    e_p2 = begin
      v621_poly_priv_2(c, "hello" + "_1", "world" + "_2")
    rescue NoMethodError => e
      [:nme, e.name, e.receiver.class.name, e.args, e.message.include?("private method")]
    end
    e_cls = begin
      v621_poly_priv_0(V621PubA)
    rescue NoMethodError => e
      [:nme, e.name, e.receiver == V621PubA, e.message.include?("undefined method")]
    end
    e_oth = begin
      v621_poly_priv_0(o)
    rescue NoMethodError => e
      [:nme, e.name, e.receiver.class.name, e.message.include?("undefined method")]
    end
    e_all = begin
      v621_poly_priv_all(c, "arg" + "_x")
    rescue NoMethodError => e
      [:nme, e.name, e.receiver.class.name, e.args, e.message.include?("private method")]
    end
    e_all_o = begin
      v621_poly_priv_all(o, "arg" + "_y")
    rescue NoMethodError => e
      [:nme, e.name, e.receiver.class.name, e.message.include?("undefined method")]
    end
    p [:v621_priv, v621_poly_priv_0(a), v621_poly_priv_0(b), v621_poly_priv_2(a, "p", "q"),
       v621_poly_priv_2(b, 1, 2), e_p0, e_p2, e_cls, e_oth, e_all, e_all_o]

    l1 = []; r1 = v621_expr_case_int(5, 5, 20, l1)
    l2 = []; r2 = v621_expr_case_int(12, 5, 20, l2)
    l3 = []; r3 = v621_expr_case_int(20, 5, 20, l3)
    l4 = []; r4 = v621_expr_case_int(99, 5, 20, l4)
    p [:v621_ci, [r1, l1], [r2, l2], [r3, l3], [r4, l4]]

    hm = { "a" => 0, "b" => 12, "c" => 20 }
    lo1 = []; ro1 = v621_expr_case_opt(hm, "miss", "miss2", "c", lo1)
    lo2 = []; ro2 = v621_expr_case_opt(hm, "miss", "a", "c", lo2)
    lo3 = []; ro3 = v621_expr_case_opt(hm, "a", "miss", "a", lo3)
    lo4 = []; ro4 = v621_expr_case_opt(hm, "b", "a", "c", lo4)
    lo5 = []; ro5 = v621_expr_case_opt(hm, "c", "a", "c", lo5)
    p [:v621_co, [ro1, lo1], [ro2, lo2], [ro3, lo3], [ro4, lo4], [ro5, lo5]]

    ls1 = []; rs1 = v621_expr_case_sym(:foo, :foo, :bar, ls1)
    ls2 = []; rs2 = v621_expr_case_sym(:bar, :foo, :bar, ls2)
    ls3 = []; rs3 = v621_expr_case_sym(:baz, :foo, :bar, ls3)
    p [:v621_cs, [rs1, ls1], [rs2, ls2], [rs3, ls3]]

    p [:v621_rng, v621_range_each_val(1, 4, false, -1), v621_range_each_val(1, 4, true, -1),
       v621_range_each_val(1, 5, false, 3), v621_range_var_each_val(2..4)]

    rh = { (1..2) => :hit }
    p [:v621_rkey, v621_poly_range_key(0b110110, 1..3), v621_poly_range_key("abcdef", 1..3),
       v621_poly_range_key("abcdef", 1...3), v621_poly_range_key([10, 20, 30, 40], 1..2),
       v621_poly_range_key(rh, 1..2)]

    e_abs_s = begin; v621_poly_abs("hi"); rescue NoMethodError => e; [:abs_nme, e.name]; end
    e_abs_n = begin; v621_poly_abs(nil); rescue NoMethodError => e; [:abs_nil_nme, e.name]; end
    e_mag_s = begin; v621_poly_mag_only("hi"); rescue NoMethodError => e; [:mag_nme, e.name, e.message.include?("magnitude")]; end
    e_mag_n = begin; v621_poly_mag_only(nil); rescue NoMethodError => e; [:mag_nil_nme, e.name, e.message.include?("magnitude")]; end
    neg_big = -(1 << 80)
    neg_brat = Rational(-(1 << 80), 3)
    p [:v621_abs, v621_poly_abs(-7), v621_poly_abs(0), v621_poly_abs(5),
       v621_poly_abs(-2.5), v621_poly_abs(3.25), v621_poly_abs(neg_big),
       v621_poly_abs(neg_brat), v621_poly_mag_only(-9), e_abs_s, e_abs_n, e_mag_s, e_mag_n]
  RUBY
  v621src = File.join(dir, "v621_slice.rb")
  v621bin = File.join(dir, "v621_slice")
  File.write(v621src, v621_fixture)
  v621trace = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v621src, "-o", v621bin, err: [:child, :out]], &:read)
  v621_all_lir = %w[v621_poly_priv_0 v621_poly_priv_2 v621_poly_priv_all
                    v621_expr_case_int v621_expr_case_opt v621_expr_case_sym
                    v621_range_each_val
                    v621_poly_range_key v621_poly_abs v621_poly_mag_only].all? do |m|
    v621trace.lines.any? { |l| l.include?("method #{m} ") && l.include?("backend=lir") }
  end
  puts "v621_all_lir=#{v621_all_lir}"
  v621out = IO.popen([v621bin], &:read)
  v621gc2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [v621bin], &:read)
  v621cr = IO.popen([RbConfig.ruby, "--enable=frozen-string-literal", v621src], &:read)
  puts "v621_gc2_cruby_match=#{v621out == v621gc2 && v621out == v621cr}"
  puts v621out

  # v6.21 negative soundness guards:
  # 1. Literal `self.priv_m` must NOT be treated as a private raise.
  # 2. Protected arm on poly switch must decline and allow same-hierarchy calls.
  # 3. Dynamic case with reopened Integer#===, NilClass#===, Symbol#===, or *splat must decline.
  # 4. Reopened Integer#abs and user def abs must decline BP_POLY_ABS.
  v621_g_self_src = File.join(dir, "v621_g_self.rb")
  v621_g_self_bin = File.join(dir, "v621_g_self")
  File.write(v621_g_self_src, <<~'RUBY')
    class V621SelfBase
      def v621_g_self_call = self.secret
      private
      def secret = :base_secret
    end
    class V621SelfSub < V621SelfBase
      private
      def secret = :sub_secret
    end
    p [:v621_gself, V621SelfBase.new.v621_g_self_call, V621SelfSub.new.v621_g_self_call]
  RUBY
  v621_g_self_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v621_g_self_src, "-o", v621_g_self_bin, err: [:child, :out]], &:read)

  v621_g_prot_src = File.join(dir, "v621_g_prot.rb")
  v621_g_prot_bin = File.join(dir, "v621_g_prot")
  File.write(v621_g_prot_src, <<~'RUBY')
    class V621ProtA
      def v621_g_prot(x) = x.pm
      protected
      def pm = :pa
    end
    class V621ProtB
      def pm = :pb
    end
    p [:v621_gprot, V621ProtA.new.v621_g_prot(V621ProtA.new), V621ProtA.new.v621_g_prot(V621ProtB.new)]
  RUBY
  v621_g_prot_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v621_g_prot_src, "-o", v621_g_prot_bin, err: [:child, :out]], &:read)

  v621_g_ieqq_src = File.join(dir, "v621_g_ieqq.rb")
  v621_g_ieqq_c = File.join(dir, "v621_g_ieqq.c")
  File.write(v621_g_ieqq_src, <<~'RUBY')
    class Integer
      def ===(o) = (self + 1 == o)
    end
    def v621_g_ieqq(x, a)
      case x
      when a
        :hit
      else
        :miss
      end
    end
    p [:v621_gieqq, v621_g_ieqq(5, 4), v621_g_ieqq(5, 5)]
  RUBY
  v621_g_ieqq_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v621_g_ieqq_src, "-o", v621_g_ieqq_c, err: [:child, :out]], &:read)

  v621_g_neqq_src = File.join(dir, "v621_g_neqq.rb")
  v621_g_neqq_c = File.join(dir, "v621_g_neqq.c")
  File.write(v621_g_neqq_src, <<~'RUBY')
    class NilClass
      def ===(o) = (o == 0)
    end
    def v621_g_neqq(h, k, k1)
      case h[k]
      when h[k1]
        :hit
      else
        :miss
      end
    end
    hm = { "z" => 0 }
    p [:v621_gneqq, v621_g_neqq(hm, "z", "miss"), v621_g_neqq(hm, "miss", "miss")]
  RUBY
  v621_g_neqq_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v621_g_neqq_src, "-o", v621_g_neqq_c, err: [:child, :out]], &:read)

  v621_g_seqq_src = File.join(dir, "v621_g_seqq.rb")
  v621_g_seqq_c = File.join(dir, "v621_g_seqq.c")
  File.write(v621_g_seqq_src, <<~'RUBY')
    class Symbol
      def ===(o) = (self != o)
    end
    def v621_g_seqq(s, a)
      case s
      when a
        :hit
      else
        :miss
      end
    end
    p [:v621_gseqq, v621_g_seqq(:a, :b), v621_g_seqq(:a, :a)]
  RUBY
  v621_g_seqq_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v621_g_seqq_src, "-o", v621_g_seqq_c, err: [:child, :out]], &:read)

  v621_g_splat_src = File.join(dir, "v621_g_splat.rb")
  v621_g_splat_bin = File.join(dir, "v621_g_splat")
  File.write(v621_g_splat_src, <<~'RUBY')
    def v621_g_splat(x, arr)
      case x
      when *arr
        :hit
      else
        :miss
      end
    end
    p [:v621_gsplat, v621_g_splat(2, [1, 2, 3]), v621_g_splat(9, [1, 2, 3])]
  RUBY
  v621_g_splat_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v621_g_splat_src, "-o", v621_g_splat_bin, err: [:child, :out]], &:read)

  v621_g_abs_src = File.join(dir, "v621_g_abs.rb")
  v621_g_abs_bin = File.join(dir, "v621_g_abs")
  File.write(v621_g_abs_src, <<~'RUBY')
    class V621Vec
      def initialize(v) = (@v = v)
      def abs = @v * 10
    end
    def v621_g_abs(x) = x.abs
    p [:v621_gabs, v621_g_abs(V621Vec.new(3)), v621_g_abs(-4)]
  RUBY
  v621_g_abs_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v621_g_abs_src, "-o", v621_g_abs_bin, err: [:child, :out]], &:read)

  v621_g_numsub_src = File.join(dir, "v621_g_numsub.rb")
  v621_g_numsub_bin = File.join(dir, "v621_g_numsub")
  File.write(v621_g_numsub_src, <<~'RUBY')
    class V621MyNum < Numeric
      def initialize(v) = (@v = v)
      def v = @v
      def <(o) = (@v < o)
      def -@ = V621MyNum.new(-@v)
    end
    def v621_g_numsub(x) = x.abs
    p [:v621_gnumsub, v621_g_numsub(V621MyNum.new(-7)).v, v621_g_numsub(-4)]
  RUBY
  v621_g_numsub_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v621_g_numsub_src, "-o", v621_g_numsub_bin, err: [:child, :out]], &:read)

  v621_g_mag_src = File.join(dir, "v621_g_mag.rb")
  v621_g_mag_bin = File.join(dir, "v621_g_mag")
  File.write(v621_g_mag_src, <<~'RUBY')
    class Integer
      def abs = 777
    end
    def v621_g_mag(x) = x.magnitude
    p [:v621_gmag, v621_g_mag(-3), v621_g_mag(-2.5)]
  RUBY
  v621_g_mag_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v621_g_mag_src, "-o", v621_g_mag_bin, err: [:child, :out]], &:read)

  v621_g_ie_priv_src = File.join(dir, "v621_g_ie_priv.rb")
  v621_g_ie_priv_bin = File.join(dir, "v621_g_ie_priv")
  File.write(v621_g_ie_priv_src, <<~'RUBY')
    class V621IePub
      def secret = :pub
    end
    class V621IePriv
      private
      def secret = :priv
    end
    def v621_g_ie_priv(x)
      x.instance_eval { secret }
    end
    p [:v621_giep, v621_g_ie_priv(V621IePub.new), v621_g_ie_priv(V621IePriv.new)]
  RUBY
  v621_g_ie_priv_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "--check-lir-effects", v621_g_ie_priv_src, "-o", v621_g_ie_priv_bin, err: [:child, :out]], &:read)

  v621_g_cmp_src = File.join(dir, "v621_g_cmp.rb")
  v621_g_cmp_c = File.join(dir, "v621_g_cmp.c")
  File.write(v621_g_cmp_src, <<~'RUBY')
    class Integer
      def <=>(o) = 0
    end
    def v621_g_cmp(x, a)
      case x
      when 1..5, a
        :hit
      else
        :miss
      end
    end
    p [:v621_gcmp, v621_g_cmp(99, 2)]
  RUBY
  v621_g_cmp_tr = IO.popen(["bin/spinel", "--lir", "--lir-trace", "-c", v621_g_cmp_src, "-o", v621_g_cmp_c, err: [:child, :out]], &:read)

  v621_guards_ok =
    v621_g_prot_tr.lines.any? { |l| l.include?("method v621_g_prot ") && l.include?("backend=legacy") } &&
    v621_g_ieqq_tr.lines.any? { |l| l.include?("method v621_g_ieqq ") && l.include?("backend=legacy") } &&
    v621_g_neqq_tr.lines.any? { |l| l.include?("method v621_g_neqq ") && l.include?("backend=legacy") } &&
    v621_g_seqq_tr.lines.any? { |l| l.include?("method v621_g_seqq ") && l.include?("backend=legacy") } &&
    v621_g_splat_tr.lines.any? { |l| l.include?("method v621_g_splat ") && l.include?("backend=legacy") } &&
    v621_g_abs_tr.lines.any? { |l| l.include?("method v621_g_abs ") && l.include?("backend=legacy") } &&
    v621_g_numsub_tr.lines.any? { |l| l.include?("method v621_g_numsub ") && l.include?("backend=legacy") } &&
    v621_g_mag_tr.lines.any? { |l| l.include?("method v621_g_mag ") && l.include?("backend=legacy") } &&
    v621_g_cmp_tr.lines.any? { |l| l.include?("method v621_g_cmp ") && l.include?("backend=legacy") }
  puts "v621_guards_ok=#{v621_guards_ok}"
  v621_g_pairs = [
    [v621_g_self_src, v621_g_self_bin],
    [v621_g_prot_src, v621_g_prot_bin],
    [v621_g_splat_src, v621_g_splat_bin],
    [v621_g_abs_src, v621_g_abs_bin],
    [v621_g_numsub_src, v621_g_numsub_bin],
    [v621_g_mag_src, v621_g_mag_bin],
    [v621_g_ie_priv_src, v621_g_ie_priv_bin],
  ]
  v621_g_outs = []
  v621_g_match = v621_g_pairs.all? do |src, bin|
    o = IO.popen([bin], &:read)
    g2 = IO.popen({ "SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1" }, [bin], &:read)
    cr = IO.popen([RbConfig.ruby, "--enable=frozen-string-literal", src], &:read)
    v621_g_outs << o
    o == g2 && o == cr
  end
  puts "v621_guard_gc2_cruby_match=#{v621_g_match}"
  v621_g_outs.each { |o| puts o }
end
