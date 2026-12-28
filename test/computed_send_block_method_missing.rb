# send(name, &x) on an object whose method_missing answers a builtin's name
class Echo
  def method_missing(n, *a, &b) = [n, a, b ? b.call(7) : nil]
  def respond_to_missing?(*) = true
end
x = proc { |z| z }
[Echo.new].each do |r|
  %i[times each_char].each { |n| p r.send(n, &x) }
  %i[each_with_index].each { |n| p r.send(n, *[], &x) }
  %i[upto count].each { |n| p r.send(n, 3, &x) }
end
[Echo.new, [4, 5]].each { |r| %i[sum].each { |n| p((r.send(n, &x) rescue $!.class)) } }
