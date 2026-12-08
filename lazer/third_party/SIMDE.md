`simde-0.8.2.tar.gz` contains the `simde/` headers and `COPYING` from
https://github.com/simd-everywhere/simde, tag `v0.8.2`, commit
`71fd833d9666141edcd1d3c109a80e228303d8d7` (MIT license).

Archive SHA-256:
`c4e15cafc69b50ef52fbc3fa45e7022d4c6cda3e82682abc40bbcfd318c013eb`.

It is bundled so portable builds do not need a network download. Reproduce with:

```
git archive --format=tar.gz --prefix=simde-0.8.2/ \
  --output=simde-0.8.2.tar.gz v0.8.2 simde COPYING
```

`src/portable_simd.h` supplies the small set of operations used by this project
that this SIMDe release does not implement. Native AVX-512 builds do not include
SIMDe or those replacements.
