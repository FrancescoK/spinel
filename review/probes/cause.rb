def blow_up(i)
  if i == 1
    raise Exception, "outer", cause: RuntimeError.new("inner")
  elsif i == 2
    raise Exception.new("outer"), cause: RuntimeError.new("inner")
  elsif i == 3
    raise Exception, "outer", cause: nil
  end
  10
end

def through_rescue(i)
  begin
    blow_up(i)
    1
  rescue
    2
  end
end

def through_ensure(i, log)
  begin
    blow_up(i)
    1
  ensure
    log << "clean"
  end
end

i = 1
while i <= 3
  begin
    through_rescue(i)
  rescue Exception => e
    p e.message, e.cause && e.cause.message
  end
  begin
    through_ensure(i, ["start"])
  rescue Exception => e
    p e.message, e.cause && e.cause.message
  end
  i += 1
end
