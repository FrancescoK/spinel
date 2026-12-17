def copy_or_alias(s)
  +s
end

a = "hot".dup
b = "cold".freeze
x = copy_or_alias(a)
y = copy_or_alias(b)
p x.equal?(a), y.equal?(b), x.frozen?, y.frozen?
x << "!"
y << "!"
p a, b, x, y
