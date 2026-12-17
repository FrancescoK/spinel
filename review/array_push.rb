# Run from the repository root with ruby review/array_push.rb.
require "open3"
require "rbconfig"
require "tmpdir"

SPINEL = ENV.fetch("SPINEL", "bin/spinel")
STRESS = {"SPINEL_GC_STRESS" => "2", "SPINEL_GC_VERIFY" => "1"}

def run(*args)
  out, err, status = Open3.capture3(*args)
  abort "#{args.inspect} failed (#{status})\n#{err}" unless status.success?
  [out, err]
end

def check(file, native:, legacy:)
  src = "review/probes/push_#{file}.rb"
  expected, = run(RbConfig.ruby, "--enable=frozen-string-literal", src)
  dump, trace = run(SPINEL, "--lir", "--plan-check", "--repr-check", "--lir-trace", "--dump-lir", src)
  backends = trace.scan(/^method (\S+) .*?backend=(\w+)/).to_h
  { "lir" => native, "legacy" => legacy }.each do |backend, names|
    names.each { |name| abort "#{src} expected #{name} on #{backend}\n#{trace}" unless backends[name] == backend }
  end
  Dir.mktmpdir do |dir|
    bin = File.join(dir, "run")
    [[], %w[--lir --lir-trace]].each do |flags|
      _, log = run(SPINEL, *flags, src, "-o", bin)
      if !flags.empty? && log.lines.grep(/^method /) != trace.lines.grep(/^method /)
        abort "#{src} selection changed in executable build"
      end
      [{}, STRESS].each do |env|
        actual, = run(env, bin)
        abort "#{src} #{flags} #{env} expected #{expected.inspect}, got #{actual.inspect}" unless expected == actual
      end
    end
  end
  puts "#{file} passed both backends, normal and GC stress"
  dump
end

run(SPINEL, "--check-lir-verify", "review/probes/aliases.rb")
dump = check("family",
  native: %w[add_push add_shovel add_append statements optional float_optional string_value mixed literal saved grow nested],
  legacy: %w[multi spread zero])
functions = dump.split(/(?=^fn )/).to_h { |body| [body[/^fn (\w+)/, 1], body] }
{"add_push" => "push", "add_shovel" => "<<", "add_append" => "append"}.each do |name, op|
  body = functions.fetch("sp_#{name}")
  receiver = body[/array_push #{Regexp.escape(op)} (v\d+),/, 1]
  abort "wrong store or return in #{name}" unless receiver && body.lines.last.strip == "ret #{receiver}"
end
writes = functions.fetch("sp_literal").scan(/array_push (\S+) /).flatten
abort "unexpected literal construction #{writes}" unless writes == %w[<init> <init> append]
check("dispatch", native: %w[safe ordinary frozen_push tick], legacy: [])
reopen = check("reopen", native: %w[make], legacy: %w[reopened custom])
abort "construction with overridden << sent a method" unless reopen.scan(/array_push (\S+) /).flatten == %w[<init> <init>]
