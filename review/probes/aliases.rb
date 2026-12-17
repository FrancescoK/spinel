def add_push(a, v)
  a.push(v)
end

def add_shift(a, v)
  a << v
end

def add_append(a, v)
  a.append(v)
end

p add_push([1], 2)
p add_shift([1], 2)
p add_append([1], 2)
