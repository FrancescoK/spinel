# A break or a return that ends the block of any?, all?, none? or one? leaves with its own value.
class Plain; end
def ret(r) = r.any? { |x| return x }
def brk(r) = r.none? { |x| break x }
def one(r) = r.one? { |x| next true if x == 1; break :b }
def cond(r) = r.all? { |x| x ? (break 7) : true }
def list(r, *l) = r.all?(*l) { |x| break x }
[[1], [2, 1], [], { a: 1 }, Plain.new].each do |r|
  %i[ret brk one cond list].each { |m| p((send(m, r) rescue $!.class)) }
  p((list(r, 1) rescue $!.class))
end
p [1, 2].any? { |x| break x }
p (1..3).none? { |x| break x }
