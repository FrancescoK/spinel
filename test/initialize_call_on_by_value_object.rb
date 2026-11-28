class K; attr_reader :v; end
l = -> { class K; def initialize(x) = @v = x; end }
l.call
k = K.new(1)
p((k.initialize(2) rescue $!.class))
k.initialize(2) rescue p $!.class
k.send(:initialize, 3)
p k.v
K.new(4).send(:initialize, 5)
p K.new(6).v
class K; def initialize(x) = @v = x * 10; end
k.send(:initialize, 7)
p k.v
