#!/usr/bin/perl
# Same as pack_ds_rom.py, for machines without Python (the build .bat runs it
# inside the BlocksDS Docker image, which ships Perl): appends a NitroFS
# holding one file (assets.pak) to a built plain-DS .nds and patches the header.
#   perl pack_ds_rom.pl <in.nds> <assets.pak> <out.nds> [name]
use strict;
use warnings;

sub align { my ($n, $a) = @_; return int(($n + $a - 1) / $a) * $a; }
sub crc16 {
    my ($data) = @_;
    my $crc = 0xFFFF;
    for my $b (unpack('C*', $data)) {
        $crc ^= $b;
        for (1 .. 8) { $crc = ($crc & 1) ? (($crc >> 1) ^ 0xA001) : ($crc >> 1); }
    }
    return $crc & 0xFFFF;
}

my ($romPath, $pakPath, $outPath, $name) = @ARGV;
die "usage: pack_ds_rom.pl <in.nds> <assets.pak> <out.nds> [name]\n" unless defined $outPath;
$name = 'assets.pak' unless defined $name;
die "bad name\n" unless length($name) > 0 && length($name) < 128;

open(my $rf, '<:raw', $romPath) or die "cannot read $romPath: $!\n";
local $/; my $rom = <$rf>; close $rf;
die "not a .nds\n" if length($rom) < 0x200;
my $pakSize = -s $pakPath;
die "cannot read $pakPath\n" unless defined $pakSize;

my $fnt = pack('Vvv', 8, 0, 1) . pack('C', length($name)) . $name . "\0";
$fnt .= "\0" x (align(length($fnt), 4) - length($fnt));

my $base = align(length($rom), 0x200);
my $fntOff = $base;
my $fatOff = align($fntOff + length($fnt), 4);
my $fatSize = 8;
my $magicOff = $fatOff + $fatSize;
my $dataOff = align($magicOff + 8, 0x200);
my $dataEnd = $dataOff + $pakSize;

$rom .= "\0" x ($fntOff - length($rom));
$rom .= $fnt;
$rom .= "\0" x ($fatOff - length($rom));
$rom .= pack('VV', $dataOff, $dataEnd);
$rom .= 'NitroFS!';
$rom .= "\0" x ($dataOff - length($rom));

my $total = $dataEnd;
my $cap = 0;
$cap++ while ((0x20000 << $cap) < $total);

substr($rom, 0x40, 16) = pack('VVVV', $fntOff, length($fnt), $fatOff, $fatSize);
substr($rom, 0x14, 1) = pack('C', $cap);
substr($rom, 0x80, 4) = pack('V', $total);
if ((ord(substr($rom, 0x12, 1)) & 0x02) && length($rom) > 0x214) {
    substr($rom, 0x210, 4) = pack('V', $total);
}
substr($rom, 0x15E, 2) = pack('v', crc16(substr($rom, 0, 0x15E)));

open(my $of, '>:raw', $outPath) or die "cannot write $outPath: $!\n";
print $of $rom;
open(my $pf, '<:raw', $pakPath) or die "cannot read $pakPath: $!\n";
my $buf;
while (my $n = read($pf, $buf, 1 << 20)) { print $of $buf; }
close $pf;
my $pad = align($total, 0x200) - $total;
print $of "\0" x $pad if $pad;
close $of;
printf("wrote %s: %d bytes, nitro FNT\@0x%x FAT\@0x%x data\@0x%x (%d), cap=%d\n",
       $outPath, $total, $fntOff, $fatOff, $dataOff, $pakSize, $cap);
