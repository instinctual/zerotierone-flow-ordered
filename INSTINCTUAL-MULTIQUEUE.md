# Instinctual Linux multiqueue patch

This branch is based on ZeroTier One 1.16.2 and changes only the Linux TAP
receive path used when `multicoreEnabled` is enabled.

## Problem

Upstream 1.16.2 starts multiple TAP reader threads on one `/dev/net/tun`
descriptor. Under sustained high-rate UDP/SRT traffic, different threads can
dequeue and process packets from the same flow out of order. Using one reader
avoids that reordering, but can fill the Linux TUN transmit ring and increment
the interface's `tx_dropped` counter.

## Change

When the configured concurrency is greater than one, the Linux TAP is created
with `IFF_MULTI_QUEUE`. ZeroTier opens one TAP descriptor per worker and each
worker reads only its own descriptor. Linux's symmetric flow hash assigns a
flow to a stable queue, preserving packet order within that flow while allowing
different flows to be processed in parallel.

Single-threaded operation is unchanged. The ZeroTier wire protocol, encryption,
routing, and inbound network packet multiplexer are unchanged.

The service logs the active queue count at startup, for example:

```text
Configured 2 Linux TAP queues for ztabcdefgh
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

No additional configuration key is introduced by this patch.

## Physical UDP socket buffers

The physical UDP sockets request a 4 MiB receive buffer and a 1 MiB send
buffer. The larger receive buffer provides headroom for short packet bursts
before ZeroTier's receive loop drains the socket. The send buffer remains at
the upstream 1 MiB request to avoid adding unnecessary transmit queueing.

Operating systems may cap or account for these requests differently. Linux,
for example, reports twice the requested value for `SO_RCVBUF` and `SO_SNDBUF`
to include kernel bookkeeping. The host's `net.core.rmem_max` must permit the
requested receive size.

## Package version

The Debian package is versioned `1.16.2+instinctual2` so it upgrades cleanly
from the official `1.16.2` package while retaining the upstream application
version.
