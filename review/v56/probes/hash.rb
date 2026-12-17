def find(h, k)
  [h.key?(k), h.member?(k), h.include?(k), h.has_key?(k)]
end
def strkey(h,k)
  h.key?(k)
end
def numeric(h,q)
  h.has_key?(q)
end
p find({a: nil}, :a), find({a: 1}, :b)
p strkey({"a"=>nil}, "a"), strkey({"a"=>3},nil)
p numeric({1=>3},1), numeric({1=>3},nil)
