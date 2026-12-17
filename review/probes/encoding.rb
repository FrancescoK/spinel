def pair(x,y)
  "#{x}#{y}"
end
def first(x,y)
  "#{x}_#{y}"
end
def nested(x,y)
  "#{x}" "#{y}"
end
def symbol(x)
  "#{x}"
end
def raw(x)
  "#{x}!"
end
def number(x)
  "1#{x}"
end
def numeric(x)
  "#{1}#{x}"
end
def content(x)
  [x.encoding.name,x.bytes]
end
x = "a".b
y = "\xff".b
p content(pair(x, "")), content(pair(x,x))
p content(first(x, "")), content(first("",x))
p content(nested(x,x))
p content(symbol(y.to_sym)), content(raw(y.to_sym))
p content(numeric(x)), content(number(x))
p content(pair(y,nil)), content(first(y,nil))
p content(pair(nil,y)), content(first(nil,y))
