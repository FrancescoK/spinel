# A builtin operator defined under a condition may be the program's: a loop that
# reads and writes an array through it sees what the def does to the array
$a = [1, 2, 3, 4]
class Integer
  if ARGV.empty?
    def *(o)
      $a.concat([7] * 0 + [7, 7, 7, 7, 7, 7, 7, 7]) if $a.length < 200
      5
    end
  end
end
def f(a)
  i = 0
  while i < 4
    a[i] = a[i] * 3
    i += 1
  end
  a
end
p f($a)
