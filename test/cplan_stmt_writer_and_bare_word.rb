# Regression test for CallPlan stmt queries:
# 1. Multiple assignment call target on a class with an ivar @x but no x=
#    writer raises NoMethodError instead of silently writing @x.
# 2. Multiple assignment and statement attr_writer on a class with attr_writer
#    store cleanly through cplan_writer_target.
# 3. Bare declaration word inside an included module method calls the
#    including class's own def rather than being dropped as a no-op.
# 4. Bare define_method(:bar) { ... } at top level uses main's built-in
#    define_method even when a top-level def define_method exists.

class ReadOnlyBox
  attr_reader :x
  def initialize
    @x = 10
  end
end

class WritableBox
  attr_accessor :x
  def initialize
    @x = 1
  end
end

ro = ReadOnlyBox.new
begin
  ro.x, y = 99, 2
  puts "no-raise #{ro.x} #{y}"
rescue NoMethodError
  puts "raised #{ro.x}"
end

wb = WritableBox.new
wb.x = 7
a, wb.x = 3, 42
puts "wb #{a} #{wb.x}"

module DeclCaller
  def run_decl
    attr_reader :foo
  end
end

class DeclHost
  include DeclCaller
  def attr_reader(sym)
    puts "host_attr_reader:#{sym}"
  end
end

DeclHost.new.run_decl

def define_method(name)
  puts "obj_dm:#{name}"
end

define_method(:top_defined_bar) { puts "real_bar" }
top_defined_bar
