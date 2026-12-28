# a splat beside a block: whatever else the call passes is counted with it, a
# keyword hash too, on a receiver only the run tells
def l(x) = x
def go(r, s, h, x)
  out = []
  out << (r.each(*l(s), **h) { |a| a } rescue $!.message)
  out << (r.map(1, *l(s)) { |a| a } rescue $!.message)
  out << (r.each_with_index(*l(s), **h, &x) rescue $!.message)
  out << (r.sum(*l(s)) { |a| a } rescue $!.message)
  out << (r.sum(1, *l(s), &x) rescue $!.message)
  out << (r.send(:map, *l(s), **h, &x) rescue $!.message)
  %i[each_with_index reverse_each].each { |n| out << (r.send(n, *l(s), &x) rescue $!.message) }
  out
end
x = proc { |a| a }
[[3, 4], 1..2, nil].each do |r|
  [[], [1]].each { |s| [{}, { k: 2 }].each { |h| p go(r, s, h, x) } }
end
# ...and a value without the method says so ahead of the count, a block that is
# converted first too
class Pr; def to_proc = proc { |*a| a }; end
[proc { |a| a }, Pr.new].each do |q|
  [nil, [3]].each { |r| %i[sort_by].each { |n| p((r.public_send(n, *[1], &q) rescue $!)) } }
end
