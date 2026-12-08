# Archives for tests/test_unpack.cpp, test_unpack_write.cpp and test_unpack_child.cpp

The unpack tests read these with grab's own read (src/unpack.cpp: UnRAR for rar, libarchive for
zip and 7z). Every other archive they need they write themselves: stored RAR4 with
tests/rar4_writer.hpp, zip and 7z with libarchive's own writer. The tests change one byte of a copy
of each, or leave a part out of a copy of a set, to see the read fail; these files stay as they are
(`.gitattributes` keeps them binary).

The RAR5 archives were made with WinRAR 7.20's Rar.exe. Their content is two files the tests make
again to compare with (`unpack_sample` in test_unpack.cpp): `sample.bin`, 7000 bytes from seed 1,
and `notes.txt`, 300 bytes from seed 2. Each byte is a space when bits 16 and up of the generator's state are a
multiple of 7, else the letter `'a' + (state >> 24) % 26`; the state starts at the seed and steps
as `state * 1664525 + 1013904223` (mod 2^32) before each byte. Both files had the time 2026-01-02
00:04:06 UTC.

| File | Made with | What it is |
|---|---|---|
| `rar5-stored.rar` | `Rar.exe a -m0 -ma5 -ep1 rar5-stored.rar sample.bin notes.txt` | stored RAR5, one part |
| `rar5-stored-set.part1.rar` to `.part4.rar` | `Rar.exe a -m0 -ma5 -v2500b -ep1 rar5-stored-set.rar sample.bin notes.txt` | stored RAR5 in 4 parts of 2500 bytes; the last is 375 bytes, which libarchive 3.8.10 and 3.8.11 can't read |
| `rar5-compressed.rar` | `Rar.exe a -m3 -ma5 -ep1 rar5-compressed.rar sample.bin notes.txt` | compressed RAR5, one part |
| `rar5-solid.rar` | `Rar.exe a -cfg- -m3 -s -ma5 -ep1 rar5-solid.rar sample.bin notes.txt` | solid compressed RAR5, one part; `-s` puts notes.txt first |
| `rar5-password-set.part1.rar`, `.part2.rar` | `Rar.exe a -cfg- -m0 -ma5 -pgrab -v5000b -ep1 rar5-password-set.rar sample.bin notes.txt` | stored RAR5 in 2 parts, the files' data encrypted with the password `grab` |
| `rar5-headers-set.part1.rar`, `.part2.rar` | `Rar.exe a -cfg- -m0 -ma5 -hpgrab -v5000b -ep1 rar5-headers-set.rar sample.bin notes.txt` | the same with the headers encrypted too (names and all) |
| `rar5-stream.rar` | `Rar.exe a -os -ma5 -ep1 rar5-stream.rar host.txt` | RAR5 of one file that has an NTFS stream: `host.txt`, 32 bytes (`hello stream host, twenty-eight` and a line feed), and its 16-byte stream `:Zone.Identifier`, which `-os` (WinRAR's "Save file streams") keeps in a service record after the file |
| `rar5-junction.rar` | `Rar.exe a -ol -ma5 -m0 -tsm- -tsc- -tsa- rar5-junction.rar a.txt j` | stored RAR5 of `a.txt` (24 bytes, `a file beside a junction`) and `j`, an NTFS junction to `C:\Windows` made by `mklink /J`, stored as a link (`-ol`): a folder link the unpack must skip and count |
| `7z-big-dictionary.7z` | `7z.exe a -t7z -m0=lzma2 -mx1 -mhc=off -mtm=off -mtc=off -mta=off big.7z a.txt`, then its LZMA2 property byte set from 0 to 36 (a 1 GiB dictionary) and both header CRCs written again | 7z of `a.txt` (460 bytes: `needs a big dictionary ` 20 times) whose decoder asks for 1 GiB: the memory-limit case runs the child in a job of 64 MiB; `7z t` says Everything is Ok |
| `rar4-compressed.rar` | libarchive 3.8.11's `libarchive/test/test_read_format_rar_compress_normal.rar.uu`, decoded | compressed RAR4 (WinRAR 7 can't make RAR4) |

`UnRAR t` (7.20) says "OK" for every file of each RAR5 one, the password ones with `-pgrab`.
`rar4-compressed.rar` is libarchive's test file, under libarchive's licence (BSD-2-Clause,
licenses/libarchive.txt); it holds `LibarchiveAddingTest.html` (20111 bytes), `testlink` (a link),
`testdir/test.txt`, `testdir/LibarchiveAddingTest.html`, `testdir` and `testemptydir`.
