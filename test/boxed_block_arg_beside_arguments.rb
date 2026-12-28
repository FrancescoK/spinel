# A forwarded block beside arguments, on a receiver only the run tells: the
# arguments count, as they do beside a written block
t = proc { |z| z * 2 }
[[3, 1, 2], 1..3, { a: 1 }, 5].each do |x|
  p x.sum(10, &t) if x.is_a?(Enumerable) && !x.is_a?(Hash)
  p x.sum(0.0, &t) if x.is_a?(Range)
  p x.sum([], &t) if x.is_a?(Hash)
  [-> { x.map(1, &t) }, -> { x.select(1, 2, &t) }, -> { x.each_with_index(&t).class },
   -> { x.find(1, 2, &t) }, -> { x.count(1, 2, &t) }, -> { x.all?(1, 2, &t) }].each do |call|
    p call.call
  rescue ArgumentError, NoMethodError => e
    puts e.class
  end
end
