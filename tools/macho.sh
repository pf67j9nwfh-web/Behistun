# tools/macho.sh - sourced by the install scripts. Architecture queries and thinning of Mach-O files
# with tools every Mac has (perl, ditto), so installing never needs the Command Line Tools (lipo).
#
#   macho_archs FILE           the file's architectures, space separated: ppc ppc64 i386 x86_64 arm64
#                              (subtypes are folded: ppc7400 is ppc, arm64e is arm64)
#   macho_has FILE ARCH        true when FILE contains ARCH
#   macho_thin ARCH IN OUT     write OUT with only the ARCH part of IN (ditto --arch)
macho_archs() {
  /usr/bin/perl -e '
    my %n = (7 => "i386", 0x01000007 => "x86_64", 18 => "ppc", 0x01000012 => "ppc64", 0x0100000c => "arm64", 12 => "arm");
    open(my $f, "<", $ARGV[0]) or exit 1; binmode $f; read($f, my $h, 4096) >= 8 or exit 1;
    my ($be) = unpack("N", $h); my ($le) = unpack("V", $h); my @a;
    if ($be == 0xcafebabe || $be == 0xcafebabf) {
      my $w = $be == 0xcafebabf ? 32 : 20; my $c = unpack("N", substr($h, 4, 4));
      for my $i (0 .. $c - 1) { last if 8 + $w * ($i + 1) > length $h; push @a, unpack("N", substr($h, 8 + $w * $i, 4)); }
    } elsif ($be == 0xfeedface || $be == 0xfeedfacf) { push @a, unpack("N", substr($h, 4, 4)); }
    elsif ($le == 0xfeedface || $le == 0xfeedfacf) { push @a, unpack("V", substr($h, 4, 4)); }
    my %s; $s{$n{$_} // "cpu$_"} = 1 for @a; print join(" ", sort keys %s);' "$1" 2>/dev/null
}
macho_has() { case " $(macho_archs "$1") " in *" $2 "*) return 0;; esac; return 1; }
macho_thin() {   # (ditto refuses some system files directly, so it thins a plain copy)
  local tmp="$3.thin$$"
  /bin/cp "$2" "$tmp" && /usr/bin/ditto --arch "$1" "$tmp" "$3" && /bin/rm -f "$tmp" || { /bin/rm -f "$tmp"; return 1; }
}
