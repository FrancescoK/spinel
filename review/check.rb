require "open3"
require "tmpdir"
require "rbconfig"
compiler = ENV.fetch("SPINEL","bin/spinel")
Dir.mktmpdir do |tmp|
  (ARGV.empty? ? Dir[File.join(__dir__, "probes", "*.rb")].sort : ARGV).each do |src|
    expected, err, status = Open3.capture3(RbConfig.ruby, "--enable=frozen-string-literal", src)
    puts "#{File.basename(src)} Ruby #{expected.inspect} #{err[0,120]}"
    next unless status.success?
    [[], %w[--lir --lir-trace]].each_with_index do |flags, i|
      bin = File.join(tmp, "binary")
      _, err, status = Open3.capture3(compiler, *flags, src, "-o", bin)
      if i == 1
        puts "  " + err.lines.grep(/^method /).map{|line| line.split[1] + "=" + (line.include?("backend=lir") ? "lir" : line.split.last)}.join(" ")
      end
      unless status.success?
        puts "  #{i} build error #{err.lines.reject{|line|line.start_with?("method ")}.join[0,330]}"
        next
      end
      results = [{}, {"SPINEL_GC_STRESS"=>"2","SPINEL_GC_VERIFY"=>"1"}].map do |env|
        actual, err, status = Open3.capture3(env, bin)
        expected == actual && status.success? ? "PASS" : "FAIL #{actual.inspect} #{err[0,130]}"
      end
      puts "  #{i == 0 ? 'default' : 'LIR'} #{results.join(" / ")}"
    end
  end
end
