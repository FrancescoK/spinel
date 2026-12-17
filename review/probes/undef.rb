class Example
  undef puts
  def run = puts(99)
end
begin
  Example.new.run
rescue NoMethodError
  puts "caught"
end
