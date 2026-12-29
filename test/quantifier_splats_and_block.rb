# any?, all?, none? and one? read a pattern or their block: an empty list of splats leaves the block, any other the
# pattern.
class To; def to_a = []; end
def try = p((yield rescue [$!.class, $!.message]))
e = []
o = [1]
to = To.new
t = proc { |x| x }
[[3, 1], { 1 => 2 }, 1..3, 5].each do |x|
  try { x.any?(*o, *e, &t) }
  try { x.any?(*e, *e, &t) }
  try { x.any?(*e, k: 1, &t) }
  try { x.any?(*e, k: 1) }
  try { x.all?(*e, *e) { |a| a } }
  try { x.all?(*to, &t) }
  try { x.all?(*o, *o, &t) }
  try { x.none?(*e, Integer, &t) }
  try { x.one?(*[1], *e) { raise "not called" } }
end
a = [3, 1]
p a.any?(*e, *e) { |x| x > 5 }, a.any?(*e, 3) { |x| x > 5 }, a.none?(*e, *[Integer])
p({ 1 => 2 }.all?(*e, *e) { |k, v| v == 2 })
p (1..3).one?(*[2], *e)
