def local_state(x, d)
  a = x
  begin
    a = x + 17
    x / d
  rescue
    a
  end
end

def cleanup_state(x, d, log)
  tmp = 10
  begin
    tmp = x + 17
    x / d
  ensure
    log << tmp
  end
end

def modify_parameter(x, d)
  begin
    x = x + 17
    10 / d
  rescue
    x
  end
end

p local_state(4, 0), local_state(4, 2), modify_parameter(4, 0)
log = [0]
begin
  cleanup_state(4, 0, log)
rescue ZeroDivisionError
  p log
end
