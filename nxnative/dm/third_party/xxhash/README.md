The unmodified xxHash v0.8.2 single header and BSD 2-Clause license from
`deps/xxhash/` in the [xxhash 3.8.2 source distribution](https://pypi.org/project/xxhash/3.8.2/#files).
The source archive SHA-256 matched PyPI's
`2506a631a506c01db09d6eae288d731a0ba4f58a9e7a8c805dca08c61a9267a4`.
The header SHA-256 is `be275e9db21a503c37f24683cdb4908f2370a3e35ab96e02c4ea73dc8e399c43`.

The RomFS reader uses XXH3_64bits with XXH_INLINE_ALL. The packer uses
the Python xxhash binding. Both use the default seed.
