class K; attr_accessor :v; end
l = -> { class K; def initialize(x) = @v = x; end }
p K.allocate.respond_to?(:initialize, true), K.allocate.respond_to?(:initialize)
k = K.new; k.v = 1
begin; k.initialize(2); rescue => e; p e.message; end
l.call
p K.allocate.respond_to?(:initialize, true), K.allocate.respond_to?(:initialize)
begin; k.initialize(2); rescue => e; p e.message; end
p k.v
k.send(:initialize, 4)
p k.v
