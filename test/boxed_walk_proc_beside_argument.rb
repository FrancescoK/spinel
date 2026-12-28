# A walk of a boxed value reads its argument beside a Proc, as it does beside a written block.
class Each; def each = yield(1); end
def try = (r = (yield rescue [$!.class, $!.message]); p r.is_a?(Enumerator) ? :enum : r)
one = [1]
none = []
[[3, 1, 2], { 1 => 2 }, 1..3].each do |x|
  [proc { |v, *| v }].each do |t|
    try { x.count(1, &t) }
    try { x.count(*one, &t) }
    try { x.count(*none, &t) }
    try { x.count(k: 1, &t) }
    try { x.all?(1, &t) }
    try { x.none?(*one, &t) }
    try { x.find_index(1, &t) }
    try { x.min_by(1, &t) }
    try { x.max_by(*one, &t) }
    try { x&.min_by(2, &t) }
    try { x.find(*none, k: 1, &t) }
  end
  [proc { |a, b| a <=> b }].each { |t| try { x.min(2, &t) }; try { x.max(*one, &t) } }
end
[[3], 1..3].each { |x| [proc { |v| v }].each { |t| try { x.sum(10, &t) }; try { x.sum(*one, &t) } } }

# a String's sum is its checksum, and it has no to_h
["ab", [[1, 2]]].each do |x|
  t = proc { |v| v }
  try { x.to_h(&t) }
end
["ab", [1]].each { |x| [proc { |v| v }].each { |t| try { x.sum(&t) }; try { x.sum(3, &t) } } }

# a class with an each and no Enumerable has none of its methods
[Each.new, [3]].each do |x|
  try { x.sum { |v| v } }
  try { x.sort_by { |v| v } }
  t = proc { |v| v }
  try { x.sum(&t) }
  try { x.sort_by(&t) }
end

# each_entry answers what it is called on
[[1, 2].each, [3]].each do |x|
  seen = []
  t = proc { |v| seen << v }
  p x.each_entry(&t).equal?(x), seen
end
