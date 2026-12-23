use strict;
use warnings;
use POSIX qw(strftime);
use Test::More;

# No "use locale" needed: strftime() always follows the system language.
is(strftime('%B', gmtime(0)), 'January', 'month name');
is((localtime(0))[1], 0, 'epoch minute');
done_testing;
