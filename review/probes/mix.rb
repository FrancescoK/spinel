def pair(a,b)
  "#{a}#{b}"
end
def tail(a,b)
  "#{a}X#{b}"
end
def lead(a,b)
  "#{5}#{a}#{b}"
end
def wrap(a,b)
  "#{a}" "X#{b}"
end
def more(a,b)
  "#{a}#{b}é"
end
def one(a,b)
  "#{a}#{6}#{b}"
end
def describe(a)
  puts a.encoding.name
end
values = ["".b, "x".b, "\xff".b, "", "é", "x"]
values.each do |a|
  values.each do |b|
    p [a.encoding.name,a.bytes,b.encoding.name,b.bytes]
    begin; describe(pair(a,b)); rescue Encoding::CompatibilityError; puts "error"; end
    begin; describe(tail(a,b)); rescue Encoding::CompatibilityError; puts "error"; end
    begin; describe(lead(a,b)); rescue Encoding::CompatibilityError; puts "error"; end
    begin; describe(wrap(a,b)); rescue Encoding::CompatibilityError; puts "error"; end
    begin; describe(more(a,b)); rescue Encoding::CompatibilityError; puts "error"; end
    begin; describe(one(a,b)); rescue Encoding::CompatibilityError; puts "error"; end
  end
end
