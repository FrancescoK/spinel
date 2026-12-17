def once(n)
  sum = 0
  again = true
  n.times do |x|
    if again
      again = false
      x += 5
      redo
    end
    sum += x
  end
  sum
end
p once(1)
