# Exercises arr_box_other_form across locals, parameters, ivars, constants, and
# call DAGs for both a holding seed (only Array[Integer] or non-Array) and a
# dropped seed (another Array form hidden behind a boxed parameter/ivar).
SHARED = ARGV.size == 99 ? 42 : [1, 2]

class Holder
  def initialize(v)
    @v = v
  end

  def read_v
    @v
  end

  def pass_param(x)
    y = x
    ARGV.size == 99 ? SHARED : y
  end
end

#: (Holder h) -> Array[Integer]
def hold_seed(h)
  a = h.read_v
  b = h.pass_param(a)
  ARGV.size == 99 ? a : b
end

#: (Holder h) -> Array[Integer]
def drop_seed(h)
  h.read_v
end

h1 = Holder.new(ARGV.size == 99 ? 0 : [3, 4])
p hold_seed(h1)

h2 = Holder.new(ARGV.size == 99 ? [1, 2] : [1.5, 2.5])
p drop_seed(h2)
