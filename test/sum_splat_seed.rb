# sum's one argument is where it starts, also as a splat gives it beside a block.
def try = p((yield rescue [$!.class, $!.message]))
[[3, 1, 2], { 1 => 2 }, 1..3].each do |x|
  [[], [2], [0.5], [1, 2]].each { |s| try { x.sum(*s) { |a| a.is_a?(Array) ? 7 : a } } }
end
[[], [2], [1, 2]].each { |s| [[3, 1]].each { |x| try { x.sum(*s) } } }
s = [2]
try { [3, 1].sum(*s) { |a| a } }
