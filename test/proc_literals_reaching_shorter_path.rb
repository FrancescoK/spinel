# When a long path reaches an intermediate proc local right at the depth cap
# before a shorter branch reaches the same local with remaining budget,
# value-origin deduplication must re-explore at the shallower depth so both
# reaching lambdas have their parameters widened.

def run(&blk)
  blk.call("hello")
end

c = ARGV.size > 0
base = c ? lambda { |s| s.upcase } : lambda { |s| s.downcase }
mid = (base)
d1 = (mid)
d2 = (d1)
d3 = (d2)
d4 = (d3)
d5 = (d4)
d6 = (d5)
d7 = (d6)
d8 = (d7)
d9 = (d8)
# Long branch visits `mid` at depth > 16 first; short branch visits `mid` at depth 2.
choice = c ? d9 : mid
puts run(&choice)
