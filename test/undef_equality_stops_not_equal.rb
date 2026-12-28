# != calls ==, so an undef of == stops it too, but for a class with its own !=
class Integer
  undef_method :==
end
class Symbol
  undef_method :==
  def !=(o) = :mine
end
def try
  p yield
rescue NoMethodError => e
  puts e.message
end
def ne(a, b) = a != b
def ni(a, b) = a != b
try { ne(1, 2) }
try { ne("a", 2) }
try { ne(:a, 2) }
try { ne(nil, 2) }
try { ni(1, 2) }
try { 1 != 2 }
