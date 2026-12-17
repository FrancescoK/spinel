class Document
  def initialize(label)
    @label = label
  end
  def value(x) = @label + x
  def adjust=(x)
    @label = x
    97
  end
  def label = @label
end
class Signed < Document
  def value(x) = super(x + "!") + "?"
  def adjust=(x)
    @label = x + "S"
    23
  end
end
class Copy < Signed
end
def route(a,b,log)
  result = a.value((log << "arg"; a = b; "go"))
  [result,a.label]
end
def set_it(a,b,log)
  a.adjust = (log << "write"; a = b; "x")
end
def tail(a,log)
  a.value((log << "used"; "go"))
end
log=["start"]
a=Document.new("doc")
b=Signed.new("name")
c=Copy.new("copy")
p route(a,b,log), route(b,a,log), route(c,b,log),log
p set_it(b,a,log),b.label,log
p tail(a,log),tail(c,log)
begin; tail(nil,log); rescue NoMethodError => e; p e.name,log;end
