class Root
  attr_accessor :str
  def initialize
    @str = "base"
  end
end
class Leaf < Root
end
def write(obj, x)
  obj.str = x
end
def on_frozen(obj)
  write(obj, "after")
rescue FrozenError => e
  p e.receiver.equal?(obj), e.message.start_with?("can't modify frozen " + obj.class.name)
end
on_frozen(Root.new.freeze)
on_frozen(Leaf.new.freeze)
