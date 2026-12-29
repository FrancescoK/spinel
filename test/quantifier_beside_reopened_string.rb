# any? of a value no builtin gives it, in a program whose String has its own.
class String
  def any? = :string
end
[[1], "ab", :ab, 5, nil, 1.5].each do |r|
  begin
    p r.any?
    p r.any? { |x| x }
  rescue NoMethodError => e
    puts e.message
  end
end
