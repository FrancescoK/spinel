class Root
  attr_accessor :x, :y
  def initialize
    @x = 1
  end
end
class Leaf < Root
  def initialize
    @y = 3
  end
end
def put(a,x)
  a.x = x
end
def get(a)
  a.x
end
def before(a)
  p a.instance_variables, a.instance_variable_defined?(:@x), get(a)
  p put(a, 2), get(a), a.instance_variables, a.instance_variable_defined?(:@x)
end
before(Root.new)
before(Leaf.new)
