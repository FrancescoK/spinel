class Box
  def setup = (@a = [1])
  def safe = @a&.append(tick)
  def ordinary = @a.append(tick)
  def tick
    puts "argument"
    3
  end
end
b = Box.new
p b.safe
begin
  b.ordinary
rescue NoMethodError => e
  p e.name
end
b.setup
p b.ordinary

def frozen_push(a, v) = a.append(v)
begin
  frozen_push([1].freeze, 2)
rescue FrozenError
  puts "frozen"
end
