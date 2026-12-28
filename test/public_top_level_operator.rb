# A public top-level def of an operator is Object's: a value whose class has
# none of its own answers by it, and `!=` and `!`, which no builtin class but
# Object's root defines, are the program's for every value.
public
def !=(o) = [:ne, self, o]
def !() = [:not, self]
def &(o) = [:and, self, o]

def ne(a, b) = a != b
def no(a) = !a
def both(a, b) = a & b
p ne(1, 1), ne(1.5, 2), ne(true, false), ne(nil, nil), ne(:a, "a")
p no(1), no(nil), no(false), no("s")
p both(6, 3), both(true, 1), both(nil, 1), both(1.5, 2), both(:a, 1), both("s", 1)
x = 7
p(x != 7)
p(!x)
