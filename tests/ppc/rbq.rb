# rbq.rb: Snow Leopard's Ruby 1.8.7 (PowerPC): core classes, bignums and floats, regexps, Marshal, threads,
# IO through a pipe to a child, Zlib, Digest, YAML, and RubyCocoa (Foundation objects, a Ruby NSObject subclass
# called through performSelector). Facts only.
require 'zlib'
require 'digest/md5'
require 'digest/sha1'
require 'yaml'
require 'thread'
puts "version #{RUBY_VERSION} platform ppc #{RUBY_PLATFORM.include?('powerpc')} big #{[1].pack('s') == "\0\1"}"
puts "bignum #{2 ** 100} #{(10 ** 20) / 7} #{-7 / 2} #{-7 % 3} #{0x7fffffff + 1}"
puts "float #{0.1 + 0.2} #{Math.sqrt(2)} #{1.0 / 0} #{(2.675 * 100).round / 100.0} #{1e16.to_i}"
puts "string #{'hello world'.split.map { |w| w.capitalize }.join(' ')} #{'abc'.succ} #{'%05.1f|%-4s|%x' % [3.14159, 'ab', 255]}"
m = 'a@b.com c@d.org'.scan(/(\w+)@(\w+)\.(com|org)/)
puts "regexp #{m.inspect} #{'Hello hello'.gsub(/hello/i, 'bye')}"
puts "hash #{{ 'b' => 2, 'a' => 1 }.sort.inspect} array #{[3, 1, 2].sort.reverse.inspect} #{(1..10).inject { |s, x| s + x }}"
data = 'the quick brown fox ' * 100
puts "zlib #{Zlib::Deflate.deflate(data).size} crc #{Zlib.crc32(data)} inflate #{Zlib::Inflate.inflate(Zlib::Deflate.deflate(data)) == data}"
puts "digest #{Digest::MD5.hexdigest(data)} #{Digest::SHA1.hexdigest(data)[0, 16]}"
obj = { 'a' => [1, 2.5, nil, true], 'b' => 'text' }
puts "marshal #{Marshal.load(Marshal.dump(obj)) == obj} yaml #{YAML.load(YAML.dump(obj)) == obj}"
q = Queue.new; total = 0; mu = Mutex.new
ts = (0...4).map { |i| Thread.new { 1000.times { mu.synchronize { total += 1 } }; q << i } }
ts.each { |t| t.join }
got = []; 4.times { got << q.pop }
puts "threads #{total} #{got.sort.inspect}"
IO.popen('echo from child') { |io| puts "popen #{io.read.chomp}" }
r, w = IO.pipe
if fork.nil?
  r.close; w.write('child wrote'); w.close; exit!(4)
end
w.close; puts "fork pipe #{r.read}"; Process.wait; puts "child status #{$?.exitstatus}"
require 'osx/cocoa'
include OSX
s = NSString.stringWithString('a,b,c')
puts "rubycocoa #{s.componentsSeparatedByString(',').to_a.map { |x| x.to_s }.inspect} #{NSString.stringWithString('abc').uppercaseString}"
class Acc < NSObject
  attr_reader :total
  def init; @total = 0; self; end
  def add(n); @total += n.to_i; self; end
end
a = Acc.alloc.init
(1..10).each { |i| a.performSelector_withObject('add:', NSNumber.numberWithInt(i)) }
puts "subclass #{a.total} #{a.respondsToSelector('add:')}"
arr = NSArray.arrayWithArray(['pear', 'Apple', 'fig'])
puts "nsarray #{arr.count} #{arr.objectAtIndex(1)} #{arr.containsObject('fig')}"
