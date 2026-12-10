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
RUBY

FROZEN_FIXTURE = <<~'RUBY'
  # frozen_string_literal: true
  def make_frozen_str
    "hello"
  end
  p [:fzl, make_frozen_str, make_frozen_str.frozen?, make_frozen_str.equal?(make_frozen_str)]
RUBY

Dir.mktmpdir("spinel_lir_") do |dir|
  src = File.join(dir, "prog.rb")
  bin = File.join(dir, "prog")
  File.write(src, FIXTURE)

  # 1. Verify --dump-lir lowers all target methods and marks GC roots.
  dump = IO.popen(["bin/spinel", "--dump-lir", src], &:read)
  funcs = dump.lines.select { |l| l.start_with?("func ") }.map { |l| l.strip }
  puts "=== lowered funcs (#{funcs.size}) ==="
  funcs.each { |f| puts f }

  has_root = dump.include?("[root]")
  puts "has_computed_roots=#{has_root}"

  # 2. Compile with --lir and run native binary.
  ok = system("bin/spinel", "--lir", src, "-o", bin, out: File::NULL, err: File::NULL)
  puts "compile_ok=#{ok}"
  out = IO.popen([bin], &:read)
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
end
