# Linux relay trials — 2026-12-25 UTC

**One trial relay runs +7, with +6 available for rollback.** The reason for
the upgrade was reliability, not a demonstrated latency gain. For this
four-vCPU workload, start with two TAP readers and CPU pinning off.
The video transport uses QUIC and RaptorQ, not SRT. Lab runs used synthetic
frames. Live observations below are aggregate counters, not captured media.

## Supervised +6 to +7 trial

The same Ubuntu 26.04 relay ran the qualified packages with four vCPUs,
two readers and pinning off. The +7 service started 1.02 s after the stop
request. Outbound TAP traffic was visible by the next one-second sample
and above 200 Mb/s about three seconds after the stop request. Both
application services stayed up. Recovery time varies; do not assume the
video played without interruption.

Five-minute intervals at the high bitrate, excluding the upgrade itself:

| Build and conditions | TAP TX | ZeroTier, % of one vCPU | ZeroTier, % of four vCPUs | Whole VM busy | TAP TX drops |
| --- | ---: | ---: | ---: | ---: | ---: |
| +6 during other Builder activity | 216.30 Mb/s | 22.36% | 5.59% | 6.19% | 359 |
| +6 quiet repeat | 216.41 Mb/s | 20.97% | 5.24% | 5.76% | 0 |
| +7 quiet | 214.93 Mb/s | 21.06% | 5.27% | 6.01% | 0 |

All 359 drops in the first window occurred in one second during a spike in
VM steal time, when the hypervisor was not scheduling the guest. Builds
and disposable guest startup overlapped that run. The cause is unconfirmed.
The quiet runs used the same configuration with those jobs stopped. Neither
had TAP drops or UDP buffer errors; +7 transmitted 5,952,896 TAP packets
with no service restarts. The offered bitrate varied slightly. The data do
not show that +7 fixed the earlier burst.

Each build returned all 720 ICMP probes in the quiet comparison. Median
management-path RTT was 3.03 ms on +6 and 3.02 ms on +7; p95 was 3.37 and
3.38 ms. These short samples do not establish a latency advantage.

## Earlier +5 to +6 trial

The Ubuntu 26.04 amd64 upgrade preserved the node identity and configuration.
The service restarted in 1.34 s. Bulk traffic returned about 19 s after the
stop request and exceeded 200 Mb/s by about 21 s. Playback was confirmed
afterward. This does not establish uninterrupted or automatic recovery.

At comparable load the one-minute outbound TAP averages were 216.38 Mb/s
on +5 and 216.67 Mb/s on +6. Neither window showed interface drops or UDP
buffer errors. Of 720 management-path ICMP probes per build, none were lost;
median RTT changed from 3.02 to 3.07 ms and p95 from 3.42 to 3.44 ms.
Probes excluded the restart and did not traverse the full video path.

Two five-minute samples of the same looping workload on +6:

| Outbound TAP rate | ZeroTier, % of one vCPU | ZeroTier, % of four vCPUs | Whole VM busy |
| ---: | ---: | ---: | ---: |
| 216.40 Mb/s | 21.92% | 5.48% | Not measured separately |
| 106.81 Mb/s | 11.54% | 2.88% | 3.39% |

These are interval means, not peak CPU or capacity limits. TAP bytes include
repair traffic and headers. The lower-rate sample used about 47% less
ZeroTier CPU at about 51% less throughput. Whole-VM usage includes ZeroTier.
No live client frame timings or post-recovery loss measurements were taken.

## Lab variants (+5 and +6)

| Label | Difference under test |
| --- | --- |
| +5 | Qualified baseline, two readers and two delivery workers; unbonded frames use one delivery queue. |
| +6 | Local flow steering and the reliability changes described in the [handoff](HANDOFF.md). |
| A | +6 with the two +5 multiplexer files restored in a separate source export. |
| B | +6 with record metadata together before the packet buffer. |
| C | +6 with post-decode workers disabled at service startup. Inbound injection runs synchronously; outbound multiqueue stays enabled. |

A/B/C are private experiments, not upgrade packages. Their Debian suffixes
sort **below** the Ubuntu-tagged +6. Both Ubuntu builds of each passed
self-tests and isolated package lifecycle and TAP checks. None was installed
on a working relay. C saves the queue handoff but makes the wire receive
loop responsible for TAP injection time.

## Synthetic QUIC and RaptorQ frame tests (+5 and +6)

An isolated copy used a release-mode Rust transport with locked dependencies
and QUIC telemetry. The unmodified loopback test passed three consecutive
900-frame matrices. The worst 180-frame phase p95 was 12.497 ms. This
reference includes a loss proxy and is not relay timing.

Only a private test copy changed: two test files adjusted endpoint
addresses, added the direct case and exported frame timings. No production
transport, QUIC, FEC, pacing, certificate checks or release thresholds
changed. The application and relay repositories were untouched.

The routed fixture ran the sending and receiving transport endpoints in
one network namespace with a shared monotonic clock. It used a separate
four-vCPU-equivalent relay namespace, kernel DNAT/SNAT, an ordinary virtual
Ethernet link to the Host, and one real ZeroTier link to the Client. The
peer stayed on +5. The Ubuntu 26.04 userspace ran on the Builder's
Linux 6.12 kernel, not production hardware. Both forwarding directions
and TAP byte counts were checked. No live stream was captured.

Each run scheduled 900 synthetic frames at 60 Hz, 312,500 bytes per
frame (150 Mb/s before repairs). The QUIC UDP limit was 1,344 bytes.
Scheduled delivery starts at the intended send time and ends at complete
frame reception. Every frame had to match its payload and presentation
timestamp in order. Capture, encode, input, decode, rendering, display
and perceptual response were outside the test. The added delay between
two frame completions can exceed a frame interval even when both frames
arrive within one interval of their respective schedules.

### Initial screen

Three passes in different orders, no proxy, no injected loss. The relay
was limited to four CPUs. The test peer and endpoints shared one potential
CPU in this first screen. Each row pools 2,700 frame timings, in ms.

| Relay | Median | p95 | p99 | p99.9 | Max |
| --- | ---: | ---: | ---: | ---: | ---: |
| +5, 3 pinned | 4.095 | 5.682 | 7.446 | 9.311 | 9.896 |
| +5, 2 unpinned | 4.107 | 5.845 | 8.156 | 13.521 | 16.346 |
| +6 | 4.089 | 5.379 | 6.683 | 9.380 | 10.103 |
| A | 4.062 | 5.603 | 7.297 | 9.646 | 15.725 |
| B | 4.070 | 5.749 | 7.822 | 10.478 | 13.036 |
| C | 4.164 | 5.659 | 7.406 | 10.721 | 12.242 |

All 16,200 frames passed. The median differences are small relative to
16.67 ms at 60 Hz. Each direct run moved about 211 Mb/s through the TAP
including repair and packet overhead. The sign of the +5 vs +6 median
difference changed between passes. Do not interpret p99.9 from 2,700
frames as a stable estimate: it depends on just the three slowest frames.

### Confirmation with isolated CPUs

The relay used CPUs 0–3, the +5 peer 4–6, and the transport endpoints
7–11. Three passes changed variant order. Each entry below pools 2,700
scheduled-to-complete frames across those passes, without a loss proxy.
Times are milliseconds; jitter is the absolute delay change between
consecutive frames in a run. The last column counts frames taking longer
than one nominal interval, not skipped presentations.

| Relay | Median | p95 | p99 | p99.9 | Max | Jitter p99 | >16.67 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| +5, 3 pinned | 4.203 | 6.109 | 7.959 | 31.767 | 42.439 | 3.721 | 5 |
| +5, 2 unpinned | 4.097 | 5.874 | 7.576 | 8.646 | 11.010 | 3.259 | 0 |
| +6 | 4.075 | 5.551 | 7.397 | 10.133 | 13.532 | 3.214 | 0 |
| C | 3.936 | 5.162 | 7.495 | 10.859 | 15.876 | 3.159 | 0 |

The loss test ran separately. Each 900-frame run stepped through 0%,
0.5%, 1%, 3% and 5% deterministic downstream packet omissions, 180
frames each. Its proxy batches up to 32 packets and can wait 2 ms for a
partial batch. Do not compare these times directly with the table above.

| Relay | Median | p99 | Worst phase p95 | Max gap | Missing source symbols | Unrecovered |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| +5, 3 pinned | 7.387 | 12.153 | 14.214 | 34.205 | 12571 | 0 |
| +5, 2 unpinned | 6.914 | 12.509 | 13.835 | 31.938 | 12575 | 0 |
| +6 | 7.058 | 10.149 | 14.298 | 38.090 | 12567 | 0 |
| C | 7.462 | 13.957 | 14.150 | 26.560 | 12577 | 0 |

All 21,600 confirmation frames arrived intact and in order, with no
proxy kernel drops, TAP drops or UDP buffer errors. The worst phase p95
was 14.298 ms (limit 50 ms). All phases passed the original minimum
142.5 Mb/s send/receive and maximum 100 ms submission, delivery and
receive-gap checks. This is an adapted test, not formal product qualification.

A long transport outlier does not identify its cause. For example, the
42.439 ms three-reader result occurred in a phase that also saw up to
33.548 ms of sender submission delay. The aggregates cannot prove those
were the same frame. For live playback, compare after-FEC loss, received
and rendered FPS, frame time and client queue drops on the endpoints.
A relay-only counter cannot measure what appeared on the display.

Standard +6 was 0.022 ms faster at the median but 1.487 ms slower at
p99.9 than two-reader +5 in the direct confirmation runs. There is no
consistent latency win to justify an upgrade for this workload. This is
a short, shared-system sample. The isolated measurements do not establish
that the configuration change itself caused the observed differences.

The two stages cover 42 runs, 210 phases and 37,800 synthetic frames,
excluding the loopback reference. Percentiles use nearest rank. CPU masks
constrain placement but do not reserve CPUs exclusively.

## Supplemental UDP and SRT tests

These earlier tests use different traffic generators. SRT's playout
behavior is not a release criterion for the QUIC transport.

A private, disconnected rootless container used Ubuntu 26.04 amd64 packages
on the Builder kernel (Linux 6.12), not an Ubuntu guest kernel. A sender
entered over a virtual Ethernet pair. The test relay used nftables DNAT and
SNAT, one ZeroTier interface and one direct +5 peer. Only the relay changed.
The relay had access to four CPUs, separate from the sender, sink and peer.
These are application timings across the lab path, not live relay latency.

### Small-packet return path

Each 30-second trial targeted 19,600 UDP datagrams/s with 1,332-byte
payloads. The sink checked every payload and acknowledged every fourth
packet with a 40-byte UDP reply. The resulting TAP rates were approximately
215 Mb/s out and 3.2 Mb/s in. Two test orders: pinned +5, unpinned +5, C;
then C, unpinned +5, +6, pinned +5. Values below are individual run
percentiles in milliseconds, not percentiles pooled across runs.

| Relay | Median ACK RTT | p99 | p99.9 |
| --- | ---: | ---: | ---: |
| +5, 3 pinned readers | 0.171 / 0.173 | 2.138 / 2.471 | 3.502 / 4.015 |
| +5, 2 unpinned readers | 0.165 / 0.170 | 1.616 / 1.863 | 3.344 / 3.399 |
| +6 | 0.171 | 2.255 | 3.746 |
| C | 0.149 / 0.149 | 0.412 / 0.426 | 2.816 / 2.916 |

All 4,112,486 data packets sent and 1,028,120 expected replies arrived,
without duplicates or sequence reversals. The pacer skipped 3,514 expired
slots instead of catching up. The two +5 configurations change both pinning
and reader count, so the result cannot be attributed to either alone.
An instrumented post-decode-only check measured about 12 µs median for
one-at-a-time queued callback entry versus under 0.1 µs inline. This
isolates callback dispatch, excluding TAP writes and subsequent work.

### Live-mode SRT

Use sender application enqueue to receiver application read on a shared
monotonic clock. The configured playout delay is included. An observed
interval greater than that setting is not by itself a late packet.
Jitter is the absolute change in delay between adjacent transmit sequence
numbers in the same stream. See [SRT's timing model](https://github.com/Haivision/srt/blob/master/docs/features/latency.md).

With 1,316-byte messages and 25 ms negotiated playout, the initial one-stream
runs exceeded 200 Mb/s of payload. Each of pinned +5, unpinned +5 and C
delivered all 480,000 messages. Their respective p50/p99.9 values were
25.192/28.063, 25.223/27.560 and 25.177/27.116 ms. These first runs used
ephemeral source ports. There were no additional delays over a 60 fps
frame interval relative to the stream median in these runs. That is a
timing comparison, not a decoder or perceptual test.

### Two-interface forwarding and stress

Two separate ad-hoc networks, both peers fixed at +5, an nftables relay
restricted to four guest CPUs, and generators on other CPUs in the same
NIC-free guest. The Ubuntu 24.04.4 and 26.04 kernels ran the five variants
in opposite orders. A disconnected container supplied a separate
lower-overhead control. All 4,232,109 UDP echoes actually sent and 480,000
SRT messages arrived in these screening runs. Scheduling delays were
substantial in the nested VMs; some high-rate RTT tails ran to tens of
milliseconds or more. Screening data is exploratory, not a capacity limit.
The initial worst-flow jitter summary was missing, so only directly logged
aggregate distributions were used from those trials.

The next stress runs applied 2 ms nominal delay with 150 µs variation
per virtual link, two links each way. No loss was configured. A varying
delay can itself reorder packets. Four streams shared 4,000 SRT messages/s.
The 25 ms setting used 80,000 messages per variant per OS; the 10 ms
setting used 60,000. Counts below are messages **not delivered to the
receiving application**, after any SRT recovery.

| Guest / playout | +5 | +6 | C |
| --- | ---: | ---: | ---: |
| 24.04.4 / 25 ms | 0 | 0 | 0 |
| 24.04.4 / 10 ms | 2 | 0 | 0 |
| 26.04 / 25 ms | 0 | 1 | 5 |
| 26.04 / 10 ms | 0 | 0 | 0 |

Eight of 840,000 messages were missing. No test established the cause of
those individual drops. The samples are too short and scheduling too
variable to rank builds by rare-event probability. Neither this stress
test nor interface counters show glass-to-glass video delay.
