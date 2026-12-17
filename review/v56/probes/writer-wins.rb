class Old
  def x=(n)
    @x = n + 10
  end
  def value = @x
end
class New < Old
  attr_writer :x
end
class Next < New
  def x=(n)
    @x = n + 20
  end
end
def put(a,x) = (a.x = x)
def direct(x)
  a = New.new
  a.x = x
  a.value
end
a=Old.new
b=New.new
c=Next.new
p direct(3), put(a,3), put(b,4), put(c,5), a.value, b.value, c.value
