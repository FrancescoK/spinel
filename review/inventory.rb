require "open3"
$stdout.sync=true
bin=ENV.fetch("SPINEL","bin/spinel")
lane=ENV.fetch("LANE","").split
queue = Queue.new
files=ARGV.empty? ? Dir["test/*.rb"].sort.select{|f|File.file?(f+".expected")} : ARGV
files.each{|f|queue << f}
queue.close
Array.new(Integer(ENV.fetch("JOBS","3"))) do
  Thread.new do
    while file=queue.pop
      _,diag,status=Open3.capture3(bin, *lane, "--lir","--lir-trace","-S",file)
      trace=diag.lines.grep(/^method /)
      n=trace.count{|l|l.include?(" backend=lir ")}
      why=diag.lines.grep(/verif|assertion|error:|failed/i).first || diag.lines.last || status.to_s
      puts [file,trace.size,n,status.success? ? "ok" : "FAIL #{why.strip}"].join("\t")
      if ENV["TRACE"]
        warn trace.map{|line|"#{file} #{line}"}.join if trace.any?
      end
    end
  end
end.each(&:value)
