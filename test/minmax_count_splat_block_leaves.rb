# min(*l, &b) and max(*l) { } on a receiver of more than one kind: the count
# and the block argument run once, a break leaves the whole call, and a wrong
# count is told before the block runs.
class ToA
  def to_a = ($log << :to_a; [1, 2])
end
$log = []
def note(x) = ($log << x; x)
def show(l)
  r = yield
  p [l, r, $log.dup]
rescue StandardError => e
  p [l, e.class, e.message, $log.dup]
ensure
  $log.clear
end
def left(r, *l) = r.max(*l) { |a, b| break [:left, a.class] }
def sent(r, n, *l) = r.send(n, *l) { |a, b| break :sent }
def counted(r) = r.min(note(2)) { |a, b| ($log << :block; b <=> a) }
def safe(r) = r&.max((note(:arg); 1))
b = proc { |x, y| y <=> x }
def given(r, l, b) = r.min(*l, &b)
[[3, 1, 2], (1..4), { a: 1, b: 2 }, 5, nil, ToA.new].each_with_index do |r, i|
  show("left #{i}") { left(r, 2) }
  show("left all #{i}") { left(r) }
  show("sent #{i}") { sent(r, %i[max min][ARGV.size], 1) }
  show("two #{i}") { given(r, [1, 2], b) }
  show("negative #{i}") { given(r, [-1], nil) }
  show("block #{i}") { given(r, [2], b) }
  show("safe #{i}") { safe(r) } unless ToA === r
  show("counted #{i}") { counted(r) } unless Hash === r
end
[(1.0..2.0), (1..), nil].each { |r| show("open #{r.inspect}") { given(r, [-1], nil) } }
# the count of a sent min or max is read once
reads = 0
[[3, 1, 2], 1..3].each do |r|
  %i[max min].each { |n| p [r.send(n, reads += 1) { |a, b| b <=> a }, reads] }
end
