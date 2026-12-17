def pair(a, b)
  "#{a}#{b}"
end

def prefix(s)
  "x#{s}"
end

def one(s)
  "#{s}"
end

def numeric(i, s)
  "#{i}#{s}"
end

def adjacent(a, b)
  "#{a}" "#{b}"
end
def result(s)
  p [s.bytes, s.encoding.name]
end
x = "a".b
y = "\xff".b
z = "é"
result one(x)
result one(y)
result prefix(x)
result prefix(y)
result numeric(3, x)
result numeric(3, y)
result pair(x, "b")
result pair(y, "b")
result adjacent(x, "c")
result pair("", x)
result pair("a",x)
result pair("a",y)
result pair(x,z)
result adjacent("a",x)
