# An FFI callback argument must be a statically resolvable method(:name);
# any other value is refused via CP_REFUSE (CRF_CALL_SHAPE) instead of
# silently passing NULL or misreporting a missing class method.
module LibCb
  ffi_callback :cmp, [:ptr, :ptr], :int
  ffi_func :qsort, [:ptr, :ulong, :ulong, :cmp], :void
end

LibCb.qsort(nil, 0, 0, 42)
