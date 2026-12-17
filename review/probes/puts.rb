class Speak
  def to_s
    "user"
  end
  def inspect
    "inspect"
  end
end
def output(x)
  puts(x)
  p(x)
end
def tokens(x,y)
  p(x,y)
end
def ret(x,y)
  v = p(x,y)
  v[0] + v[1]
end
output(Speak.new)
p tokens(1,2)
p ret(3,4)
