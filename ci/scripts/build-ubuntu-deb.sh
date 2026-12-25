#!/bin/bash
# Run from a fresh source snapshot inside the target Ubuntu Builder container.
set -euo pipefail
release=${1:?target Ubuntu release (24.04.4 or 26.04)}
jobs=${2:-4}
source /etc/os-release
[[ "$ID" == ubuntu && "$release" =~ ^[0-9]+\.[0-9]+(\.[0-9]+)?$ ]]
[[ "$release" == "$VERSION_ID" || "$release" == "$VERSION_ID".* ]] || { echo "Wrong Ubuntu target: $VERSION_ID" >&2; exit 2; }
[[ "$jobs" =~ ^[1-9][0-9]*$ ]]
[[ ! -e .git && ! -e debian/zerotier-one && ! -e debian/.debhelper &&
   ! -e debian/debhelper-build-stamp && ! -e rustybits/target && ! -e zerotier-one &&
   -z "$(find . -name '*.o' -print -quit)" ]] || {
    echo "Use a clean, disposable source snapshot" >&2
    exit 2
}
version=$(dpkg-parsechangelog -SVersion)
[[ "$version" =~ ^[0-9.]+\+instinctual[0-9]+$ ]]
package="../zerotier-one_${version}+ubuntu${release}_$(dpkg --print-architecture).deb"
[[ ! -e "$package" ]] || { echo "Already built: $package" >&2; exit 2; }

# The isolated Builder uses a pinned external Rust toolchain, not Ubuntu's Cargo.
rustc --version
cargo --version
dpkg --compare-versions "$(rustc --version | cut -d' ' -f2)" ge 1.88
dpkg --compare-versions "$(cargo --version | cut -d' ' -f2)" ge 1.88
export CARGO_BUILD_JOBS="$jobs"
sed -i "1s/)/+ubuntu$release)/" debian/changelog
[[ "$(dpkg-parsechangelog -SVersion)" == "$version+ubuntu$release" ]]
dpkg-buildpackage -b -us -uc -nc --jobs-force="$jobs" -Ppkg.zerotier-one.external-rust
[[ "$(dpkg-deb -f "$package" Version)" == "$version+ubuntu$release" ]]
sha256sum "$package"

# Reuse the exact packaged objects; the zeroidc and smeeclient prerequisites
# otherwise force a second, differently flagged rebuild for these test links.
make -j"$jobs" -o zeroidc -o smeeclient ZT_OFFICIAL=1 ZT_NONFREE=1 selftest zerotier-tap-test
./zerotier-selftest
