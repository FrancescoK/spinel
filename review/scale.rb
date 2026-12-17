count = Integer(ARGV[0])
body = { "int" => "x = x + 1", "str" => 's = s + "!"', "swap" => 's = "!"' }.fetch(ARGV[1])
puts 'def test(x, s)'
puts ("  #{body} if x > 0\n" * count)
puts '  s'
puts 'end'
puts 'p test(1, "x")'
