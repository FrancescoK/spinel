# Shorter path re-explores a shared method that first hit the depth cap on a
# longer path: the `then` arm visits `mid` at depth 8 (capping before `[1, nil]`),
# and the `else` arm visits `mid` at depth 1 and discovers the nil element.
def leaf
  [1, nil]
end

def mid = leaf
def c1 = mid
def c2 = c1
def c3 = c2
def c4 = c3
def c5 = c4
def c6 = c5
def c7 = c6

a = ARGV.size == 99 ? c7 : mid
p a[0]
p a[1]
