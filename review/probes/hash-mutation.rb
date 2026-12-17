def change(s)
  s.replace("b")
  2
end
def make(s)
  {s => 1, "z" => change(s)}
end
def put(h,s)
  h[s] = 1
  change(s)
  h
end
p make("a".dup)
p put({"z" => 2}, "a".dup)
