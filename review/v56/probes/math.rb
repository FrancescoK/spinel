def root(x)
  Math.sqrt(x)
rescue
  -2.0
end
def logbase(x, y) = Math.log(x, y)
def trig(x,y) = [Math.atan2(x,y),Math.hypot(x,y),Math.cos(x)]
def order(x)
  Math.log((x = x + 1), (x = x + 1))
end
def both(x)
  Math.hypot(x, (x = 4))
end
def dom(x,s)
  keep = s + "!"
  begin
    Math.acos(x)
    "ok"
  rescue
    keep
  end
end
p root(-1), root(4), logbase(8,2), trig(3,4), order(2), both(3), dom(2, "kept")
