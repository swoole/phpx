<?php
$first = 'changed';
unset($second);
$created = ['new'];
if (isset($nested)) {
    $nested['value'] = 'changed';
}
if (isset($shared)) {
    $shared = 'reference changed';
}
if ($make_object ?? false) {
    $temporary = new PhpxScopeTemporary;
}
if ($throw ?? false) {
    throw new RuntimeException('included scope failed');
}
return [
    'first' => $first,
    'second_exists' => isset($second),
    'created' => $created,
    'nested' => $nested ?? null,
    'shared' => $shared ?? null,
];
