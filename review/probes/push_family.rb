def add_push(a, v) = a.push(v)
def add_shovel(a, v) = a << v
def add_append(a, v) = a.append(v)

def statements(a, v)
  a.push(v)
  a << v
  a.append(v)
  a
end

def nested(a)
  puts((a.append(7) << 8).push(9).length)
end

def optional(a, b, i)
  a.append(b[i])
end

def float_optional(a, b, i)
  a << b[i]
end

def string_value(a, s) = a.append(s)
def mixed(a, s) = a.push(s)
def literal(v) = [1, 2].append(v)
def lift = [1.0] << 2
def multi(a, x, y) = a.push(x, y)
def saved(a)
  a << (a = [20]; 21)
end

a = [0]
p add_push(a, 1).equal?(a)
p add_shovel(a, 2).equal?(a)
p add_append(a, 3).equal?(a)
p statements(a, 4)
nested(a)
p a
p optional([1], [4], 2)
p float_optional([1.5], [2.5], 2)
s = +"old"
strings = string_value(["z"], s)
s << "!"
p strings
p mixed([1, "z"], "foo")
p literal(3)
p lift
p multi([1], 2, 3)
p saved([19])
p 2 << 3

def grow(a, n)
  i = 0
  while i < n
    a.append(i)
    i += 1
  end
  a
end

def spread(a, xs) = a.push(*xs)
def zero(a) = a.append
p grow([0], 1024).length
p spread([1], [2, 3])
p zero([4])
