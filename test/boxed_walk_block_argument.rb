# A block argument on a receiver of more than one type: a walk beside a splat answers its receiver, and a String, a
# Symbol, a number, a boolean, nil or a class has none of the walks.
def l(x) = x
class Any
  def method_missing(n, *a, &b) = [n, a, b&.call(7)]
end
blk = [proc { |z| z }, 1][0]

[[3, 1], { a: 1 }, Any.new].each { |r| p r.each_with_index(*l([]), &blk) }
[proc { |a| a }].each do |x|
  [{ a: 1 }].each { |r| %i[map each_with_index].each { |n| p r.send(n, *l([]), &x) } }
end

def try
  p yield
rescue NoMethodError => e
  puts e.message
end
[[3, 1], 5, 2.5, true, nil, "ab", :s].each { |r| try { r.map(&blk) } }
[[3, 1], 5, 2.5, true, nil, Any, 2**80].each { |r| try { r.sum(&blk) } }
[[3, 1], 5, nil, "ab"].each { |r| try { r.each_with_index(*l([]), &blk) } }
[[3, 1], 5, nil].each { |r| try { r&.count(&blk) } }
[[3, 1], "ab", :s, { a: 1 }].each { |r| try { r.each_pair(&blk) } }
[[3, 1], "ab"].each { |r| %i[each reverse_each].each { |n| try { r.send(n, &blk) } } }
