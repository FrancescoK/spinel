# A walk given a block argument that is nil, on a value that has no such walk:
# the missing method is told, not the missing block.
def walk(r, b) = r.each(nil, &b)
def drop(r, n, b) = r.delete_if(n, &b)
[nil, 5, [1, 2], (1.0..2.0)].each do |r|
  [nil, proc { |x| x }].each do |b|
    begin
      p walk(r, b) unless r.is_a?(Range)
    rescue NoMethodError, ArgumentError, TypeError => e
      puts "#{e.class}: #{e.message}"
    end
    begin
      p drop(r, 1, b)
    rescue NoMethodError, ArgumentError, TypeError => e
      puts "#{e.class}: #{e.message}"
    end
  end
end
