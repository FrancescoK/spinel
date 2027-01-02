# Regression test for CRCS_REL_CMP and CRCS_TIME_CIVIL in call_plan.c:
# - Reopened FalseClass#< (CP_SWITCH with only one boolean side defining `<`)
# - Reopened Proc#< (both non-yielding and yielding with a block)
# - Rational / Complex / Symbol relational comparisons
# - Missing nested constant M::Time.new(1..8) raising NameError, not refused

class FalseClass
  def <(other)
    other == 1
  end
end

class Proc
  def <(other)
    block_given? ? yield(call(other)) : call(other)
  end
end

def pick_bool(flag)
  flag ? true : false
end

b = pick_bool(false)
puts(b < 1)
puts(b < 2)

p1 = ->(x) { x > 0 }
puts(p1 < 5)
puts(p1.<(5) { |v| v ? "yes" : "no" })

puts(Rational(1, 2) < 1)
puts(Rational(1, 2) <= Rational(3, 4))
puts(Rational(1, 2) < 0.75)
puts(Rational(1, 2) < (1 << 80))
begin
  puts(Rational(1, 2) < "x")
rescue ArgumentError
  puts "rat_ae"
end
begin
  puts(Complex(1, 1) < 2)
rescue StandardError
  puts "cplx_err"
end

puts(:a < :b)
puts(:a.<(:b) { })

module M; end
begin
  M::Time.new(1..8)
rescue NameError
  puts "m_time_ne"
end
