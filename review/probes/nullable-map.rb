class MaybeItems
  def initialize(flag)
    @items = [1,2] if flag
  end
  def safe_list
    @items&.map { |x| x + 1 }
  end
  def strict_list
    @items.map { |x| x + 1 }
  end
end
full = MaybeItems.new(true)
empty = MaybeItems.new(false)
p full.safe_list, full.strict_list, empty.safe_list
begin
  p empty.strict_list
rescue NoMethodError => e
  p e.name
end
