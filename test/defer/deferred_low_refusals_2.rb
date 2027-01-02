# Compiled with --defer-refusals:
# 1. Time.utc / Time.new unsupported civil argument forms are refused via
#    CP_REFUSE (CRF_CALL_SHAPE) and deferred to runtime NotImplementedError.
# 2. Unhandled relational comparisons (e.g. Array#<) are refused via
#    CP_REFUSE (CRF_CALL_SHAPE) and deferred to runtime NotImplementedError.
# 3. Non-method FFI callback arguments are refused via
#    CP_REFUSE (CRF_CALL_SHAPE) and deferred to runtime NotImplementedError.
# Without the flag the program is refused.
# spinel: defer-refusals: 5:start true true true true after
# spinel: defer-message: class method 'utc' is not supported
module DeferFfiCb
  ffi_callback :cmp, [:ptr, :ptr], :int
  ffi_func :qsort, [:ptr, :ulong, :ulong, :cmp], :void
end

puts "start"
begin
  Time.utc(2020, 1, 2, 3, 4, 5, 6, 7)
rescue NotImplementedError => e
  puts e.message.include?("utc")
end
begin
  Time.new(2020, 1, 2, 3, 4, 5, 6, 7)
rescue NotImplementedError => e
  puts e.message.include?("Time.new")
end
begin
  [1] < [2]
rescue NotImplementedError => e
  puts e.message.include?("'<'")
end
begin
  DeferFfiCb.qsort(nil, 0, 0, 42)
rescue NotImplementedError => e
  puts e.message.include?("ffi callback argument")
end
puts "after"
Time.utc(2020, 1, 2, 3, 4, 5, 6, 7)
puts "not reached"
