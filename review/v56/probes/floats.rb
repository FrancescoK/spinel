def to_int(arg)
  arg.to_i
end
def to_float(arg) = arg.to_f
p to_int(3.9),to_int(-0.2),to_float(9223372036854775807)
begin
  to_int(Float::NAN)
rescue FloatDomainError => e
  p e.message
end
begin
  to_int(Float::INFINITY)
rescue FloatDomainError => e
  p e.message
end
