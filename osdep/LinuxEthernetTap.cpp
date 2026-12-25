/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * (c) ZeroTier, Inc.
 * https://www.zerotier.com/
 */

#if defined(__GNUC__) && ! defined(__clang__)
#pragma GCC diagnostic ignored "-Wrestrict"
#endif

#include "../node/Constants.hpp"

#ifdef __LINUX__

#include "../node/Dictionary.hpp"
#include "../node/Mutex.hpp"
#include "../node/Utils.hpp"
#include "LinuxEthernetTap.hpp"
#include "LinuxNetLink.hpp"
#include "OSUtils.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <linux/if.h>
#include <linux/if_addr.h>
#include <linux/if_ether.h>
#include <linux/if_tun.h>
#include <net/if_arp.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <system_error>
#include <unistd.h>
#include <utility>

#ifndef IFNAMSIZ
#define IFNAMSIZ 16
#endif

#define ZT_TAP_BUF_SIZE (1024 * 16)

// ff:ff:ff:ff:ff:ff with no ADI
static const ZeroTier::MulticastGroup _blindWildcardMulticastGroup(ZeroTier::MAC(0xff), 0);

namespace ZeroTier {

namespace {

int openTap(struct ifreq& ifr)
{
	const int flags = O_RDWR | O_NONBLOCK | O_CLOEXEC;
	int fd = ::open("/dev/net/tun", flags);
	if (fd < 0)
		fd = ::open("/dev/tun", flags);
	if (fd < 0)
		throw std::system_error(errno, std::generic_category(), "open TUN/TAP");
	if (::ioctl(fd, TUNSETIFF, &ifr) < 0) {
		const int error = errno;
		::close(fd);
		throw std::system_error(error, std::generic_category(), "TUNSETIFF");
	}
	return fd;
}

// One short-lived control socket for the ioctls. Never reuse a flags result
// after writing the MAC or MTU: these fields overlap in the ifreq union.
struct TapControl {
	explicit TapControl(const std::string& name) : fd(::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0))
	{
		if (fd < 0)
			throw std::system_error(errno, std::generic_category(), "open TAP control socket");
		Utils::scopy(req.ifr_name, sizeof(req.ifr_name), name.c_str());
	}

	~TapControl()
	{
		::close(fd);
	}

	void apply(unsigned long cmd, const char* operation)
	{
		if (::ioctl(fd, cmd, &req) < 0)
			throw std::system_error(errno, std::generic_category(), operation);
	}

	const int fd;
	struct ifreq req = {};
};

}	// anonymous namespace

static const char _base32_chars[32] = { 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n', 'o', 'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z', '2', '3', '4', '5', '6', '7' };
static void _base32_5_to_8(const uint8_t* in, char* out)
{
	out[0] = _base32_chars[(in[0]) >> 3];
	out[1] = _base32_chars[(in[0] & 0x07) << 2 | (in[1] & 0xc0) >> 6];
	out[2] = _base32_chars[(in[1] & 0x3e) >> 1];
	out[3] = _base32_chars[(in[1] & 0x01) << 4 | (in[2] & 0xf0) >> 4];
	out[4] = _base32_chars[(in[2] & 0x0f) << 1 | (in[3] & 0x80) >> 7];
	out[5] = _base32_chars[(in[3] & 0x7c) >> 2];
	out[6] = _base32_chars[(in[3] & 0x03) << 3 | (in[4] & 0xe0) >> 5];
	out[7] = _base32_chars[(in[4] & 0x1f)];
}

LinuxEthernetTap::LinuxEthernetTap(
	const char* homePath,
	unsigned int concurrency,
	bool pinning,
	const MAC& mac,
	unsigned int mtu,
	unsigned int metric,
	uint64_t nwid,
	const char* friendlyName,
	void (*handler)(void*, void*, uint64_t, const MAC&, const MAC&, unsigned int, unsigned int, const void*, unsigned int),
	void* arg)
	: _handler(handler)
	, _arg(arg)
	, _nwid(nwid)
	, _mac(mac)
	, _homePath(homePath)
	, _mtu(mtu)
	, _shutdownFd(-1)
	, _enabled(false)
	, _run(true)
	, _lastIfAddrsUpdate(0)
{
	static std::mutex s_tapCreateLock;
	char procpath[128], nwids[32];
	struct stat sbuf;

	// Create only one tap at a time globally.
	std::lock_guard<std::mutex> tapCreateLock(s_tapCreateLock);

	// Make sure Linux netlink is initialized.
	(void)LinuxNetLink::getInstance();

	OSUtils::ztsnprintf(nwids, sizeof(nwids), "%.16llx", static_cast<unsigned long long>(nwid));

	struct ifreq ifr;
	memset(&ifr, 0, sizeof(ifr));

	// Restore device names from legacy devicemap, but for new devices we use a base32-based
	// canonical device name.
	std::map<std::string, std::string> globalDeviceMap;
	FILE* devmapf = fopen((_homePath + ZT_PATH_SEPARATOR_S + "devicemap").c_str(), "r");
	if (devmapf) {
		char buf[256];
		while (fgets(buf, sizeof(buf), devmapf)) {
			char* x = (char*)0;
			char* y = (char*)0;
			char* saveptr = (char*)0;
			for (char* f = Utils::stok(buf, "\r\n=", &saveptr); (f); f = Utils::stok((char*)0, "\r\n=", &saveptr)) {
				if (! x)
					x = f;
				else if (! y)
					y = f;
				else
					break;
			}
			if ((x) && (y) && (x[0]) && (y[0]))
				globalDeviceMap[x] = y;
		}
		fclose(devmapf);
	}
	bool recalledDevice = false;
	std::map<std::string, std::string>::const_iterator gdmEntry = globalDeviceMap.find(nwids);
	if (gdmEntry != globalDeviceMap.end()) {
		Utils::scopy(ifr.ifr_name, sizeof(ifr.ifr_name), gdmEntry->second.c_str());
		OSUtils::ztsnprintf(procpath, sizeof(procpath), "/proc/sys/net/ipv4/conf/%s", ifr.ifr_name);
		recalledDevice = (stat(procpath, &sbuf) != 0);
	}

	if (! recalledDevice) {
#ifdef __SYNOLOGY__
		int devno = 50;
		do {
			OSUtils::ztsnprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "eth%d", devno++);
			OSUtils::ztsnprintf(procpath, sizeof(procpath), "/proc/sys/net/ipv4/conf/%s", ifr.ifr_name);
		} while (stat(procpath, &sbuf) == 0);	// try zt#++ until we find one that does not exist
#else
		uint64_t trial = 0;	  // incremented in the very unlikely event of a name collision with another network
		do {
			const uint64_t nwid40 = (nwid ^ (nwid >> 24)) + trial++;
			uint8_t tmp2[5];
			char tmp3[11];
			tmp2[0] = (uint8_t)((nwid40 >> 32) & 0xff);
			tmp2[1] = (uint8_t)((nwid40 >> 24) & 0xff);
			tmp2[2] = (uint8_t)((nwid40 >> 16) & 0xff);
			tmp2[3] = (uint8_t)((nwid40 >> 8) & 0xff);
			tmp2[4] = (uint8_t)(nwid40 & 0xff);
			tmp3[0] = 'z';
			tmp3[1] = 't';
			_base32_5_to_8(tmp2, tmp3 + 2);
			tmp3[10] = (char)0;
			memcpy(ifr.ifr_name, tmp3, 11);
			OSUtils::ztsnprintf(procpath, sizeof(procpath), "/proc/sys/net/ipv4/conf/%s", ifr.ifr_name);
		} while (stat(procpath, &sbuf) == 0);
#endif
	}

	if (! concurrency)
		throw std::invalid_argument("Linux TAP requires a reader");

	const bool multi = concurrency > 1;
	const short tapFlags = IFF_TAP | IFF_NO_PI | (multi ? IFF_MULTI_QUEUE : 0);
	// Reserve before opening anything: recording a new descriptor or a running
	// thread must not throw partway through ownership transfer.
	_tapFds.reserve(static_cast<size_t>(concurrency) + (multi ? 1 : 0));
	_rxThreads.reserve(concurrency);
	try {
		ifr.ifr_flags = tapFlags | IFF_TUN_EXCL;
		_tapFds.push_back(openTap(ifr));
		_dev = ifr.ifr_name;

		if (multi) {
			for (unsigned int i = 0; i < concurrency; ++i) {
				struct ifreq reader = {};
				Utils::scopy(reader.ifr_name, sizeof(reader.ifr_name), _dev.c_str());
				reader.ifr_flags = tapFlags;
				_tapFds.push_back(openTap(reader));
			}

			// tun_get_user learns a reverse flow's queue from writes to an
			// attached fd. Detach the original fd from receive scheduling:
			// non-NAPI writes still inject frames, without overriding Linux's
			// symmetric queue hash. Only the worker fds are active queues.
			struct ifreq writer = {};
			writer.ifr_flags = IFF_DETACH_QUEUE;
			if (::ioctl(_tapFds.front(), TUNSETQUEUE, &writer) < 0)
				throw std::system_error(errno, std::generic_category(), "detach TAP injector");
		}

		_shutdownFd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
		if (_shutdownFd < 0)
			throw std::system_error(errno, std::generic_category(), "create TAP shutdown event");

		TapControl control(_dev);
		// udev's add event can apply a persistent MAC *after* our first
		// SIOCSIFHWADDR. Wait for its per-link record before assigning the
		// overlay MAC. No udev dependency in containers or on other systems.
		if (::access("/run/udev/control", F_OK) == 0) {
			control.apply(SIOCGIFINDEX, "read TAP index");
			const std::string record = "/run/udev/data/n" + std::to_string(control.req.ifr_ifindex);
			for (unsigned int i = 0; i < 100 && ::access(record.c_str(), F_OK) != 0; ++i)
				usleep(10000);
		}
		control.req.ifr_hwaddr.sa_family = ARPHRD_ETHER;
		_mac.copyTo(control.req.ifr_hwaddr.sa_data, 6);
		control.apply(SIOCSIFHWADDR, "set TAP MAC");
		control.req.ifr_mtu = static_cast<int>(mtu);
		control.apply(SIOCSIFMTU, "set TAP MTU");
		control.apply(SIOCGIFFLAGS, "read TAP flags");
		control.req.ifr_flags |= IFF_UP | IFF_MULTICAST;
		control.apply(SIOCSIFFLAGS, "bring TAP up");
		// Some drivers reset link properties on IFF_UP. Preserve the old
		// post-up fixup without unconditionally changing a live MAC.
		control.apply(SIOCGIFHWADDR, "read TAP MAC");
		if (MAC(control.req.ifr_hwaddr.sa_data, 6) != _mac) {
			control.req.ifr_hwaddr.sa_family = ARPHRD_ETHER;
			_mac.copyTo(control.req.ifr_hwaddr.sa_data, 6);
			control.apply(SIOCSIFHWADDR, "restore TAP MAC");
		}
		control.apply(SIOCGIFMTU, "read TAP MTU");
		if (control.req.ifr_mtu != static_cast<int>(mtu)) {
			control.req.ifr_mtu = static_cast<int>(mtu);
			control.apply(SIOCSIFMTU, "restore TAP MTU");
		}

		for (unsigned int i = 0; i < concurrency; ++i)
			_rxThreads.emplace_back(&LinuxEthernetTap::_readLoop, this, _tapFds[i + (multi ? 1 : 0)], i, pinning);
		_enabled = true;
		if (multi)
			fprintf(stderr, "Configured %u Linux TAP queues for %s (separate injector)\n", concurrency, _dev.c_str());
	}
	catch (...) {
		_close();
		throw;
	}
}

void LinuxEthernetTap::_readLoop(int fd, unsigned int worker, bool pinning)
{
	if (pinning) {
		cpu_set_t mask;
		CPU_ZERO(&mask);
		if (worker < CPU_SETSIZE)
			CPU_SET(worker, &mask);
		const int error = worker < CPU_SETSIZE ? pthread_setaffinity_np(pthread_self(), sizeof(mask), &mask) : EINVAL;
		if (error)
			fprintf(stderr, "WARNING: cannot pin %s TAP worker %u: %s; continuing unpinned\n", _dev.c_str(), worker, strerror(error));
	}

	struct pollfd fds[] = { { _shutdownFd, POLLIN, 0 }, { fd, POLLIN, 0 } };
	alignas(uint16_t) uint8_t frame[ZT_TAP_BUF_SIZE];
	bool warned = false;
	while (_run) {
		if (::poll(fds, 2, -1) < 0) {
			if (errno == EINTR)
				continue;
			fprintf(stderr, "ERROR: %s TAP poll failed: %s\n", _dev.c_str(), strerror(errno));
			break;
		}
		if (fds[0].revents || ! _run)
			return;
		if (fds[1].revents & (POLLERR | POLLNVAL | POLLHUP)) {
			fprintf(stderr, "ERROR: %s TAP worker %u lost its queue (events %#x)\n", _dev.c_str(), worker, fds[1].revents);
			break;
		}

		// TAP returns one Ethernet frame per read. Check for shutdown on
		// every iteration, including when a producer never lets us drain.
		while (_run) {
			const ssize_t n = ::read(fd, frame, sizeof(frame));
			if (n < 0 && errno == EINTR)
				continue;
			if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
				break;
			if (n <= 0) {
				fprintf(stderr, "ERROR: %s TAP read failed: %s\n", _dev.c_str(), n ? strerror(errno) : "EOF");
				_stop();
				return;
			}
			if (! _enabled || n <= 14 || static_cast<unsigned int>(n - 14) > _mtu.load())
				continue;
			const MAC to(frame, 6), from(frame + 6, 6);
			const unsigned int etherType = (static_cast<unsigned int>(frame[12]) << 8) | frame[13];
			try {
				_handler(_arg, nullptr, _nwid, from, to, etherType, 0, frame + 14, static_cast<unsigned int>(n - 14));
			}
			catch (...) {
				// A rejected frame must not terminate the only reader for a queue.
				if (! warned) {
					fprintf(stderr, "WARNING: %s TAP worker %u dropped a frame after a handler exception\n", _dev.c_str(), worker);
					warned = true;
				}
			}
		}
	}
	_stop();
}

void LinuxEthernetTap::_stop()
{
	if (_run.exchange(false) && _shutdownFd >= 0) {
		// No reader consumes the event: it wakes all workers, including any
		// still starting when thread creation failed.
		const uint64_t wake = 1;
		while (::write(_shutdownFd, &wake, sizeof(wake)) < 0 && errno == EINTR) {
		}
	}
}

void LinuxEthernetTap::stopReaders()
{
	_stop();
	for (auto& worker : _rxThreads) {
		if (worker.joinable())
			worker.join();
	}
}

void LinuxEthernetTap::_close()
{
	stopReaders();
	for (int fd : _tapFds)
		::close(fd);
	if (_shutdownFd >= 0)
		::close(_shutdownFd);
}

LinuxEthernetTap::~LinuxEthernetTap()
{
	_close();
}

void LinuxEthernetTap::setEnabled(bool en)
{
	_enabled = en;
}

bool LinuxEthernetTap::enabled() const
{
	return _enabled && _run;
}

bool LinuxEthernetTap::addIps(std::vector<InetAddress> ips)
{
#ifdef __SYNOLOGY__
	std::string filepath = "/etc/sysconfig/network-scripts/ifcfg-" + _dev;
	std::string cfg_contents = "DEVICE=" + _dev + "\nBOOTPROTO=static";
	int ip4 = 0, ip6 = 0, ip4_tot = 0, ip6_tot = 0;

	for (int i = 0; i < (int)ips.size(); i++) {
		if (ips[i].isV4())
			ip4_tot++;
		else
			ip6_tot++;
	}
	// Assemble and write contents of ifcfg-dev file
	for (int i = 0; i < (int)ips.size(); i++) {
		if (ips[i].isV4()) {
			char iptmp[64], iptmp2[64];
			std::string numstr4 = ip4_tot > 1 ? std::to_string(ip4) : "";
			cfg_contents += "\nIPADDR" + numstr4 + "=" + ips[i].toIpString(iptmp) + "\nNETMASK" + numstr4 + "=" + ips[i].netmask().toIpString(iptmp2) + "\n";
			ip4++;
		}
		else {
			char iptmp[64], iptmp2[64];
			std::string numstr6 = ip6_tot > 1 ? std::to_string(ip6) : "";
			cfg_contents += "\nIPV6ADDR" + numstr6 + "=" + ips[i].toIpString(iptmp) + "\nNETMASK" + numstr6 + "=" + ips[i].netmask().toIpString(iptmp2) + "\n";
			ip6++;
		}
	}
	bool ok = OSUtils::writeFile(filepath.c_str(), cfg_contents.c_str(), cfg_contents.length());
	// Finally, add IPs
	for (const auto& ip : ips)
		if (! addIp(ip))
			ok = false;
	return ok;
#endif	 // __SYNOLOGY__
	return false;
}

bool LinuxEthernetTap::addIp(const InetAddress& ip)
{
	if (! ip.netmaskBitsValid() || ! _refreshIps())
		return false;
	if (_hasIp(ip))
		return true;

	// A prefix change requires removing the old address first. Removal can
	// refresh the cache, so don't hold iterators into it across the call.
	const auto allIps = _ifaddrs;
	for (const auto& old : allIps) {
		if (old.ipsEqual(ip) && ! removeIp(old))
			return false;
	}

	// Even a missing ACK can mean the change took effect, or another
	// writer got there first. Only accept an exact match on readback.
	_lastIfAddrsUpdate = 0;
	return LinuxNetLink::getInstance().addAddress(ip, _dev.c_str()) || (_refreshIps() && _hasIp(ip));
}

bool LinuxEthernetTap::removeIp(const InetAddress& ip)
{
	// A stale negative must not release ownership of a withdrawn address.
	if (! _hasIp(ip))
		_lastIfAddrsUpdate = 0;
	if (! ip.netmaskBitsValid() || ! _refreshIps())
		return false;
	if (! _hasIp(ip))
		return true;
	_lastIfAddrsUpdate = 0;
	return LinuxNetLink::getInstance().removeAddress(ip, _dev.c_str()) || (_refreshIps() && ! _hasIp(ip));
}

const std::vector<InetAddress>& LinuxEthernetTap::syncManagedIps(const std::vector<InetAddress>& configured)
{
	// addIp replaces a different prefix on the same IP. Pick the most
	// specific prefix once per configuration, independent of input order.
	_desiredIps.clear();
	for (const auto& ip : configured) {
		if (! ip.netmaskBitsValid())
			continue;
		auto same = std::find_if(_desiredIps.begin(), _desiredIps.end(), [&ip](const InetAddress& other) { return other.ipsEqual(ip); });
		if (same == _desiredIps.end())
			_desiredIps.push_back(ip);
		else if (ip.netmaskBits() > same->netmaskBits())
			*same = ip;
	}
	std::sort(_desiredIps.begin(), _desiredIps.end());
	syncManagedIps();
	return _desiredIps;
}

void LinuxEthernetTap::syncManagedIps()
{
	const auto& desired = _desiredIps;
	if (desired.empty() && _managedIps.empty())
		return;
	if (! _refreshIps()) {
		fprintf(stderr, "ERROR: unable to read IP addresses on %s: %s\n", _dev.c_str(), strerror(errno));
		return;
	}
	// Reuse the interface snapshot on periodic refreshes; no allocation
	// or writes if in sync.
	if (_managedIps == desired && std::includes(_ifaddrs.begin(), _ifaddrs.end(), desired.begin(), desired.end()))
		return;

	char buf[64];
	std::vector<InetAddress> managed;
	managed.reserve(desired.size());
	for (const auto& ip : _managedIps) {
		if (! std::binary_search(desired.begin(), desired.end(), ip) && ! removeIp(ip)) {
			fprintf(stderr, "ERROR: unable to remove IP address %s on %s\n", ip.toString(buf), _dev.c_str());
			managed.push_back(ip);   // Still ours to remove next time.
		}
	}
	// Removing an IPv4 primary can also remove secondary addresses. Check
	// the live set after removals, not just the previous configuration.
	const auto pending = managed.size();
	for (const auto& ip : desired) {
		// Don't retry a failed prefix removal again inside addIp().
		if (pending && std::any_of(managed.begin(), managed.begin() + pending, [&ip](const InetAddress& old) { return old.ipsEqual(ip); }))
			continue;
		if (addIp(ip))
			managed.push_back(ip);
		else {
			fprintf(stderr, "ERROR: unable to add IP address %s on %s\n", ip.toString(buf), _dev.c_str());
			// The kernel may have applied even the first add before both
			// ACK and readback failed. Retain it for verified withdrawal.
			if (! _lastIfAddrsUpdate)
				managed.push_back(ip);
		}
	}
	_managedIps.swap(managed);
}

std::vector<InetAddress> LinuxEthernetTap::ips() const
{
	return _refreshIps() ? _ifaddrs : std::vector<InetAddress>();
}

bool LinuxEthernetTap::_hasIp(const InetAddress& ip) const
{
	return std::binary_search(_ifaddrs.begin(), _ifaddrs.end(), ip);
}

bool LinuxEthernetTap::_refreshIps() const
{
	const uint64_t now = OSUtils::now();
	if (_lastIfAddrsUpdate && (now - _lastIfAddrsUpdate) <= GETIFADDRS_CACHE_TIME)
		return true;

	struct ifaddrs* ifa = (struct ifaddrs*)0;
	if (getifaddrs(&ifa)) {
		_lastIfAddrsUpdate = 0;
		return false;
	}

	std::vector<InetAddress> r;

	struct ifaddrs* p = ifa;
	while (p) {
		if ((! strcmp(p->ifa_name, _dev.c_str())) && (p->ifa_addr) && (p->ifa_netmask) && (p->ifa_addr->sa_family == p->ifa_netmask->sa_family)) {
			switch (p->ifa_addr->sa_family) {
				case AF_INET: {
					struct sockaddr_in* sin = (struct sockaddr_in*)p->ifa_addr;
					struct sockaddr_in* nm = (struct sockaddr_in*)p->ifa_netmask;
					r.push_back(InetAddress(&(sin->sin_addr.s_addr), 4, Utils::countBits((uint32_t)nm->sin_addr.s_addr)));
				} break;
				case AF_INET6: {
					struct sockaddr_in6* sin = (struct sockaddr_in6*)p->ifa_addr;
					struct sockaddr_in6* nm = (struct sockaddr_in6*)p->ifa_netmask;
					uint32_t b[4];
					memcpy(b, nm->sin6_addr.s6_addr, sizeof(b));
					r.push_back(InetAddress(sin->sin6_addr.s6_addr, 16, Utils::countBits(b[0]) + Utils::countBits(b[1]) + Utils::countBits(b[2]) + Utils::countBits(b[3])));
				} break;
			}
		}
		p = p->ifa_next;
	}

	if (ifa)
		freeifaddrs(ifa);

	std::sort(r.begin(), r.end());
	r.erase(std::unique(r.begin(), r.end()), r.end());

	_ifaddrs.swap(r);
	_lastIfAddrsUpdate = now;
	return true;
}

void LinuxEthernetTap::put(const MAC& from, const MAC& to, unsigned int etherType, const void* data, unsigned int len)
{
	char putBuf[ZT_MAX_MTU + 64];
	if (enabled() && len <= _mtu.load() && len <= ZT_MAX_MTU) {
		to.copyTo(putBuf, 6);
		from.copyTo(putBuf + 6, 6);
		putBuf[12] = static_cast<char>(etherType >> 8);
		putBuf[13] = static_cast<char>(etherType);
		memcpy(putBuf + 14, data, len);
		len += 14;
		ssize_t written;
		do {
			written = ::write(_tapFds.front(), putBuf, len);
		} while (written < 0 && errno == EINTR && _run);
		if (written != static_cast<ssize_t>(len) && _run) {
			const int error = written < 0 ? errno : EIO;
			if (! _writeWarning.exchange(true))
				fprintf(stderr, "WARNING: %s TAP injection failed: %s\n", _dev.c_str(), strerror(error));
			if (error == EBADFD || error == ENODEV || error == EBADF)
				_stop();
		}
	}
}

std::string LinuxEthernetTap::deviceName() const
{
	return _dev;
}

void LinuxEthernetTap::setFriendlyName(const char* friendlyName)
{
}

void LinuxEthernetTap::scanMulticastGroups(std::vector<MulticastGroup>& added, std::vector<MulticastGroup>& removed)
{
	char *ptr, *ptr2;
	unsigned char mac[6];
	std::vector<MulticastGroup> newGroups;

	int fd = ::open("/proc/net/dev_mcast", O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		char buf[131072];
		int n = (int)::read(fd, buf, sizeof(buf));
		if ((n > 0) && (n < (int)sizeof(buf))) {
			buf[n] = (char)0;
			for (char* l = strtok_r(buf, "\r\n", &ptr); (l); l = strtok_r((char*)0, "\r\n", &ptr)) {
				int fno = 0;
				char* devname = (char*)0;
				char* mcastmac = (char*)0;
				for (char* f = strtok_r(l, " \t", &ptr2); (f); f = strtok_r((char*)0, " \t", &ptr2)) {
					if (fno == 1)
						devname = f;
					else if (fno == 4)
						mcastmac = f;
					++fno;
				}
				if ((devname) && (! strcmp(devname, _dev.c_str())) && (mcastmac) && (Utils::unhex(mcastmac, mac, 6) == 6))
					newGroups.push_back(MulticastGroup(MAC(mac, 6), 0));
			}
		}
		::close(fd);
	}

	std::vector<InetAddress> allIps(ips());
	for (std::vector<InetAddress>::iterator ip(allIps.begin()); ip != allIps.end(); ++ip)
		newGroups.push_back(MulticastGroup::deriveMulticastGroupForAddressResolution(*ip));

	std::sort(newGroups.begin(), newGroups.end());
	newGroups.erase(std::unique(newGroups.begin(), newGroups.end()), newGroups.end());

	for (std::vector<MulticastGroup>::iterator m(newGroups.begin()); m != newGroups.end(); ++m) {
		if (! std::binary_search(_multicastGroups.begin(), _multicastGroups.end(), *m))
			added.push_back(*m);
	}
	for (std::vector<MulticastGroup>::iterator m(_multicastGroups.begin()); m != _multicastGroups.end(); ++m) {
		if (! std::binary_search(newGroups.begin(), newGroups.end(), *m))
			removed.push_back(*m);
	}

	_multicastGroups.swap(newGroups);
}

void LinuxEthernetTap::setMtu(unsigned int mtu)
{
	std::lock_guard<std::mutex> lock(_mtuLock);
	if (_mtu.load() == mtu)
		return;
	TapControl control(_dev);
	control.req.ifr_mtu = static_cast<int>(mtu);
	control.apply(SIOCSIFMTU, "update TAP MTU");
	_mtu = mtu;
}

}	// namespace ZeroTier

#endif	 // __LINUX__
