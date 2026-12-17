class Base
  def x=(n)
    @x = n + 10
  end
  def value = @x
end
class Derived < Base
  attr_writer :x
end
def write(obj, n)
  obj.x = n
end
a = Base.new
b = Derived.new
p write(a, 2), write(b, 5), a.value, b.value
