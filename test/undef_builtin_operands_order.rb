# The receiver and the argument of a call an undef stops run once, in order, before the NoMethodError
class Integer
  undef_method :+
  undef_method :times
end
class String
  undef_method :each_char
end
def say(x, v)
  puts x
  v
end
def add(a, b) = say("recv", a) + say("arg", b)
def ti(a) = a.times { |i| p i }
def ec(a) = a.each_char { |ch| p ch }
[-> { add(1, 2) }, -> { add(1.5, 2.0) }, -> { add("a", "b") }, -> { ti(2) }, -> { ec("ab") }, -> { add([1], [2]) }].each do |l|
  p l.call
rescue NoMethodError => e
  puts e.message
end
p((2**80).respond_to?(:+))
begin
  p add(2**80, 1)
rescue NoMethodError => e
  puts e.message, e.name.inspect, e.args.inspect, e.receiver.inspect
end
