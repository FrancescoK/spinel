class Range
  def each
    yield 42
    self
  end
end
def mapped(lo, hi)
  (lo..hi).map { |i| i + 1 }
end
def filtered(lo, hi)
  (lo..hi).select { |i| i > 5 }
end
def includes_any(lo, hi)
  (lo..hi).any? { |i| i > 5 }
end
p mapped(1,2), filtered(1,2), includes_any(1,2)
