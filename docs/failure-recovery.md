# Failure and recovery

## What is stored

State is a function of configuration and commands, so the journal stores commands. Events are never
stored; replay regenerates them, with the same sequence numbers.

```
journal-<first seq>.tjl     36-byte header, then 64-byte records
snapshot-<seq>.tsnap        canonical engine state after command <seq>, with its state hash
```

Records are fixed size and carry a magic number, a version, a sequence number and CRC-32C. Fixed size
means that a damaged record does not hide where the next one starts, which recovery relies on. The
header holds a hash of the engine configuration; a journal cannot be replayed under different tick
sizes or limits by accident.

A snapshot lists orders in priority order with no slots, pointers or ladder geometry, so either engine
can load it. It is written to a temporary file, synced, renamed, and the directory synced.

## Durability levels

Three watermarks: `appended >= written >= durable`.

| Policy | `commit()` returns after | Survives process crash | Survives power loss |
|--------|--------------------------|:---:|:---:|
| `Buffered` | nothing; data is in user memory | no | no |
| `OsCache` | `write(2)` | yes | no |
| `Fsync` | `fsync(2)` | yes | Linux: yes. macOS: no, the drive cache is not flushed |
| `FullSync` | `F_FULLFSYNC` / `fdatasync` | yes | yes, if the drive honours the flush |

The server publishes a command's events only after `commit()`. So:

- under `Buffered`, an acknowledgement is a **buffered acknowledgement**. It means "matched in
  memory" and nothing more;
- under `OsCache` it survives the process, not the machine;
- under `Fsync` on Linux and `FullSync` on both, it is a **durable acknowledgement**.

On macOS `fsync` costs about 20 us and `F_FULLFSYNC` milliseconds. The gap is the drive cache, and it
is the reason the two are separate options.

If `fsync` fails, the journal refuses all further work. Retrying is not safe: after a failed sync the
kernel may discard the dirty pages and report success the next time.

## Recovery

1. Load the newest snapshot whose checksum, configuration, command count and state hash all check out.
   A bad one is skipped and the next older one is tried.
2. Replay journal segments from there. Records at or before the snapshot are verified and skipped.
   Every sequence number must follow the previous one, across segment boundaries too. The
   sequence in the segment filename must match its header and still identifies where the segment
   starts if a crash leaves only a partial header.
3. Classify what is at the end.

| Finding | Meaning | Action |
|---------|---------|--------|
| unreadable bytes at the end, nothing valid after | torn final write | truncate, continue |
| unreadable record with a valid record after it | not something a crash produces | refuse |
| damaged tail, but a later segment exists | segments are synced before rotation | refuse |
| gap in sequence numbers, missing segment | lost file | refuse |
| journal ends before the snapshot | lost journal data | refuse |
| header unreadable or other configuration | wrong files | refuse |

"Refuse" means the server does not start. Guessing would mean dropping acknowledged commands without
telling anyone.

Two consequences to be aware of:

- A flipped bit in the *last* record looks exactly like a torn write, so that record is dropped. No
  checksum scheme can tell these apart without knowing from elsewhere how long the journal should be.
- Under `OsCache`, a power cut can persist pages out of order and leave a hole with valid records
  after it. Recovery reports that as corruption, correctly: data is missing that the policy never
  promised to keep.

## Rotation and snapshots

Every N commands: sync the current segment, start a new one, write the snapshot. Syncing first means a
snapshot never covers commands that are not on disk. Old segments and snapshots are kept; deleting
them is left to the operator.

The snapshot is written on the engine thread, so it stalls matching for its duration (see
[limitations.md](limitations.md)).

## Tests

`tests/test_persistence.cpp`:

- truncate a journal at every byte offset: exactly the intact prefix comes back, and the journal can
  be continued from there;
- flip bits in every byte: refused, or one torn record dropped, never silently accepted;
- zero-filled tail, missing segment, truncated middle segment, corrupt and forged snapshots, different
  configuration;
- disk full (file size limit): the journal poisons itself and what is on disk recovers;
- 120 rounds of SIGKILL inside `write(2)` after a random number of bytes, on the same directory, with
  and without snapshots. After each: everything acknowledged is present, and the state hash equals
  that of an uninterrupted run at the same sequence number;
- SIGKILL of the whole server while a TCP client is trading.

Power loss itself is not tested; there is no way to do that from user space on this machine.
