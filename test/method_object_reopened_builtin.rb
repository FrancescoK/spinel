# what a Method of a value whose class only the run tells says of itself, in a program that reopens builtin classes
class Object; def tag(a, b = 0) = [:o, a]; end
class String; def tag(a) = [:s, a]; end
class TrueClass; def tag(x) = [:t, x]; end
class Integer
  def opt(x = 1, k: 0) = "i#{x}#{k}"
  def only(x) = [:only, x]
  private def pv(x) = [:pi, x]
end
class String
  def opt(x = 1, k: 0) = "s#{x}#{k}"
  def pv(x) = [:ps, x]
end
class TrueClass
  def opt(x = 1, k: 0) = "t#{x}#{k}"
  def only(x) = [:only, x]
  private def pv(x) = [:pt, x]
end
class FalseClass
  def opt(x = 1, k: 0) = "f#{x}#{k}"
  def pv(x) = [:pf, x]
end
def v(i) = ["s", 5, :y, nil, 1.5, true, false][i]
def big(n) = n > 1
def held(x) = x.method(:tag)
def through(m) = m.call(k: 7)
def try
  yield
rescue NameError => e
  [e.class, e.message, e.name]
end

# the class's own def, or Object's
7.times do |i|
  m = v(i).method(:tag)
  p [m.owner, m.arity, m.parameters, m.unbind.class, m.call(i)]
end
2.times { |i| m = big(i * 2).method(:tag); p [m.owner, m.arity, m.parameters, m.receiver] }
p held(big(2)).owner, held(big(0)).owner, held(v(0)).arity, held(v(1)).arity

# passed as a block (an UncaughtThrowError has a `tag` that takes nothing)
def each_way(x) = [x.method(:tag).call(1), [2].map(&x.method(:tag))]
p each_way(big(2)), each_way(big(0)), each_way(v(0)), each_way(v(3))

# keywords through a parameter
p through(v(0).method(:opt)), through(v(1).method(:opt))
p through(big(2).method(:opt)), through(big(0).method(:opt))

# a class that lacks the name, or keeps it private
7.times { |i| p try { v(i).method(:only).arity } }
2.times { |i| p try { big(i * 2).method(:only).arity } }
[0, 1, 5, 6].each { |i| p try { v(i).public_method(:pv).call(1) } }
2.times { |i| p try { big(i * 2).public_method(:pv).call(1) } }
