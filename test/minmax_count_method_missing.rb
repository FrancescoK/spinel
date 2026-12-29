# A class with a method_missing and no Enumerable takes min and max with a count and a block there, written or sent,
# and a class with only a to_a has neither method.
class Forward
  def initialize(target) = @target = target
  def method_missing(name, *args, &block) = @target.send(name, *args, &block)
  def respond_to_missing?(name, all = false) = true
end
class Listed
  def to_a = [4, 5]
end
f = Forward.new([3, 1, 2])
p f.min(2) { |a, b| b <=> a }
p f.max(2) { |a, b| b <=> a }
p f.send(:min, 2) { |a, b| b <=> a }
p f.public_send("max", 1) { |a, b| a <=> b }
def ask(r, name, list, block) = r.send(name, *list, &block)
order = [proc { |a, b| b <=> a }, nil]
[[3, 1, 2], Listed.new].each do |r|
  %w[min max].each { |n| p((ask(r, n, [1], order[0]) rescue $!.class)) }
end
