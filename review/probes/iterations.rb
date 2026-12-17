def shadow(x)
  y = 0
  3.times { |x| y += x }
  [x,y]
end
def captured(n)
  t = 0
  n.times do |x|
    t += x
    2.times { |x| t += x }
    t += x
  end
  t
end
def locals(n)
  out = []
  n.times do |i; x|
    x ||= 10
    x += i
    out << x
  end
  out
end
def block_local(n)
  t = 21
  n.times do |x; t|
    t = x
  end
  t
end
def simple(n)
  v = 0
  n.times do |i|
    v += i
    next if i == 1
    v += 1
  end
  v
end
def append(xs)
  s = 0
  xs.each do |i|
    xs << 4 if i == 1
    s += i
  end
  s
end
def implicit(n)
  s = 0
  n.times { s += _1 }
  s
end
p shadow(99), captured(3), locals(3), block_local(3), simple(3)
p append([1,2]), implicit(3)
