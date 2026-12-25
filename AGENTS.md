# Working on the Instinctual ZeroTier fork

The integration branch is `1.16.2` on `origin`. Check the remote default
before merging. `upstream` is ZeroTier's repository, not the push target.
Read [HANDOFF.md](HANDOFF.md) for the qualified revision and
[INSTINCTUAL-MULTIQUEUE.md](INSTINCTUAL-MULTIQUEUE.md) for runtime behavior.

## Preserve the networking behavior

- Keep one reader per active Linux TAP queue. The detached injector is not
  another reader. Test traffic in **both** directions: writing replies to
  queue zero can make all returning flows converge on one reader.
- Stop and join workers before releasing their queues, TAPs or network state.
  Do not hold the network map lock while joining workers that use it.
- Keep UDP requests independent of TAP concurrency. Raise only low Linux
  ceilings before binding, leave defaults untouched, and check actual grants.
  A successful socket option call alone does not prove the grant.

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
  in a disposable, NIC-free VM. It changes kernel settings, installs packages,
  restarts the service and reboots the guest. Never run it on the Builder.
- Delegate independent work when useful. For substantive changes, have a
  separate reviewer check correctness, lifecycle, resource use, compatibility,
  security and tests. Resolve findings, repeat review after substantial fixes,
  and verify the final integrated source. Report test gaps explicitly.

## Handoff and Git

Record source revision, package hashes and test scope in the handoff.
Keep machine-specific details in the ignored `HANDOFF.local.md`. Stage only
intended files: exclude generated debhelper state, regenerated vendor scripts,
DEBs, credentials and logs. Do not publish packages or deploy without a
separate request.
