# == and <=> of Object are the ones of true, false and nil, whose classes have
# no == of their own; Integer, Float, String and Symbol keep theirs.
class Object
  def ==(o) = o.nil? || equal?(o) || (o.equal?(0) && !self)
  def <=>(o) = [:cmp, self, o]
end
def e(a, b) = a == b
def ne(a, b) = a != b
def c(a, b) = a <=> b
p e(true, false), e(false, 0), e(nil, 0), e(nil, 1), e(true, nil)
p ne(true, nil), ne(false, 0), ne(nil, 1)
p e(1, 1), e(1, 0), e(1.5, 1.5), e("a", "a"), e(:a, :b)
p c(true, false), c(nil, nil), c(false, 1), c(1, 2), c(2.5, 1.5)
p(true == nil, nil == 0, false != 0)
p(true <=> false, nil <=> 1)
class NilClass
  def ==(o) = :nil_eq
end
p e(nil, 0), e(false, 0)
