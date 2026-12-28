# A wrapper that hands its call on, over an Array written empty, passes the argument where it was given no block.
class Wrapper
  def initialize(target) = @target = target
  def forward(name, *args, &block)
    held = block && proc { |*x| block.call(*x) }
    @target.send(name, *args, &held)
  end
end
list = []
w = Wrapper.new(list)
p w.forward(:any?, 1), w.forward(:sum, 1), w.forward(:count, 1)
