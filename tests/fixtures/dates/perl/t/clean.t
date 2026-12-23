use strict;
use warnings;
use POSIX qw(mktime);
use Test::More tests => 1;

my ($day, $month, $year) = (localtime)[3 .. 5];
is((localtime mktime(0, 0, 12, $day, $month, $year))[3], $day, 'clean');
