# The calls one call is taken apart into have its arguments between them: one that holds an argument in a temporary of
# its own, as a value with a to_a makes it do, leaves the argument of the others as it was.
class To; def to_a = [1]; end
class Own; def find(*a, **k) = [:own, a, k]; end
def try = p((yield rescue [$!.class, $!.message]))
to = To.new
[[5], [], :s].each_with_index do |x, i|
  list = i.even? ? [1] : 2
  [proc { |v| v }, proc { |v| nil }].each do |t|
    try { x&.find(*list, &t) }
    try { x.find(*list, &t) }
    try { x&.sum(*list, &t) } if i == 1
    try { x&.find(*to, &t) } if i == 0
  end
end
[[5], Own.new].each { |x| [proc { |v| v }].each { |t| try { x&.find(*[], k: 1, &t) } } }
