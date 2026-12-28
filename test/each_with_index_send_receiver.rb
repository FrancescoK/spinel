# each_with_index sent to a value with no elements is a NoMethodError with a block and without one.
def run(r, name, block) = r.send(name, &block).class
[[1], { a: 1 }, nil, 5].each do |r|
  [nil, proc { |x| x }].each do |b|
    puts "#{r.inspect} #{b ? "block" : "none"}: #{(run(r, "each_with_index", b) rescue $!.class)}"
  end
end
