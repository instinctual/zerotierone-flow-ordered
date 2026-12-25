# ZeroTier One 1.16.2 — Instinctual Linux fork

This fork targets ordered delivery at the Linux TAP interface for
bidirectional UDP traffic. It is based on upstream ZeroTier One 1.16.2.
The current Debian candidate is `1.16.2+instinctual7+ubuntu<release>`.
Check the installed revision with `dpkg-query -W zerotier-one`.
`zerotier-one -v` reports only the upstream version, `1.16.2`. To distinguish
the qualified build from a preliminary build with the same package version,
[verify the executable checksum](HANDOFF.md#verify-the-installed-build).

Both Ubuntu packages passed isolated upgrade tests. One four-vCPU
Ubuntu 26.04 video relay is running +7 with +6 available for rollback.
See the [relay trials](LATENCY-TRIALS.md) for measured throughput, CPU use
and the difference between frame delivery and network round-trip time.

## What's different in this fork

With multicore enabled, each active TAP queue has its own reader. Replies
enter Linux through a separate descriptor so they do not steer all flows
back to queue zero. This addresses ordering at the TAP boundary, not packet
reordering elsewhere on a network.

Revision 6 steers incoming unbonded TCP and UDP flows across post-decode
workers. It also adds UDP failure counters, reclaims closed sockets on idle
polls and retries failed managed-address changes. Revision 7 keeps a UDP
flow on the same worker when the IP payload contains trailing bytes beyond
the UDP length. It also checks that a UDP binding is still live before a
bond uses it and clears stale flow assignments when paths disappear.
Physical reception and decoding remain on the service thread.

The daemon requests 4 MiB receive and 2 MiB send buffers on physical UDP
sockets. Each Linux startup raises only lower host-wide `net.core.rmem_max`
and `net.core.wmem_max` values. It leaves higher ceilings and both defaults
alone. The startup log reports minimum grants across sockets and warns if
Linux caps them. These settings do not depend on multicore mode.

For a four-vCPU relay, start with two readers and CPU pinning off. Linux
can then move a busy reader to another vCPU without moving its flows to
another TAP queue. Merge these keys into the existing `local.conf` settings.
Restarting the service interrupts traffic over the TAP, including any
management connection using it.

```json
{
  "settings": {
    "multicoreEnabled": true,
    "concurrency": 2,
    "cpuPinningEnabled": false
  }
}
```

See [Linux configuration and diagnostics](INSTINCTUAL-MULTIQUEUE.md)
for queue selection, buffer accounting and how to check grants.
The [build handoff](HANDOFF.md) records Ubuntu 24.04.4 and 26.04 amd64
candidate checksums, test results and remaining validation. The DEBs are
local build artifacts, not part of this repository. The download links
below refer to upstream ZeroTier, not these patched builds.

## Quick Links

* [ZeroTier Documentation](https://docs.zerotier.com) - **Start here for downloads, installation, and usage**
* [How to build](build.md) - **Build instructions and platform requirements**
* [Corporate Site](https://www.zerotier.com/)
* [Downloads](https://www.zerotier.com/download/)
* [Service API Reference](service/README.md)
* [Network Controller](nonfree/controller/README.md)
* [Commercial Support](https://www.zerotier.com/contact)
* [License Information](#license)

## About

ZeroTier is a smart programmable Ethernet switch for planet Earth. It allows all networked devices, VMs, containers, and applications to communicate as if they all reside in the same physical data center or cloud region.

This is accomplished by combining a cryptographically addressed and secure peer-to-peer network (termed VL1) with an Ethernet emulation layer somewhat similar to VXLAN (termed VL2). Our VL2 Ethernet virtualization layer includes advanced enterprise SDN features like fine grained access control rules for network micro-segmentation and security monitoring.

All ZeroTier traffic is encrypted end-to-end using secret keys that only you control. Most traffic flows peer-to-peer, though we offer free (but slow) relaying for users who cannot establish peer-to-peer connections.

Apps for Android and iOS are available for free in the Google Play and Apple app stores.

For repository layout, build instructions, platform requirements, and information about running ZeroTier, see [build.md](build.md).

## License

See [LICENSE-MPL.txt](LICENSE-MPL.txt) for all code in node/, osdep/. service/, and everywhere else except ext/ and nonfree/.

See [nonfree/LICENSE.md](nonfree/LICENSE.md) for all non-free ("source available") portions of this repository.

Code in ext/ is external code included for build convenience or backward compatibility and retains its original license.
