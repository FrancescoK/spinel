# A walk by a block argument given too many arguments, on what has no counts of its own: a Set, a Struct, an
# Enumerator and a program's Enumerable take what Enumerable does.
require "set"
Pair = Struct.new(:a, :b)
class Own; include Enumerable; def each = (yield 1; yield 2; self); end
def try
  yield
  :taken
rescue ArgumentError => e
  e.message
end
one = [1]
two = [1, 2]
[[1, 2], Set[1, 2], Pair.new(1, 2), Own.new, [1, 2].each, 1..2, { 1 => 2 }].each do |x|
  [proc { |v| v }, :itself].each do |t|
    p x.class
    p try { x.each(1, &t) }, try { x.map(1, &t) }, try { x.select(1, &t) }, try { x.reject(1, 2, &t) }
    p try { x.each_with_index(1, &t) }, try { x.each_entry(1, &t) }, try { x.reverse_each(*two, &t) }
    p try { x.sort_by(1, &t) }, try { x.uniq(1, &t) }, try { x.find_all(*one, &t) }, try { x.map(*one, &t) }
    p try { x.find(1, 2, &t) }, try { x.find_index(1, 2, &t) }, try { x.count(1, 2, &t) }, try { x.sum(1, 2, &t) }
  end
end
