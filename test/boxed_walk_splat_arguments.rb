# The one argument a boxed value's walk reads beside a block, given by several splats, a splat and an argument or a
# splat and keywords: their list is read, each part once and in order, and its length checked.
$log = []
def l(v) = ($log << v; v)
def try
  r = begin
    yield
  rescue NoMethodError, ArgumentError => e
    [e.class, e.message]
  end
  p [r, $log]
  $log = []
end

key = proc { |a| a.is_a?(Array) ? 3 : a }
cmp = proc { |a, b| a <=> b }
[[3, 1, 2], { 1 => 2 }, 1..3].each do |x|
  [[], [2]].each do |s|
    try { x.sum(*l([]), *l(s), &key) }
    try { x.sum(*l([]), l(1), &key) }
    try { x.sum(*s, **{}, &key) }
    try { x.min_by(*l(s), *l([]), &key) }
    try { x.max_by(*s, *l([]), &key) }
    try { x.count(*l([]), *l(s), &key) }
    try { x.min(*l([]), *l(s), &cmp) }
    try { x.max(*l(s), *l([]), &cmp) }
    try { x.min(*l([]), *l(s)) { |a, b| b <=> a } }
    try { x.send(:max, *l([]), *l(s), &cmp) }
    try { x.sum(*l([1]), *l([2]), &key) }
    %i[min max sum].each { |n| b = n == :sum ? key : cmp; try { x.send(n, *l([]), *l(s), &b) } }
  end
end
try { 5.then { |x| x }.min_by(*l([]), *l([1]), &key) }
