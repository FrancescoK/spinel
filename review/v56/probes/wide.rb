class Counter
  attr_accessor :amount
  def initialize(n)
    @amount = n
  end
end
def fetch(t)
  t.amount
end
def store(t, n)
  t.amount = n
end
q = Counter.new(2 ** 80)
p fetch(q)
p store(q, 9), fetch(q)
