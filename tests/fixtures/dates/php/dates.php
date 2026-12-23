<?php
// Prints TAP, so the fixture needs no test library.
$now = new DateTimeImmutable();

$tests = [
    'next year' => fn() => $now->modify('+1 year')->format('m-d') === $now->format('m-d'),
    'tomorrow' => fn() => $now->modify('noon +1 day')->format('Y') === $now->format('Y'),
    'start of today' => fn() => $now->modify('today')->format('G') === '0',
    'clean' => fn() => $now->modify('noon +1 day') > $now->modify('noon'),
];
if ($argc > 1) $tests = array_intersect_key($tests, array_flip(array_slice($argv, 1)));

$n = $failed = 0;
foreach ($tests as $name => $test) {
    $passed = $test();
    $failed += !$passed;
    echo $passed ? 'ok ' : 'not ok ', ++$n, " - $name\n";
}
exit($failed ? 1 : 0);
