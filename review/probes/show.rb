class Loud
  def to_s
    "loud"
  end
  def inspect
    "loud!"
  end
  def to_ary
    ["an", "array"]
  end
end
def show(arg)
  puts arg
  p arg
  nil
end
show(Loud.new)
def show_all(a,b,c)
  puts a,b,c
  p a,b,c
end
show_all(1, ["a",nil], nil)
