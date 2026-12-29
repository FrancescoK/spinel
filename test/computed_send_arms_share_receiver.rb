# The methods a computed send may reach read the one receiver: a String's appending method, whose block argument may run
# code, takes a copy of it for itself alone.
class V; def method_missing(n, *a, **k, &b) = [n, a, k]; end
def try = p((yield rescue [$!.class, $!.message]))
rs = ["ab"]
go = ->(n, t, rs) { try { rs[0].send(n.to_s, &t) } }
%i[sum size upcase none].each { |n| go.call(n, :to_s, rs) }
kw = ->(n, t, rs) { try { rs[0].send(n.to_s, **{}, &t) } }
%i[sum bytes].each { |n| kw.call(n, nil, rs) }
