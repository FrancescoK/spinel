def from_brackets(i)
  "abc"[i]
end
def from_slice(i)
  "abc".slice(i, 2)
end
def from_byte(i)
  "abc".getbyte(i)
end
def from_length(n)
  "abc"[0, n]
end
def later(i, log)
  "abc"[i, (log << "length"; 2)]
end
p from_brackets(1), from_slice(1), from_byte(1), from_length(1)
log = ["start"]
p later(1, log)
begin; from_brackets(nil); rescue TypeError => e; p e.message; end
begin; from_slice(nil); rescue TypeError => e; p e.message; end
begin; from_byte(nil); rescue TypeError => e; p e.message; end
begin; from_length(nil); rescue TypeError => e; p e.message; end
begin; later(nil, log); rescue TypeError => e; p e.message; end
p log
