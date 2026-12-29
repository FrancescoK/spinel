# min and max with a count and a block, where a class of the program's own takes the call itself: by a method of the
# name, with the arguments and keywords as written, or by method_missing.
class Mm
  def method_missing(n, *a, **k, &b) = [n, a, k, b ? b.call(1, 2) : nil]
  def respond_to_missing?(*) = true
end
class Own; def min(*a, **k) = [:own, a, k, yield(1, 2)]; end
class En; include Enumerable; def each = (yield 2; yield 1; self); end
def try = p((yield rescue [$!.class, $!.message]))
e = []
o = [1]
[[3, 1, 2], Own.new, Mm.new, En.new, 1..3].each do |x|
  try { x.min(1) { |a, b| a <=> b } }
  try { x.min(*o) { |a, b| a <=> b } }
  try { x.min(*e, *o) { |a, b| a <=> b } }
  try { x.min(*e, *e) { |a, b| a <=> b } }
  try { x.max(*e, 2) { |a, b| a <=> b } }
end
[Own.new, Mm.new].each { |x| try { x.min(*e, k: 1) { |a, b| a <=> b } } }
