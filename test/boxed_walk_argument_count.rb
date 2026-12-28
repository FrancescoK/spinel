# A walk by a block argument on a receiver of more than one type refuses the arguments its class refuses, a splat's
# elements counted when it runs
def try
  r = yield
  puts r.inspect
rescue ArgumentError, NoMethodError => e
  puts "#{e.class} #{e.message}"
end
class ToProc
  def to_proc = proc { |*z| z.size }
end
t = proc { |x| x }
none = [ARGV.size].reject { |n| n < 9 }
one = [7]

[[1, 2], { a: 1 }, 1..2, "ab", 5, nil, :s].each do |r|
  try { r.each(7, &t) }
  try { r.map(7, &t) }
  try { r.select(*one, &t) }
  try { r.select(*none, &t) }
  try { r.each(*none, &t) }
  try { r.map(*none, *one, 3, &ToProc.new) }
end
[:each, :map].each { |n| [[1], "a", :s].each { |r| try { r.send(n, 7, &t) } } }
[[1, 2], { a: 1 }, nil].each { |r| try { r.to_h(*one) { |z| z } }; try { r.to_a(*one, &t) } }
