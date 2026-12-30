# disk

A torrent's files: opening, writing, reading, checking, moving, renaming and deleting them. This page says how it works, what to call, how fast it is and where it differs from libtorrent.

## Who does what

- **Lanes read and write.** `Store.write`, `read` and `send` run on the lane that has the connection, straight between the socket's buffer and the file. There is no write cache: a block is in its file when `write` returns, and the system's page cache does the rest. A fast download has lanes write for each other, and until then its blocks wait in memory, up to `max_queued_disk_bytes` of them. After that each lane writes what it reads before it reads more. For peers over uTP a task of its own writes (`docs/lane.md`). Nothing is ever read from the blocks that wait.
- **Jobs do the slow work.** Checks, moves, renames and deletes run in tasks of their own, one after the other for each torrent. Such a task is only there while a job waits, because an idle one would hold a thread. The task in `Lanes.run` starts them: `Jobs.send` says when one more is needed, and `Fabric.call` passes that on. Blood keeps the thread of a task that ended for 5 seconds, so jobs that come often start no new ones.
- **A gate keeps them apart.** A job that changes files shuts the torrent's gate and waits for the calls inside. A call that comes meanwhile fails at once with `is_busy()`, so a lane never waits. After it turned a call away, the next job lets one in first. It waits about 20 ms for that. A block that was turned away stays with its lane, which tries again and reads no more from that peer until then.

## Two promises

**A path may have bytes that are not UTF-8,** as Linux allows. Blood's text is UTF-8, so `codec.path_text` writes such a byte as a zero byte and the character of its number. `raw.blood` turns it back right before the system is called. A name is refused when it is written in any other way than that function writes it, so no file has two names.

**Nobody gets bytes that were not checked.** `read` and `send` refuse a piece until `passed` was called for it. `passed` is called after its hash matched, or for resume data whose files are there and have the right size. `read_back` reads other pieces, only to hash them. In seed mode a piece is hashed when a peer or the program first asks for it, and once is enough. Three things that libtorrent has too lift this, and only the program can ask for them: the flag `no_verify_files`, a move with `MoveMode.ResetUnchecked`, and the setting `disable_hash_checks`, which [lane.md](lane.md) warns of.

**Nothing leads out of the save folder.** Every folder on the way to a file is opened from the one before it, and a link there is refused. On Linux each step goes through `/proc/self/fd`, so swapping a folder for a link halfway changes nothing. On other systems a program running at the same time could still outrun the look at each folder. Three cases work without a setting: a save folder that is a link, one below a linked folder, and links that the torrent declares and that stay inside it. `follow_links` allows the others.

## Files

- Up to `file_pool_size` files are open, over all torrents. The one used longest ago closes first.
- A file that nobody used for `close_file_interval` seconds closes, if that is set.
- Up to 32 folders stay open for a second or two, so that the next file in one needs no walk from the save folder.
- A file gets its full size when it is first written. With `StorageMode.Allocate` it also gets its space before that, from the system or, where the system can't, by writing zeros. On Windows the system reserves it, but fills everything before a block with zeros when that block is written, so the first write near the end of a large file takes long. `enable_set_file_valid_data` skips those zeros. The program needs the right to manage volumes for it, and until a piece is written, whoever reads the file sees what lay on the disk before.
- Pieces that reach into a skipped file go to `.<info hash>.parts`, in libtorrent's format. A test reads a part file that libtorrent wrote.
- Once a skipped file is wanted, its bytes go from there to a new file beside it, `.<info hash>.parts.<number>`. That one is written out and gets the file's name when every byte is in it, so a disk error, a kill or a power cut leaves no file that lacks some. The lanes go on while the disk writes it. They wait only while it gets its name. A torrent can be `Seeding` before that, so a program that opens the file itself waits for `FilePrio`. `disk/moves_tests.blood` ends the move at every call.
- Another program may remove or change that new file. It counts only while it is the one that btorrent wrote, with the size and time it had, which is looked at again right before it gets its name. Otherwise it is made again from the part file, and then only its size counts, because not every file system keeps to the rest. If that fails too, or if the file has another size once it has its name, it is an error. Then nothing is removed, and the bytes are still in the part file. `disk/new_file_tests.blood` removes, cuts and replaces it at every call.
- Another program may also remove a file that the torrent has written to. It isn't made again with zeros where its bytes were: a write that finds it missing is an error, and so is a piece of a file that isn't there any more. While a file is open, it is looked at every five seconds as pieces pass, and at its last one. Once the torrent is resumed, everything is looked at and what is missing comes again. Only whether the file is there counts, not its size or its number.
  - A file that is whole may go. Nothing looks for it again before the next start or check, or until something is written to it.
  - A skipped one may go too, and that is no error. Pieces that it shares with others and that are not whole yet start over, with all their bytes in the part file. The peers that send them stay, since they did nothing wrong. Once it is wanted again, everything is checked and what is missing comes again.
  - The part file has a place for each piece, not for each file. So a start hashes the pieces in it that several skipped files share: one of those may have been removed, with bytes that only it had.
  - The part file may not go. If it does, that is an error as with a wanted file, at the next write to it or when a file is made from it.
  - A piece that it shares and that was whole can't be uploaded any more.
  - With v2 piece hashes that come only after the pieces, a file that was removed while it was open is noticed at the next start.
- What a move left undone is done when the files are looked at again: at the next start, or when the torrent is resumed. Bytes of pieces that count as checked are hashed before they move. If some are missing, the torrent is checked.
- Pieces that are still in the part file though their files are in place are hashed at each start until they match. A move that broke off in 0.1.0 left such pieces.
- Another program may hold a file open just then, such as a virus scanner on Windows, and the system refuses the new file its name. The file then stays skipped for the disk, its bytes stay in the part file, and everything else goes on: the other files, the download, reading pieces, uploads. The session tries again with the next tick and then about once a second. It keeps the new file for that, since a scanner would look at another one all over again. After ten seconds it is an error like any other, and `resume` tries again. Nothing waits meanwhile, neither a pause nor a removal nor the end of the program.
  - Until the file has its name, `want_range` answers 0 for it, `FilePrio` does not come, and the torrent does not become `Finished` or `Seeding`. That also holds for a start that finds such a file. A torrent that was `Finished` already stays so if nothing is missing.
  - What counts is `EBUSY`, which Linux gives for files on a Windows share, and on Windows access denied, if a file is there under the old or the new name or it is about the part file. Windows has no other error for a file that may not be written, so that one takes ten seconds too. A full disk, a folder without rights and all others are errors at once.
  - A part file that is held open when nobody needs it any more goes with a later flush.
- If another file is in a skipped one's place when that is wanted, it stays, and the torrent is checked.

## Checking

Each worker takes about 4 MiB of pieces at a time, so that a disk sees long runs. Eight v1 pieces are hashed side by side in vector registers, 256 KiB of each at a time. v2 and hybrid pieces are hashed one by one. `checking_mem_usage` is the most a worker holds, in blocks of 16 KiB. The default of 256 is twice what it needs.

A v2 file whose piece hashes are unknown is hashed as a whole and compared with its root. If they match, its pieces pass and the session learns their hashes.

A missing or short file costs its pieces. Any other error ends the check and stops the torrent, and the pieces found before it count.

What a check has read leaves the system's cache at once, so that checking a large torrent does not push out everything else. libtorrent does the same.

## The system's cache

- `disk_io_read_mode` set to `NoOsCache` drops bytes from the system's cache as soon as they were read.
- `disk/check/run.sh` shows on a real disk what these settings do, from what the system itself counts. CI runs it. It also makes a btrfs file system and looks at the mark that `disk_disable_copy_on_write` leaves on a file (`C` in `lsattr`). Where the kernel has no btrfs, `disk/check/vm.sh` runs it in a virtual machine.
- `disk_io_write_mode` set to `WriteThrough` has the system start to write bytes to the disk at once. On Linux nobody waits for that. Elsewhere each write waits, as in libtorrent.

Seen by hand on ext4 with a file of 500 MB: after a check 0% of it was cached, where it was 100% before we dropped it. Right after a write, 0 kB waited to be written, instead of 264,320 kB.

## How many tasks

- `aio_threads` says how many jobs such as moves and checks run at once, and can change while the session runs. It never means more than there are lanes, and without a job there are none. Lanes read and write blocks themselves.
- `hashing_threads` says how many tasks one check uses.

A session with one torrent and nobody to talk to had 14 to 15 threads and 7.9 MB of its own memory at 38dc8e2. With disk tasks only while jobs wait, and lanes that share one task, it has 8 and 7.3 MB (ef48326, 4 processors, 10 seconds after the start, 3 runs each). Processor time of a download of 1.5 GiB in 64 files stayed the same: 1.006 of what it was, with 4 seeds and with 16 (medians of 12 pairs).

A session answers and other torrents go on while files are checked. `disk/testdata/libtorrent.txt` has what libtorrent 2.1.2 did in the same cases, and in seed mode. The program that recorded it is not included.

## When the disk fails

A torrent stops at a disk error: `Alert.FileError` with the file's path, then `Alert.TorrentError`, then `Alert.TorrentPaused`. That also goes for files that cannot be looked at when the torrent is added, and for a file that cannot be made once it is wanted. After a failed check the torrent leaves the queue, and `resume` has it look at its files again.

If the disk cannot follow new file priorities, those still count. The torrent stops with the error, and `resume` has the disk try again.

What is wrong with a skipped file does not matter until the file is wanted.

## When somebody else's file has the name

The disk notes each file before it makes it or writes to it: its number, size and times, and the first bytes that go there, up to 8 KiB and at least 1 KiB. The notes are in the save folder, in `.<info hash>.notes`, so that a start knows the files that were made since the program last saved its resume data. Resume data has a copy under `known_files`, and of the two the later note of a file counts. A torrent that only seeds needs no notes on disk. The file goes at the first start that finds everything here and saved, because only then is it certain that the program saved that. Removing the torrent deletes it too, unless some wanted file isn't whole or lacks a piece: then it stays beside the files, as the part file does, and tells whose they are when the torrent is added again. Where it can't be written, a download goes on without it. If it is there and can't be read, the start fails with that error, because without it somebody else's file could count as the torrent's, and `resume` tries again.

The disk compares a file with its notes before it opens it to write, at a start, at `resume`, and when a file is chosen. While a file loads it looks every five seconds. A file that got whole is judged as a whole one until the torrent writes to it again, also while a piece that it shares with another file is missing. It isn't whole while one of its pieces came wrong. Where files have no numbers, as on exFAT and FAT32 on Windows, the torrent closes a file when it gets whole, and at the end before it notes it, because its time is set only then. On exFAT and FAT32 macOS can show a file's old time until it writes the new bytes out, so the disk syncs such a file before it notes it, and before it compares it at a start or at `resume`.

| What is there | Whose it is |
|---|---|
| nothing | The torrent makes the file. If somebody else's appears at that moment, it stays. |
| the noted number, size and times | the torrent's |
| an unfinished file | The torrent's if 1 KiB of the noted bytes is there, or if there is nothing in it but noted bytes and zeros. |
| a whole file that changed | The torrent's only if it has its full size. Beyond that its times have to be as noted and noted bytes there, or all of it was noted and is right, or each of its pieces is right or has lost its bytes. When a piece can't be told because the file beside it is gone or isn't the torrent's either, the file is refused. |
| a file without a note | The torrent's if it has its full size and one piece of it is right. |

A file that isn't the torrent's is never written to, and none of its bytes count. `Alert.FileError` names it, with "File exists". The torrent goes on with its other wanted files. It doesn't get finished without this one, which keeps its priority. If there is no other wanted file, the torrent stops.

`resume` has the torrent look again, and so does choosing the file again after it was skipped. Once the file is out of the way, the torrent's own is loaded.

In doubt a file is refused. After a power cut the torrent's own file can lack the noted bytes, and then it is refused too. `Session.recheck` takes it back: it is the word of a person that whatever has the names of the wanted files is the torrent's. Pieces that don't match are loaded again, which writes over what is there. So a program should call it only when a person asks, and say what it does. `Session.recheck_own` checks everything too and leaves other files alone, for a program that only wants to know what is right. So do the checks that btorrent starts by itself.

A few cases let other bytes in:

- Somebody copies over a file while it loads, or right after it was skipped. Up to five seconds of blocks can still be written into it. The same can happen to a new file that somebody makes after deleting the one that loads, because the system can give it the old file's number.
- Somebody writes over a file, with the same size, within a few milliseconds after the torrent wrote to it. Many file systems keep times in steps of that length, so the file looks unchanged and the torrent goes on with it.
- Somebody changes part of an unfinished file, and the noted bytes stay where they are.
- Somebody copies a backup over an unfinished file, in place and within ten seconds after a kill. The pieces that counted before then count without a look, also those that the backup lacks.
- A torrent that is added for the first time takes the files that are there for its own and writes to them. Removing a torrent with its files removes what has their names.
- `move_storage` with `MoveMode.Keep`, `Reset` or `ResetUnchecked` takes the files in the new folder that have the torrent's names for its own, and writes over what doesn't match. `Refuse` is the safe one: it fails when one is there, and changes nothing.
- Resume data of libtorrent and of earlier versions says nothing about whose files they are. At the first start with it a finished file of the right size is taken for the torrent's without a look. So is an unfinished one of the full size, even if none of its pieces is right yet. Either only blocks of an unfinished piece are known, or no piece that lies only in this file is claimed, and there is no such piece or one of them lacks a block, so that 16 KiB there are zeros. A claimed piece that is right doesn't count there if it has less than 1 KiB, as a file's last one can, because it is too small to tell whose the file is. On Windows libtorrent leaves an unfinished file shorter, so that it ends with the last block. A shorter one counts in the same way if one of its pieces is right or if it ends where a block does, unless all its pieces are claimed. Such a file is loaded over, also when it is somebody else's. The claimed pieces of any other unfinished file count without being read once one of its pieces is right. So a file that somebody changed before the update can count as finished until a check.
  - A file that is refused at the first start stays refused at each `resume` and later start, until all of it that isn't zeros is right or `Session.recheck` takes it back. A piece that it shares with another file keeps its claim, so that nothing is loaded over what somebody changed there. Nobody can download that piece from us. A file that was skipped after some of it had been loaded has no such protection: when somebody's own file has its name, the pieces that it shares can be loaded again, over what somebody changed beside it.
  - If the earlier version was killed while it loaded, its resume data can lack pieces that were there. What somebody changed in such a piece can be written over, also in a finished file beside the one that was loading.
- When the first start with such resume data has to check everything, or `Session.recheck_own` does it later, a finished one is refused if a piece of it is wrong and isn't only zeros. A piece that several files share counts against each of them, unless one that is missing, refused, unfinished or full of zeros explains it. Then what somebody changed in that piece of the others can be written over. Files that are right are refused together with a changed one that shares a wrong piece with them. `Session.recheck` takes them back, and it writes over the changed one, so whoever wants to keep that copies it first.

### What counts after a kill or a power cut

After a kill everything that was written is still there, and the claimed pieces count without being read. A power cut can lose what was written last. On Linux the disk then finds what is missing by the holes in the files, and reads the pieces there again. It also reads those that were written more than once, and those in the part file. Where the system can't name holes, as on Windows, on macOS and on some file systems, it reads all claimed pieces of the unfinished files once after an end that wasn't clean. Where files have no numbers, it does that at every start, and loads the blocks of unfinished pieces again. If the power goes there within seconds after a clean end, a piece that was lost can still count until a recheck.

Two differences from libtorrent. When a check fails, libtorrent says `file_error` and `torrent_checked` once for each read that was still under way, often dozens of times. We say `FileError` once and `TorrentChecked` not at all, because nothing was checked. And where the first read decides, libtorrent says that it paused before it names the error.

## When the disk is full

A write that fails because the disk is full or read-only, or because we lack permission, ends the download but not the torrent: it goes on uploading. After `optimistic_disk_retry` seconds an auto-managed torrent tries again.

`TorrentStatus.disk_full` is on until then, and `Session.try_disk_again` tries at once. `flags.upload_mode` stays what the program set, so a program may read the flags, change one and set them. libtorrent has one switch for both. The C and Python modules show it as libtorrent does: upload mode is on while the disk is full, and turning it off tries again.

## Limits

| | |
|---|---|
| Folders in one path | 256 |
| Bytes in one name | 255 |
| Largest file | 1,073,741,823 blocks of 16 KiB, as in libtorrent |
| Largest torrent | 2^48 - 1 bytes, as in libtorrent |

## Speed

Measured on 23 December 2026 on 4 virtual processors of an AMD EPYC, Linux 6.1, files in `/dev/shm`, nothing else running, ours and libtorrent 2.1.2's in turn. These numbers show what the code costs, not what a real disk gives.

Medians of 7 runs in MB/s, with the slowest and fastest. One file of 3,000 MB for the checks and 2,000 MB for the writes, in pieces of 1 MiB:

| | btorrent | libtorrent |
|---|---|---|
| Check v1, 1 thread | 1925 (1627 to 1980) | 1248 (1002 to 1311) |
| Check v1, 4 threads | 6441 (5311 to 7298) | 4899 (3785 to 5067) |
| Check v2, 1 thread | 1191 (1092 to 1221) | 1130 (946 to 1184) |
| Check v2, 4 threads | 4481 (3538 to 4708) | 4253 (3167 to 4344) |

Medians in milliseconds, 5 runs, 3 for hybrid. 20,000 files of 1 to 40,000 bytes in 200 folders, in pieces of 256 KiB:

| | btorrent | libtorrent |
|---|---|---|
| Check v1, 1 thread | 544 | 653 |
| Check v1, 4 threads | 235 | 288 |
| Check v2, 1 thread | 779 | 999 |
| Check v2, 4 threads | 290 | 442 |
| Check hybrid, 4 threads | 1091 | 1313 |

Hashing and writing one file as a download does, medians of 7 runs in MB/s:

| Threads | btorrent, 16 KiB a write | btorrent, 256 KiB a write | libtorrent, hashing + writing threads |
|---|---|---|---|
| 1 | 765 | 862 | |
| 2 | 1296 | 1516 | 1303 with 1 + 1 |
| 4 | 1314 | 1332 | 1280 with 2 + 2 |
| 5 | | | 1373 with 1 + 4 |
| 8 | | | 1078 with 4 + 4 |

A check of a file that is in the system's cache already is slower on ext4 than these numbers, because dropping it takes time: 1,996 MB/s with two threads, and 3,421 MB/s before we dropped it (one run each).

**One lane alone is slower than libtorrent**, which hashes and writes in two threads even at its smallest. From two lanes on we are level or a little ahead. Neither gets faster with more threads, because the system lets only one thread at a time write to a file. A download into several files does not have that limit.

To measure again: `blood build btorrent.disk.bench.main -o dbench`, then `dbench torrent FILE DIR WORKERS` or `dbench hash-write DIR MB PIECE_KB LANES WRITE_KB`. libtorrent was measured with a small C++ program around its library, a release build for x86-64-v3 with its `pread` back-end, which is not in this repository.

## The calls

- `btorrent.disk.Disk`: one for each session, made with `Disk.new(settings)`. It holds the open files of every torrent, up to `file_pool_size`, and the counters, which `Disk.stats` gives. `Disk.apply(settings)` takes changed settings, and `Disk.tick(now, idle)` closes files nobody used for `idle` nanoseconds. `Disk.close` comes after the last store.
- `btorrent.disk.Store`, one for each torrent and shared by the lanes, so its calls take it as a read parameter. `Store.open(disk, layout, save_path, options)` touches no file yet. `Options` has the pieces that passed, renamed files, priorities, the info hash and folder of the part file, `absolute` and `follow_links`.
- For lanes: `write(s, piece, start, bytes)`, `passed(s, piece)`, `forget(s, piece)`, `has(s, piece)`, `read(s, piece, start, length, mut out)`, `send(s, socket, piece, start, length) -> u64`. `read` and `send` refuse a piece until `passed` was called for it, and `write` refuses it after. `read_back` reads any piece, to hash it; give its bytes to nobody. `write` takes any length, and one call for several blocks is faster than a call for each. It refuses bytes for a pad file that are not zero.
- All calls fail with `btorrent.disk.Failure`: a `Fault`, the `Operation` and the file. While a job such as a move has the files, every other call fails at once with a failure whose `is_busy()` is true. Nothing is wrong then: try again once the job is done.
- For the session: `btorrent.disk.Jobs` runs slow work in tasks of its own. `Jobs.send(torrent, job)` queues a `Job`: `Load`, `Check`, `Move`, `Rename`, `Priorities`, `Read`, `ReadBack` for a piece that did not pass, `Flush`, `Release`, `Truncate` or `Delete`. Jobs of one torrent run in the order they were sent. It answers whether to start one more task for it, and `Jobs.allow(tasks)`, which sets how many may work at once, answers how many to start. Such a task calls `Jobs.serve(stores, reports, session)` and ends when no job is left, where `stores` finds a torrent's store, `reports` is a channel of `Report` and `session` is woken after each. A job for a torrent without a store reports `Gone`. In seed mode a `Read` can be for a piece that nobody checked (`Order.reads` says which piece it is). Prove that piece first, since the store refuses it.
- `Done.Loaded` says why resume data was not believed (`rejected`, for `Alert.FastresumeRejected`) and what ended a check early (`failure`). The pieces found before that failure count, as in libtorrent.
- The settings `ascii_names` and `follow_links` count for stores opened after they are set. Both are btorrent's own.
- `Load` comes before anything else a store does. It makes empty files and links, says whether resume data fits the files, and checks the pieces when it does not. Without it nobody has looked whether the files are still there. It also settles which pieces can be read: those in `resume.have` when they fit, those that pass the check when they don't, and none yet for a torrent added as a seed, which the report says with `unproven`. Such a torrent calls `prove(store, metainfo, piece)` before it gives a piece away for the first time. `Store.progress` tells how far a check is, and `Progress.stop` ends it.
- `Flush` comes before resume data is saved, `Release` closes the files for a pause, and `finish` writes out, closes and gives up the store.
- Needs `std.sys.Fs`, and `std.tasks.Tasks` for checks. A path cannot leave the save folder: links are refused unless `follow_links` is set, and absolute names unless `absolute` is.

## Where it differs from libtorrent

- **In seed mode, reading a piece that is wrong on disk gives `FailedHashCheck` and no bytes**, and the files are checked. libtorrent gives the program the wrong bytes.
- There is one way to the disk, with `pread` and `pwrite`. The settings and tests of the `mmap` and `posix` back-ends have one counterpart here.
- Links in the save folder are refused unless `follow_links` is set.
- `ascii_names` is ours. It writes names in plain ASCII and keeps two files apart whose names become the same.
- Bytes of a pad file that are not zero are refused.
- A full disk gives one `FileError` until the next try. libtorrent posts one for every block that fails. The next try leaves upload mode on if the caller turned it on; libtorrent turns it off.
- Moving with `MoveMode.Refuse` fails with `EEXIST` before anything moved.
- The `NumFenced…` counters count what waits for a job to leave the files, each under its own name. In libtorrent they are off by one kind of job.
- `CachedBlocks`, `DiskBlocksInUse` and `NumUnhashed` are one number here: blocks that are in memory and not in the files. libtorrent also counts those it keeps to read from.

## What is not known

- How fast it is on a real disk, on macOS and on Windows. [platforms](platforms.md) says which tests pass there, and the speeds here are from Linux.
- What a disk that fills up during a download does on real Windows. Those tests pass there, but on a simulated disk. Only full allocation of a file larger than the disk was tried on a real one.
