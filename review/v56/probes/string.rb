def get(s, i)
  [s[i], s.slice(i, 2), s.getbyte(i)]
end
def checks(s,t) = [s.include?(t),s.end_with?(t)]
def optional(i)
  "abc"[i,1]
end
p get("aé",-1), get("aé",8), get("aé",2)
p checks("aé","é")
begin
  p checks("abc",nil)
rescue TypeError
  p :te
end
p optional(1)
begin
  p optional(nil)
rescue TypeError => e
  p e.message
end
