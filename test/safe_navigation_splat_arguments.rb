# `x&.name(1, *list)`: the arguments are counted together, as without the `&`,
# and a nil receiver runs none of them.
def try
  p yield
rescue NotImplementedError, StandardError => e
  puts "#{e.class}: #{e.message}"
end
def list(*values) = values
def noted(values)
  puts "read"
  values
end

none = list
one = list(1)
even = proc { |v| v.even? }
[[3, 1, 1], [5, 2], nil].each do |x|
  try { x&.index(1, *none, &even) }
  try { x&.index(*none, *none, &even) }
  try { x&.rindex(1, *none, &even) }
  try { x&.index(*none, k: 1, &even) }
  try { x&.count(*one, *none) { |v| v > 1 } }
  try { x&.count(*none, *none) { |v| v > 1 } }
  try { x&.find_index(1, *none) { |v| v > 1 } }
  try { x&.any?(1, *none) }
  try { x&.any?(*none, *none) { |v| v > 4 } }
  try { x&.all?(Integer, *none, &even) }
  try { x&.none?(*one, *none) { |v| v } }
  try { x&.one?(1, *noted(none)) }
  try { x&.max(*one, *none) { |a, b| a <=> b } }
  try { x&.min(*none, *noted(none)) { |a, b| a <=> b } }
  try { x&.max(*none, k: 1) { |a, b| a <=> b } }
end
