# A builtin method an undef takes away, called on boxed and typed values before and after it runs
def try
  p yield
rescue NoMethodError => e
  puts e.message
end
def eq(a, b) = a == b
def cmp(a, b) = a <=> b
def an(a, b) = a & b
def up(a) = a.upcase
def sz(a) = a.size
def all
  try { eq(true, false) }
  try { eq(false, true) }
  try { eq(1, 1) }
  try { eq("a", "a") }
  try { cmp(nil, nil) }
  try { cmp(1, 2) }
  try { cmp("a", "b") }
  try { an(nil, 1) }
  try { an(6, 3) }
  try { an(true, 1) }
  try { up("x") }
  try { up(:x) }
  try { sz([1]) }
  try { sz("abc") }
  try { sz({ a: 1 }) }
  try { true == false }
  try { nil <=> nil }
end
all
class TrueClass
  undef_method :==
  undef_method :&
end
all
class NilClass
  undef_method :<=>
  undef_method :&
end
class Array
  undef_method :size
end
all
if Time.now.year > 2000
  class Integer
    undef_method :&
    undef_method :<=>
  end
  class Symbol
    undef_method :upcase
  end
end
all
class Integer
  def &(o) = [:mine, o]
end
all
