class Array
  def each
    yield 42
    self
  end
end
def indexed(xs)
  z = 0
  xs.each_with_index { |x, i| z += x + i }
  z
end
def mapped(xs)
  xs.map { |x| x + 1 }
end
p indexed([1,2]), mapped([1,2])
