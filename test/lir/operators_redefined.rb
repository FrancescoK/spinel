class Integer
  def +(o) = 42
  undef_method :-
end
class Object
  def nil? = 7
end
def add(a, b) = a + b
def sub(a, b) = a - b
def mul(a, b) = a * b
def nn(a) = a.nil?
p add(1, 2), mul(3, 4), nn(3)
begin; sub(3, 1); rescue NoMethodError => e; p e.message; end
