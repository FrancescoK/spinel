class A
  def go(s, n) = s + ":" + n.to_s
  def add(x) = x + 1
end
class B < A
  def go(s, n)
    s = s + "!"
    n += 3
    super
  end
  def add(x)
    super(x + 2)
  end
  alias run go
end
class C < B
  def go(s, n)
    s = "z"
    super
  end
end
def perform(o, s, n)
  [o.go(s, n), o.add(n)]
end
p perform(A.new,"a",2), perform(B.new,"b",3), perform(C.new,"c",4), C.new.run("d",7)
