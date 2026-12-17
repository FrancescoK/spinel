class A
  def initialize(x)
    @x = x
  end
end
class B < A
  def ==(o) = true
end
def different(a,b)
  a != b
end
def same(a,b)
  a == b
end
a=A.new(4)
b=B.new(5)
p different(a,b), different(b,a), same(a,b), same(b,a), same(b,nil)
