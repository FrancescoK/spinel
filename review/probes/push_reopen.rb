class Array
  def append(v) = v + 3
  def <<(v) = v + 10
end

def make(v) = [1, v]
def reopened(a, v) = a.append(v)
def custom(a, v) = (a << v)

a = make(2)
p reopened(a, 11)
p custom(a, 5)
p a
p a.push(3)
