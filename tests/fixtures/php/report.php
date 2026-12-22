<?php
// Prints TAP, so the fixture needs no test library.
setlocale(LC_ALL, '');

$tests = [
    'price' => fn() => sprintf('%.1f', 1.5) === '1.5',
    'epoch minute' => fn() => date('i', 0) === '00',
    'clean' => fn() => sprintf('%.1F', 1.5) === '1.5',  // capital F ignores the locale
];
if ($argc > 1) $tests = array_intersect_key($tests, array_flip(array_slice($argv, 1)));

$n = $failed = 0;
foreach ($tests as $name => $test) {
    $passed = $test();
    $failed += !$passed;
    echo $passed ? 'ok ' : 'not ok ', ++$n, " - $name\n";
}
exit($failed ? 1 : 0);
