$stdout.sync = true
require "open3"
require "tmpdir"
compiler = ENV.fetch("SPINEL", "bin/spinel")
opts = ENV.key?("OPT") ? [ENV.fetch("OPT")] : []
opts += ENV.fetch("LANE","").split
files = ARGV.empty? ? File.readlines(File.join(__dir__, "sample"), chomp: true) : ARGV
queue = Queue.new
files.each { |f| queue << f }
queue.close
workers = Array.new(3) do
  Thread.new do
    Dir.mktmpdir do |dir|
      exe = File.join(dir, "run")
      while (file = queue.pop)
        unless File.file?(file)
          puts "#{file} absent"
          next
        end
        _, trace, ok = Open3.capture3(compiler, *opts, "--lir", "--lir-trace", "-S", file)
        entries = trace.lines.grep(/^method /)
        selected = entries.grep(/ backend=lir /)
        results = [file, entries.length, selected.length]
        results << "failed_emit=#{trace.lines.last}" unless ok.success?
        if ok.success? && file.start_with?("test/") && !selected.empty?
          _, diag, built = Open3.capture3(compiler, *opts, "--lir", "--lir-trace", file, "-o", exe)
          results << "changed_selection" unless diag.lines.grep(/^method /) == entries
          if built.success?
            [{}, {"SPINEL_GC_STRESS"=>"2", "SPINEL_GC_VERIFY"=>"1"}].each do |env|
              out, err, status = Open3.capture3(env, exe)
              results << (status.success? && out.b == File.binread("#{file}.expected") ? "pass" : "FAIL=#{[status.to_s,out[0,60],err[0,60]].inspect}")
            end
          else
            results << "failed_build=#{diag.lines.last}"
          end
        end
        puts results.join(" ")
      end
    end
  end
end
workers.each(&:value)
