# A Range of Floats has no elements to walk: count and sum with an argument and a block say so.
block = proc { |x| x }
[(1.0..2.0), [1]].each do |r|
  p((r.count(3) { |x| x } rescue $!.class))
  p((r.count(3, &(r ? block : nil)) rescue $!.class))
  p((r.sum(3, &block) rescue $!.message))
  p((r.sum { |x| x } rescue $!.message))
end
