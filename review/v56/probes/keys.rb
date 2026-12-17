def int_key(h,k) = [h.include?(k), h.key?(k), h.member?(k), h.has_key?(k)]
def text_key(h,k) = [h.key?(k), h.member?(k)]
def symbol_key(h,k) = h.key?(k)
def dynamic(h, k) = h.key?(k)
p int_key({1=>2},1), int_key({1=>3},2)
p text_key({"a"=>2},"b"), text_key({"b"=>2},"b")
p symbol_key({a: 3}, :a), symbol_key({a: 3}, :b)
p dynamic({a: nil,"b"=>3}, :a), dynamic({a: 4, "b"=>nil}, "b")
