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
  alias x y
end
def change(t)
  v = (t.x = 7)
  [t.x, v, t.both]
end
p change(Parent.new), change(Child.new)
