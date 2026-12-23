use strict;
use warnings;
use POSIX qw(mktime);
use Test::More;

my ($day, $month, $year) = (localtime)[3 .. 5];

is((localtime mktime(0, 0, 12, $day, $month, $year + 1))[3], $day, 'next year');
is((localtime mktime(0, 0, 12, $day + 1, $month, $year))[5], $year, 'tomorrow');
is((localtime mktime(0, 0, 0, $day, $month, $year))[2], 0, 'start of today');
done_testing;
