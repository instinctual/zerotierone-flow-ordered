# Instinctual ZeroTier One — build handoff

The latest **Linux amd64 candidate** is `1.16.2+instinctual7`. The qualified
source commit is `d272faec3769e193e2e4b8ba0e0d9ee2074f57fc`. The matching
+6 baseline is `c8bca432771975443166ed885c00e36ae36e1312`. Use these commits
or the package checksums below, not a bare `1.16.2` ref: this fork's branch
and the upstream tag have the same name.

[PR #2](https://github.com/instinctual/zerotierone-flow-ordered/pull/2)
merged both revisions into `1.16.2` as `cd32169c2`. Only documentation
differs between the qualified +7 source and that merge. Use the source
commit above to reproduce the build inputs.

Start a four-vCPU relay with two workers and CPU pinning off. The
[relay trials](LATENCY-TRIALS.md) distinguish complete-frame delivery,
live TAP counters, and network RTT. None measures display latency.

## Builder requirement

Use the dedicated Linux Builder VM for package builds. Keep ZeroTier's
rootless Podman storage, temporary snapshots, builds and logs in a private
directory on the Builder's local filesystem. Do not install candidates on
the Builder or the authoring workstation. Use disposable guests for package
lifecycle and kernel-limit tests. Live trials require separate approval for
each target and an independent recovery path. Local operators can keep
connection details, private paths and cache locations in `HANDOFF.local.md`.

## Artifact naming requirement

Every future build must identify its target Ubuntu release in both the Debian
package version and filename, including builds for the current host OS.

Use this layout:

```text
dist/ubuntu-<release>/zerotier-one_<version>+ubuntu<release>_<arch>.deb
```

Examples:

```text
dist/ubuntu-24.04.4/zerotier-one_1.16.2+instinctual7+ubuntu24.04.4_amd64.deb
dist/ubuntu-26.04/zerotier-one_1.16.2+instinctual7+ubuntu26.04_amd64.deb
```

Do not publish a generically named `.deb` whose target userspace cannot be
identified from the filename. Debian artifacts are ignored by `.gitignore`, so
verify their presence directly rather than relying on `git status`.

## Current patched source

The fork is based on ZeroTier One 1.16.2. The upstream tag and the original
upstream branch tip `fe29cd888` have identical source trees. The patch history:

```text
0d079489b Preserve flow ordering with Linux TAP multiqueue
039f05bb2 Increase physical UDP receive buffer
15e920b2f Increase physical UDP send buffer
6970c50de Include +4 UDP ceiling handling and +5 Linux reliability fixes
c8bca4327 Distribute Linux delivery by flow; reconcile addresses and handle multipart netlink
d272faec3 Keep padded UDP on its flow worker and retire withdrawn UDP bond paths
```

Linux TAP multiqueue uses effective `concurrency`: one active TAP queue and
one reader per worker, plus a separate detached injection descriptor at
concurrency > 1. All cases use one shutdown eventfd.
With multicore disabled, the effective queue count is one. For a six-logical-CPU
shared host, start with concurrency 4 and `cpuPinningEnabled: false`.

Physical UDP requests remain 4 MiB receive and 2 MiB send. Linux raises low
ceilings before dropping privileges. Starting with +5 the daemon reports the
minimum grants across all physical bindings in its first nonempty refresh,
then warns on new failures or caps. See `INSTINCTUAL-MULTIQUEUE.md`.

Build from a **fresh source snapshot** per target: the Makefile does not track
all header dependencies. Do not copy the old binaries or generated Debian
staging tree. Export the intended revision with `git archive`, unpack it into
an empty directory, then run [the Ubuntu build script](ci/scripts/build-ubuntu-deb.sh)
in the matching container from the root of the export:

```sh
# Choose the one command matching this container.
bash ci/scripts/build-ubuntu-deb.sh 24.04.4 4
bash ci/scripts/build-ubuntu-deb.sh 26.04 4
```

The last argument is the number of build jobs, not the runtime concurrency.
The qualified builds used Rust/Cargo 1.97.1 with Clang 18 on Noble and
Clang 21 on Resolute. The script writes the DEB one directory above the export.
It checks the target release and external Rust toolchain, builds the test
binaries and runs the full self-test. The standard `debian/rules`
builds with `ZT_OFFICIAL=1 ZT_NONFREE=1`. The TAP test and package upgrade
tests need separate isolation; never run the guest script on the Builder itself.

## +7 candidates — 2026-12-25 UTC

```text
dist/ubuntu-24.04.4/zerotier-one_1.16.2+instinctual7+ubuntu24.04.4_amd64.deb
SHA-256: 034a9e388451924e99badb91e5396554a7b782c56847097352e86542e512fff2
dist/ubuntu-26.04/zerotier-one_1.16.2+instinctual7+ubuntu26.04_amd64.deb
SHA-256: 9e4a722e686576d6892133265f5f7bedb5acc481d51bc22e15688b547a8616b4
```

Both targets used a fresh export of Git tree
`5e61192f7b4f0b5b2bcc82af7c78a0295d6ebc8a` before release-specific
changelog edits. The Builder input tar had SHA-256
`d834bf92c325b0463b91a65403113c5a023213fec97bd5a5bc46a03c39b9a8b6`.
The archive digest identifies that file, not a promise of bit-identical
rebuilds. Use the package hashes above to exclude preliminary builds.

### Verify the installed build

The hashes above cover the complete DEBs. For an installed +7 daemon,
use the **executable** hashes below instead:

```sh
dpkg-query -W zerotier-one
sha256sum /usr/sbin/zerotier-one
```

| Ubuntu amd64 target | SHA-256 of `/usr/sbin/zerotier-one` inside the qualified DEB |
| --- | --- |
| 24.04.4 | `c3921d278352fe0e4c3071e1f4fa25c3be99d4cff76440e61bc68b691b450419` |
| 26.04 | `a9aa93e44fac9dc9bc5b9bc6ebe9eaa3798e30df14b42d23e4eaa46803c6d685` |

The file on disk can differ from the running process after an upgrade.
For an active service, check `systemctl show -p MainPID --value zerotier-one`.
If the PID is greater than 1, hash `/proc/<PID>/exe` with sufficient
permissions and confirm the PID stayed the same. Both executable hashes
should match the same row. A mismatch is a reason to investigate before
restarting a relay that carries its own management connection.

### Qualification and rollback

The full self-tests and package checks passed for both releases. A loopback
probe reproduced the +6 worker change when trailing IP payload followed
a valid UDP datagram. The corrected IPv4 and IPv6 fixtures cover worker
affinity, fragment transitions and shutdown with two blocked producers.
The bond regression uses actual loopback bindings and a synthetic leaf peer.
It checks pending and reclaimed socket records, existing and new flows,
XOR and balance-aware selection, and loss of the final binding.

For each target, boot a **NIC-free disposable Ubuntu guest** with four
vCPUs and the exact `zt7-disposable` kernel argument. Use the fixture layout
in [the +5 procedure](#5-qualification-procedure) with the matching +6
and +7 DEBs, the +7 TAP binary and guest script,
and `concurrency: 2` with pinning off in `multicore.conf`. Both Ubuntu
kernels (6.8.0-163 and 7.0.0-56) passed 101,376 ordered TAP round trips
each across 128 flows, using both readers in the two-reader rounds and
all four in the four-reader rounds. The guests
passed +6 → +7 upgrade, identity retention, failed TAP restoration, retries,
restart, reboot and the UDP limit checks. See each adjacent
`.deb.qualification.log`. No non-Linux build or live bonded-WAN test was run.

A separate offline rehearsal on Ubuntu 26.04 verified the supervised
upgrade and restoration of +6 on missing confirmation, failed service
startup and a transient package lock. That guard is **not part of the DEB**.
Keep the previous package and console access available when upgrading
over a ZeroTier management connection.

The Ubuntu 26.04 package has also been installed on **one** four-vCPU
trial relay. A fresh management connection and the local guard confirmed
the running payload, unchanged identity and configuration, two TAP queues,
two post-decode workers and full grants on all three UDP sockets. That
transaction is complete. The local +6 backup is for manual rollback;
there is no ongoing automatic rollback or fleet-wide deployment.

## +6 candidates — 2026-12-24

The archived +6 build input had SHA-256
`e269c3e9ececb099c55fa1c8d54cbd5f709c73bbf9bbb6df27fcfd1b8b20d376`.
The code, tests and packaging match `c8bca4327`; only documentation differed.

```text
dist/ubuntu-24.04.4/zerotier-one_1.16.2+instinctual6+ubuntu24.04.4_amd64.deb
SHA-256: 792271a583cc1af6a68ffe8d262eb2af0f075aafae29600cbccd31634f617ade
dist/ubuntu-26.04/zerotier-one_1.16.2+instinctual6+ubuntu26.04_amd64.deb
SHA-256: 3e02f94c49fe1f6839b6ef4b9f32d12f4ec87c1b8195bdbf59946de1f2425ba8
```

The isolated Builder jobs passed the full self-test, including two-worker
affinity, mixed IPv4/IPv6 fragment ordering, expected-reply bucket reuse,
closed socket cleanup on idle/error polls, failed UDP send accounting and
multipart netlink parsing. A separate fixture linked to the same objects
passed 20 concurrent transition trials and shutdown with two waiting
producers per target. Both packages passed manifest, service unit, version
and dynamic-library checks.

The +6 tests used the +5 procedure below with +5 and +6, four guest vCPUs,
two service workers and the `zt6-disposable` marker. To reproduce them, use
`ci/scripts/qualify-ubuntu-guest.sh` from `c8bca4327` in the guest. Both kernels
passed upgrade, restart, reboot, identity preservation, low/high/mixed
and read-only UDP maxima, and failed TAP restoration. Each passed 50,688
ordered TAP round trips across two- and four-reader tests, including
teardown during load. Tests also exercised address churn, ambiguous first
add, withdrawal after failure, prefix selection, IPv6 ACKs and route devices.

### Two-endpoint UDP comparison

Separate four-vCPU guests ran both daemons in isolated network namespaces
connected only by a veth pair, using a local moon and a synthetic ad-hoc
IPv4 network. Each run used one version on both ends with two unpinned
workers. Guest order was +5 then +6, repeated in a fresh VM with +6 first.
Each version sent 100 warm-up echoes, 15,000 single-stream echoes and
25,000 then 80,000 echoes across 64 even source ports. All used 1,316-byte
payloads. The last five seconds targeted 16,000 packets/s each way.

Each version completed 480,400 echoes with zero missing, duplicate or
reordered payloads, no TAP drops and no UDP buffer errors. Both reached
168.44 Mb/s of echoed payload per direction. Per-thread writes confirmed
one active delivery worker per endpoint in +5 versus two in +6.

| Guest | Version tested first | +5 p99 RTT at 16k pps | +6 p99 RTT at 16k pps |
| --- | --- | ---: | ---: |
| 24.04.4 | +5 | 0.738 ms | 0.779 ms |
| 24.04.4 | +6 | 0.661 ms | 1.642 ms |
| 26.04 | +5 | 0.525 ms | 0.606 ms |
| 26.04 | +6 | 1.926 ms | 1.428 ms |

Three of four comparisons had higher p99 latency on +6. There is no
demonstrated throughput gain at these offered loads. Keep the release
experimental until a longer, representative relay trial tests tail latency.

The adjacent qualification logs include per-thread write counts, CPU
ticks, p50/p99 round-trip times, TAP and UDP statistics. With no route to
public roots, the new counters also record unsent background traffic.
These counts are not lost application datagrams. Do not infer peak capacity,
production latency or SRT behavior from this test.

## +5 candidates — 2026-12-24

```text
dist/ubuntu-24.04.4/zerotier-one_1.16.2+instinctual5+ubuntu24.04.4_amd64.deb
SHA-256: 85ab9ade5f3d951c33811303a17f40303921c3b36e660179b7601244c6987f92
dist/ubuntu-26.04/zerotier-one_1.16.2+instinctual5+ubuntu26.04_amd64.deb
SHA-256: d07b31ec5328d9093754c573d053d558f4682c3e83afa573bb7d9c614950cfcd
```

The adjacent `.deb.qualification.log` files record the checks on the exact
packages. Both passed full self-tests and isolated upgrades from +4, retaining
identity. The +4 baseline ran single-core; +5 ran with four workers on six
vCPUs. Ubuntu kernels 6.8.0-163 and 7.0.0-56 each passed 25,344 ordered
round trips over 64 bidirectional UDP flows across all four TAP readers.
Reader teardown during continuous traffic took 11–21 ms in the final guest runs.
Earlier tests exposed a late MAC change; the revised initialization waits for
udev, and 18 additional stress rounds per kernel passed after that correction.

Verified failed second TAP creation, retry, failed restore, explicit leave,
low/high/mixed/read-only limits, minimum readback across four sockets,
clean stop with idle HTTP, startup syscall order and reboot. Additional
isolated Builder checks: clean SIGTERM at 1/2/4 workers, private TCP fallback
and reconnect after reset, high TAP descriptors >1032, and no descriptor
leak on forced partial attach failure. The external TAP backend was compile
checked only. No live WAN/SRT, hardware throughput or non-Linux tests.
No production install, host sysctl changes, live service restart or publishing.
The disposable QEMU disks were removed; logs and stopped build containers remain.

## +5 qualification procedure

Use the SHA-256 hashes above to distinguish qualified packages from
intermediate test builds with the same changelog version. The editable
checkout is not a clean build directory.

Use the +5 script from `6970c50de` only within a throwaway QEMU guest,
with no network adapter and the `zt5-disposable` kernel parameter. Start from
an uninstalled base with systemd, six virtual CPUs, /dev/net/tun, iproute2,
strace and the DEB dependencies. The per-guest `/test` directory contains
the matching +4 and +5 DEBs, zerotier-tap-test, readonly.conf with a
`[Service]` section setting `ProtectKernelTunables=yes`, and two configs:

```json
{"settings":{"bind":["127.0.0.1","::1"],"secondaryPort":19993,"portMappingEnabled":false}}
```

Use the above as `single.conf`; `multicore.conf` adds `multicoreEnabled:true`,
`concurrency:4`, and `cpuPinningEnabled:false` under settings. The temporary
guest boot sysctls set rmem_max/wmem_max to 212992/262144 and
rmem_default/wmem_default to 180224/184320. They are never shipped. Run the
test as a unit after multi-user.target on both boots; the test initiates a
reboot and then powers off the guest. `tools/` in the Builder scratch holds
the exact fixture files and invocation used for these tests.

## Previous +4 builds — 2026-12-24

```text
dist/ubuntu-24.04.4/zerotier-one_1.16.2+instinctual4+ubuntu24.04.4_amd64.deb
SHA-256: 204747e0e1a1f6515e1df099abd346a7ad99c9a325a09c7bac7ba59ac94280a4

dist/ubuntu-26.04/zerotier-one_1.16.2+instinctual4+ubuntu26.04_amd64.deb
SHA-256: fd2099e2517d89807664e8d05829e82892fc74481b8c59f639a8f5fd5a93ddfe
```

Both built on the Builder VM, in separate rootless containers imported from
checksum-verified Canonical Ubuntu Base images. Both used Rust 1.97.1. Noble
used Clang 18 and requires libc6 >= 2.39 and libssl3t64 >= 3.0.0. Resolute
used Clang 21 and requires libc6 >= 2.42 and libssl3t64 >= 3.3.0. Both require
libstdc++6 >= 13.1, libgcc-s1 >= 4.2, adduser and openssl. Application version
is still 1.16.2. Extracted package checks passed (MD5 manifest, binaries,
maintained service unit, dynamic linkage, multiqueue and buffer diagnostics).
Both full self-tests passed including 10,000 UDP packets and TCP transport.

Each DEB has an adjacent `.deb.qualification.log` with selected console
evidence. The tests ran in disposable, NIC-free QEMU guests with systemd,
Ubuntu kernels 6.8.0-163 and 7.0.0-56, and two UDP ports on both IPv4 and
IPv6 loopback. The package was installed only in the test guests.

- Installed each matching `+instinctual3` baseline with low ceilings
  (212992/262144); all four sockets reported 425984/524288.
- Upgraded in place via dpkg. The service restarted, preserved its identity
  and reported 8388608/4194304. Verified those grants on all four sockets
  with `ss`, and one grant log per daemon start.
- Restarted with low, high (16777216/8388608), and both mixed combinations.
  Only low maxima changed. Nonstandard defaults 180224/184320 stayed intact.
- A guest-only `ProtectKernelTunables=yes` drop-in confirmed no attempted
  writes at equal or higher limits. Under low read-only ceilings, including
  exactly half the requests, the daemon stayed active and warned about caps.
- Traced successful sysctl writes before `setuid` and the first UDP socket.
  The version command left the ceilings unchanged. Rebooted each guest with
  low boot-time ceilings and verified automatic recovery and identity retention.
- The harness spaces successive restarts to respect systemd rate limiting and
  disables the serial getty in the guests. No live traffic tests performed.

The rootless Podman containers were stopped and the disposable guest disks
removed. No package publishing or host service changes were performed.

## Previous Ubuntu 24.04.4 build

Upgrade baseline:

```text
dist/ubuntu-24.04.4/zerotier-one_1.16.2+instinctual3+ubuntu24.04.4_amd64.deb
SHA-256: efc6ecc3578e03c736e93e782c8ea8e8e3bd8d3cb628526ccaba21baef5f6f0c
```

It was built against an Ubuntu Base 24.04.4 (Noble) root filesystem using
Clang 18, glibc 2.39, and Ubuntu's Noble development libraries. A current Rust
toolchain was installed inside that environment because Noble's Cargo 1.75
cannot read this source tree's version-4 Cargo lockfile.

The package declares these relevant ABI dependencies:

```text
libc6 (>= 2.39)
libssl3t64 (>= 3.0.0)
libstdc++6 (>= 13.1)
```

Validation completed successfully:

- Package metadata and contents inspected with `dpkg-deb`.
- Binary reported ZeroTier 1.16.2 in a fresh Ubuntu 24.04.4 root filesystem.
- All dynamic libraries resolved inside that fresh Noble filesystem.
- `zerotier-cli` and `zerotier-idtool` started successfully.
- The ZeroTier self-test suite passed, including UDP/TCP, crypto, packet, and
  identity tests.
- The packaged binary contains the Linux multiqueue diagnostic strings.

The Noble build was isolated under `/tmp`; no host packages or services were
changed. The normal `debhelper` path could not be used inside the single-ID user
namespace because package ownership groups cannot be represented there, so the
binary was compiled with the normal project targets and the `.deb` was assembled
from the repository's existing Debian staging layout.

## Previous Ubuntu 26.04 build

Upgrade baseline:

```text
dist/ubuntu-26.04/zerotier-one_1.16.2+instinctual3+ubuntu26.04_amd64.deb
SHA-256: 6edb27bcef5596565350422639baccbc193827d29ecf894b9b6ed8b55f5a9b6d
```

It was built natively on Ubuntu 26.04 LTS (Resolute) using Clang 21, the host's
glibc 2.43 development environment, and Rust 1.97.1. The binary's highest
referenced ABI versions are `GLIBC_2.42`, `GLIBCXX_3.4.32`, and
`CXXABI_1.3.13`.

The package declares these calculated runtime dependencies:

```text
libc6 (>= 2.42)
libgcc-s1 (>= 4.2)
libssl3t64 (>= 3.3.0)
libstdc++6 (>= 13.1)
```

Validation completed successfully:

- Package metadata and contents were inspected with `dpkg-deb`.
- `zerotier-one` and `zerotier-cli` reported version 1.16.2; `zerotier-idtool`
  displayed its command help successfully.
- All dynamic libraries resolved on the Resolute host.
- The packaged binary contains the Linux multiqueue TAP diagnostic strings.
- The ZeroTier self-test suite passed, including 10,000 UDP loopback packets,
  TCP transport, crypto, packet, certificate, and identity tests.

The upstream Debian control file hard-codes incomplete runtime dependencies.
For this artifact, the isolated build snapshot used `${shlibs:Depends}` and
`${misc:Depends}` so the generated package records its actual Resolute ABI
requirements. No source file in the working tree was changed for that packaging
adjustment.

## Working-tree caution

The following pre-existing build-generated changes were deliberately left
untouched:

```text
ext/libpqxx-7.7.3/config/config.guess
ext/libpqxx-7.7.3/config/config.sub
debian/.debhelper/
debian/debhelper-build-stamp
```
