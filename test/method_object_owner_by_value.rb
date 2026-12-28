# Which method a Method made on a value of any class names: its owner, arity and
# parameters are those of the def the value's class finds, a subclass's ahead of
# its superclass's and a module's ahead of Object's.
def t
  yield
rescue NameError => e
  [e.class, e.message]
end

module Comparable; def tag(a) = [:comparable, a]; end
module Enumerable; def tag(a, b) = [:enumerable, a, b]; end
class Numeric; def tag(a, b = 1) = [:numeric, a]; end
class Integer; def tag(*a) = [:integer, a]; end
class Module; def tag(a, k: 1) = [:module, a, k]; end
class Object; def tag = :object; end

class Plain; end
def v(i) = [5, 1.5, 3r, "s", [1], { a: 1 }, (1..2), String, nil, true, /a/, Plain.new, proc {}][i]

13.times { |i| p t { v(i).method(:tag).owner } }
13.times { |i| p t { v(i).method(:tag).arity } }
13.times { |i| p t { v(i).method(:tag).parameters } }

# a value whose class has the name from nowhere
class Proc; def only_proc(a) = [:proc, a]; end
class Exception; def only_exc = :exc; end
def w(i) = [proc {}, ArgumentError.new("a"), 1, "s", nil, Plain.new][i]
6.times { |i| p t { w(i).method(:only_proc).owner } }
[1, 2, 3, 4, 5].each { |i| p t { w(i).method(:only_exc).owner } }

# one builtin's own method, where another class redefines the name
class NilClass; def to_s = "none"; end
def x(i) = [nil, true, false, 7][i]
4.times { |i| p x(i).method(:to_s).owner, x(i).method(:to_s).call }

# a def that is gone when the Method is made
class TrueClass; def gone(a) = [:gone, a]; end
p t { x(1).method(:gone).call(1) }
class TrueClass; remove_method :gone; end
p t { x(1).method(:gone) }
