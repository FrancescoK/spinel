# A `new` that runs before any of a class's initialize versions is made runs BasicObject's initialize: no
# argument is nil, one raises ArgumentError. The constructor's version entry answers so in its else arm.
class K; attr_reader :v; end
l = -> { class K; def initialize(x) = @v = x * 3; end }
p((K.new(1).v rescue $!.message))
p((K.new.v rescue $!.class))
args = [2]
p((K.new(*args).v rescue $!.message))
p [(K.new(4).v rescue $!.class), (K.new(5).v rescue $!.class)]
l.call
p K.new(1).v
class K; def initialize(x) = @v = x * 7; end
p K.new(1).v
p K.new(*args).v
# Such an instance has none of the instance variables every version sets.
class L; attr_reader :v; end
m = -> { class L; def initialize(x) = @v = x; end }
p((L.new.v rescue $!.message))
m.call
class L; def initialize(x) = @v = x * 7; end
p((L.new.v rescue $!.message))
p L.new(1).v
