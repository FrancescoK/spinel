class Parent
  attr_accessor :x, :y
  def initialize
    @x = 1
    @y = 2
  end
  def both = [@x, @y]
end
class Child < Parent
  alias x= y=
end
def assign(t, v)
  t.x = v
end
p1 = Parent.new
p2 = Child.new
p assign(p1, 7), p1.both, assign(p2, 8), p2.both
