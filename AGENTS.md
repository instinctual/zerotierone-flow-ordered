# Working on the Instinctual ZeroTier fork

The integration branch is `refs/heads/1.16.2` on `origin`. There is also
an upstream **tag** named `1.16.2`. Check `git ls-remote --symref origin HEAD`
before merging and use explicit branch refs when fetching or pushing.
`upstream` is ZeroTier's repository, not the push target.
Read [the handoff](HANDOFF.md) for the qualified source and packages,
[the Linux notes](INSTINCTUAL-MULTIQUEUE.md) for runtime behavior and
[the relay trials](LATENCY-TRIALS.md) before making performance claims.

## Preserve the networking behavior

- Keep one reader per active Linux TAP queue. The detached injector is not
  another reader. Test traffic in **both** directions: writing replies to
  queue zero can make all returning flows converge on one reader.
- Stop and join workers before releasing their queues, TAPs or network state.
  Do not hold the network map lock while joining workers that use it.
- Test post-decode delivery independently of TAP steering. Keep explicit
  path IDs unchanged. Test complete and fragmented IP datagrams together:
  later fragments do not contain the transport ports.
- Cover both IPv4 and IPv6 UDP lengths. Bytes after a complete datagram
  inside the IP payload must not change its worker. Ethernet padding
  cannot supply missing transport bytes.
- A path's socket token is not a reference to a live socket. Copy binding
  metadata under the Binder lock. Exercise bond withdrawal with a leaf
  peer, a surviving binding, existing flows and new flows.
- Keep UDP requests independent of TAP concurrency. Raise only low Linux
  ceilings before binding, leave defaults untouched, and check actual grants.
  A successful socket option call alone does not prove the grant.
- For Linux address changes, require a matching kernel ACK or verify the
  exact address and prefix on fresh readback. Exercise failed adds, retries,
  prefix changes and withdrawals, including the loss of a primary address.

## Build and verify

- Use the dedicated Linux Builder VM and separate rootless Ubuntu containers.
  Keep compiler output and caches on private local storage. Use a fresh
  source export per target; do not run `make clean` on the shared checkout.
- Use [the Ubuntu build script](ci/scripts/build-ubuntu-deb.sh). Always include
  the OS release in both the package version and filename, including 26.04.
  Keep each DEB and its qualification log under `dist/ubuntu-<release>/`.
  Preserve previous artifacts and bump the revision for changed binaries.
- Run the self-test and [TAP regression](ci/scripts/test-linux-tap.cpp).
  Run [package qualification](ci/scripts/qualify-ubuntu-guest.sh) **only**
  in a disposable, NIC-free VM (four vCPUs, exact `zt7-disposable` boot
  argument, matched +6 and +7 packages for the guest's Ubuntu release).
  It changes kernel settings, installs packages, restarts the service and
  reboots the guest. Never run it directly on the Builder or a relay.
- For a relay comparison, hold worker count and pinning constant, exclude
  the restart from steady-state windows and give CPU percentages a denominator.
  Avoid running builds or test guests during the measurement. If a drop
  burst overlaps other work, retain that result and repeat with the
  Builder idle.
  Measure complete frames and client presentation separately. ICMP, UDP
  echoes and SRT playout are not substitutes for QUIC frame timings.
- Delegate independent work when useful. For substantive changes, have a
  separate reviewer check correctness, lifecycle, resource use, compatibility,
  security and tests. Resolve findings, repeat review after substantial fixes,
  and verify the final integrated source. Report test gaps explicitly.

## Handoff and Git

Record the qualified source commit separately from the merge commit.
For each target, record both the DEB and packaged executable SHA-256 values,
test scope and remaining gaps in the handoff. Check the executable directly
from the final DEB; a version string alone cannot distinguish rebuilds.
Verify that the staged source matches what was tested.

This fork is public: keep host identifiers, private project references
and operational details in the ignored `HANDOFF.local.md`. Stage only
intended files: exclude generated debhelper state, regenerated vendor scripts,
DEBs, credentials and logs. A source merge does not authorize publishing
packages or deploying to another machine.
