def update(a, i, v)
  a[i] += v
end
def change(a, b)
  a[(a = b; 0)] += 8
end
def more(a,i,x)
  a[i] += (a[i] = x; 1)
end
def inc(h, k)
  h[k] += 1
end
def mod(h, k, v)
  h[k] += (k << "!"; v)
end
a=[2]
b=[3]
p change(a,b), a,b
p more(a,0,42),a
begin
 p update([1],2,5)
rescue NoMethodError=>e
 p e.name
end
h=Hash.new(7)
p inc(h,"a"),h
h={"a"=>2}
p mod(h,+"a",3),h
