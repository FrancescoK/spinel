# ...and a method_missing sees the call as it is written
class Echo
  def method_missing(n, *a, **k, &b) = [n, a, k, b ? b.call(7) : nil]
  def respond_to_missing?(*) = true
end
def l(x) = x
x = proc { |a| a }
[[], [1]].each do |s|
  [[3], nil, Echo.new].each_with_index do |r, i|
    p((r.each(*l(s)) { |a| a } rescue $!.class), (r.map(1, *l(s), &x) rescue $!.class))
    p((r.sum(*l(s), k: 2) { |a| a } rescue $!.class), (r.sum(1, *l(s), &x) rescue $!.class))
    %i[each map].each { |n| p((r.send(n, *l(s), **{ k: 2 }, &x) rescue $!.class)) }
  end
end
