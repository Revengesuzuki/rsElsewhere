use strict;
use warnings;
use Test::More tests => 1;

is((gmtime(0))[1], 0, 'clean');
