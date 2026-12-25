# Instinctual Linux multiqueue patch

This branch is based on ZeroTier One 1.16.2. It changes the Linux TAP
receive path when `multicoreEnabled` is enabled and tunes physical UDP
socket buffers independently of TAP concurrency.

## Problem

Upstream 1.16.2 starts multiple TAP reader threads on one `/dev/net/tun`
descriptor. Under sustained high-rate UDP/SRT traffic, different threads can
dequeue and process packets from the same flow out of order. Using one reader
avoids that reordering, but can fill the Linux TUN transmit ring and increment
the interface's `tx_dropped` counter.

## Change

When effective concurrency exceeds one, the Linux TAP uses `IFF_MULTI_QUEUE`
with one active queue per reader. Linux normally learns reverse-flow queue
assignments from writes to those queues. In revisions 1–4 every write used
queue zero, which could move a flow mid-stream and concentrate traffic there.

Revision 5 uses an extra non-NAPI descriptor for injection, detached from
receive scheduling with `TUNSETQUEUE`. Linux still accepts frame writes but
does not learn a reverse queue from that descriptor. Readers use the kernel's
symmetric flow hash without a per-flow userspace cache. This protects ordering
at the TAP boundary for stable flows, not across the entire network path.
If the kernel cannot attach the extra queue or detach the injector, port
creation fails explicitly. Verify the TAP test below on other kernel versions.

Single-reader mode uses one shared read/write descriptor. Each interface
also uses one eventfd for shutdown. Both modes use nonblocking reads, poll,
synchronous setup, and joined workers. Post-decode workers are stopped before
network destruction. The wire protocol and encryption are unchanged.

The service logs the active queue count at startup, for example:

```text
Configured 2 Linux TAP queues for ztabcdefgh (separate injector)
```

## Configuration

Use the normal ZeroTier `local.conf` settings:

```json
{
  "settings": {
    "multicoreEnabled": true,
    "concurrency": 2,
    "cpuPinningEnabled": false
  }
}
```

No additional configuration key is introduced. With multicore disabled, the
effective count is one. With multicore enabled, a value below two or at least
the reported CPU count falls back to two on machines with at least four CPUs,
otherwise one. Restart after changing concurrency.

## Physical UDP socket buffers

The physical UDP sockets request a 4 MiB receive buffer and a 2 MiB send
buffer. The larger receive buffer provides headroom for short packet bursts
before ZeroTier's receive loop drains the socket. Doubling the upstream send
buffer similarly absorbs short bursts produced faster than the operating
system's transmit path can drain them, while limiting additional transmit
queue capacity for low-latency workloads.

Additional send capacity can hold more packets during sustained downstream
congestion. Low-latency deployments should monitor `UdpSndbufErrors` and socket
`Send-Q`; a persistent queue indicates that the underlying bottleneck should be
addressed instead of adding more buffering.

Starting with `+instinctual4`, the Linux daemon checks two host-wide limits
on each start, including after upgrades and reboots. Before dropping privileges
and opening sockets it raises only limits below these minimums:

| Linux limit | Minimum (bytes) | Expected socket readback (bytes) |
| --- | ---: | ---: |
| `net.core.rmem_max` | 4194304 | `SO_RCVBUF` 8388608 |
| `net.core.wmem_max` | 2097152 | `SO_SNDBUF` 4194304 |

Higher limits and both `*_default` values are left alone. The changes are
runtime-only: no sysctl file is installed and stopping the service does not
undo them. Order any other sysctl writers before ZeroTier; reading and raising
a limit is not atomic with respect to another administrator writing it.

Linux reports twice the requested size to include kernel bookkeeping.
ZeroTier logs requested values and minimum grants across the first nonempty
set of physical UDP bindings, excluding trial sockets. New cap or readback
failures on later refreshes generate warnings. If a limit is inaccessible or
read-only, startup continues. Concurrent starts coordinate via advisory locks.
Check the startup log and the sockets with:

```sh
journalctl -b -u zerotier-one | grep -E 'physical UDP buffers|/proc/sys/net/core/'
sudo ss -HuanmpO | grep zerotier-one
```

## Package version

The Debian candidate is `1.16.2+instinctual5+ubuntu<release>` and upgrades
`+instinctual4`. The application version remains `1.16.2`.

In a fresh snapshot on the Builder inside the matching Ubuntu userspace, run
`bash ci/scripts/build-ubuntu-deb.sh 24.04.4` or substitute `26.04`. Use the
external Rust toolchain and locked dependencies described in the build notes.
Run `./zerotier-tap-test --new-netns` with permission to create a fresh network
namespace, open /dev/net/tun and configure the link. The test uses 64 private
UDP flows, checks reader affinity across replies, stresses shutdown and checks
descriptor counts. It never joins a ZeroTier network.
