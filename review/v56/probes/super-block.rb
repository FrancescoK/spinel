class Parent
  def f(k)
    block_given? ? yield(k) : 0
  end
end
class Child < Parent
  def f(k)
    k += 2
    super
  end
end
p Child.new.f(2) { |x| x + 6 }, Child.new.f(3)
