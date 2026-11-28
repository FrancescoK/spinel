# initialize and initialize_copy defined in a lambda are versions: a `new` or a dup before the lambda runs
# meets the body's initialize and the builtin initialize_copy, one after it the lambda's.
class K
  attr_reader :v
  def initialize(x) = @v = x
end
l = -> {
  class K
    def initialize(x) = @v = x * 3
    def initialize_copy(o) = @v = :copied
  end
}
k = K.new(1)
p k.v
p k.dup.v
l.call
p K.new(1).v
p k.dup.v
p K.new(2).dup.v
