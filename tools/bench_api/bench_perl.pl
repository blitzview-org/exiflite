#!/usr/bin/env perl
# tools/bench_api/bench_perl.pl -- the in-process benchmark of the Perl
# Image::ExifTool: one ExifTool object, FastScan 1 and Duplicates 0 as for
# `exiftool -fast`, ImageInfo with the tags per file, in one Perl process
# (bench_api.h: the same arguments and output).
#
#   perl -IEXIFTOOL_LIB tools/bench_api/bench_perl.pl LISTFILE CASE SECONDS
#   perl -IEXIFTOOL_LIB tools/bench_api/bench_perl.pl -check LISTFILE
use strict;
use warnings;
use Image::ExifTool;
use Time::HiRes qw(time);

my @TAGS = qw(DateTimeOriginal OffsetTimeOriginal XMP:Subject IPTC:Keywords Orientation
              ImageWidth ImageHeight ThumbnailOffset ThumbnailLength);
my $et = Image::ExifTool->new;
$et->Options(FastScan => 1, Duplicates => 0);
my $sink = 0;

sub list {
    open(my $f, '<', $_[0]) or die "$_[0]: $!\n";
    my @files = grep { length } map { s/[\r\n]+$//r } <$f>;
    return @files;
}

sub read_one {
    my ($path, $dump) = @_;
    my $info = $et->ImageInfo($path, @TAGS);
    for my $key (keys %$info) {
        my $v = $info->{$key};
        $v = join(', ', @$v) if ref $v eq 'ARRAY';
        $sink += length $v;
        if ($dump and $key !~ / / and $key ne 'Error' and $key ne 'Warning') {
            (my $base = $path) =~ s{.*/}{};
            print "$base\t$key\t$v\n";
        }
    }
}

if (@ARGV == 2 and $ARGV[0] eq '-check') {
    read_one($_, 1) for list($ARGV[1]);
    exit 0;
}
@ARGV == 3 or die "usage: bench_perl.pl LISTFILE CASE SECONDS | -check LISTFILE\n";
my ($listfile, $case, $limit) = @ARGV;
my @files = list($listfile);
read_one($_) for @files;                  # warm-up
my (@t, $total);
$total = 0;
while (@t < 5 or ($total < $limit and @t < 100000)) {
    my $start = time;
    read_one($_) for @files;
    my $r = time - $start;
    push @t, $r;
    $total += $r;
}
@t = sort { $a <=> $b } @t;
my $n = @t;
my $median = $n % 2 ? $t[$n / 2] : ($t[$n / 2 - 1] + $t[$n / 2]) / 2;
printf "exiftool\t%s\t%d\t%d\t%.9g\t%.9g\t%s\n", $case, scalar @files, $n,
       $median / @files, $t[0] / @files, $Image::ExifTool::VERSION;
