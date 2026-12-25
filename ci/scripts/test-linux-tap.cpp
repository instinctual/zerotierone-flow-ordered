/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// Standalone Linux integration test. Requires iproute2 and multiqueue /dev/net/tun.
// make -f make-linux.mk zerotier-tap-test
// sudo ./zerotier-tap-test --new-netns   (or no arguments in a NIC-free zt7-disposable VM)

#include <arpa/inet.h>
#include <dirent.h>
#include <net/if.h>
#include <netinet/ip.h>
#include <netinet/udp.h>
#include <poll.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../osdep/LinuxEthernetTap.hpp"
#include "../../osdep/LinuxNetLink.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace std::chrono_literals;
using ZeroTier::LinuxEthernetTap;
using ZeroTier::MAC;

// Use many more tuples than readers: the kernel chooses queues by hash.
constexpr unsigned int flows = 128;
constexpr int mtu = 2800;   // Deliberately different from the TAP default.
constexpr unsigned int localPort = 21000, peerPort = 22000;
const MAC localMac(0x020000000001ULL), peerMac(0x020000000002ULL);
const in_addr_t localIp = inet_addr("192.0.2.1"), peerIp = inet_addr("192.0.2.2");

// Fail fast even in a callback or with a wedged destructor. The TAP is nonpersistent.
[[noreturn]] void fail(const char* reason)
{
	std::fprintf(stderr, "FAIL: %s\n", reason);
	std::_Exit(1);
}

void isolate(int argc, char** argv)
{
	if (argc == 2 && ! std::strcmp(argv[1], "--new-netns")) {
		if (unshare(CLONE_NEWNET) != 0)
			fail("cannot create private network namespace (need CAP_SYS_ADMIN)");
	}
	else {
		std::ifstream cmdline("/proc/cmdline");
		std::string word;
		while (cmdline >> word && word != "zt7-disposable") {}
		if (argc != 1 || word != "zt7-disposable")
			fail("requires a zt7-disposable VM or explicit --new-netns");
	}
	auto* interfaces = if_nameindex();
	if (! interfaces || ! interfaces[0].if_index || std::strcmp(interfaces[0].if_name, "lo") || interfaces[1].if_index)
		fail("only lo may exist, even counting down interfaces");
	if_freenameindex(interfaces);
}

template <typename... Args> void ip(Args... args)
{
	const pid_t pid = fork();
	if (pid == 0) {
		execl("/usr/sbin/ip", "ip", args..., (char*)nullptr);
		execl("/usr/bin/ip", "ip", args..., (char*)nullptr);
		_exit(127);
	}
	int status;
	if (pid < 0 || waitpid(pid, &status, 0) != pid || ! WIFEXITED(status) || WEXITSTATUS(status))
		fail("ip failed to configure the private TAP");
}

void configure(int fd, const std::string& dev)
{
	// The constructor must finish configuring the link before returning.
	ifreq req {};
	dev.copy(req.ifr_name, IFNAMSIZ - 1);
	if (ioctl(fd, SIOCGIFFLAGS, &req) < 0 || ! (req.ifr_flags & IFF_UP))
		fail("TAP not up at constructor return");
	if (ioctl(fd, SIOCGIFMTU, &req) < 0 || req.ifr_mtu != mtu)
		fail("wrong TAP MTU at constructor return");
	if (ioctl(fd, SIOCGIFHWADDR, &req) < 0 || MAC(req.ifr_hwaddr.sa_data, 6) != localMac)
		fail("wrong TAP MAC at constructor return");

	ip("addr", "add", "192.0.2.1/30", "dev", dev.c_str());
	ip("neigh", "add", "192.0.2.2", "lladdr", "02:00:00:00:00:02", "nud", "permanent", "dev", dev.c_str());
	sockaddr_in addr { AF_INET, htons(localPort), { localIp }, {} };
	if (setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, dev.c_str(), dev.size() + 1) || bind(fd, (sockaddr*)&addr, sizeof(addr)))
		fail("cannot bind local UDP endpoint to TAP");
}

struct TestTap : LinuxEthernetTap {
	using LinuxEthernetTap::LinuxEthernetTap;
	unsigned int removals = 0;
	bool loseAddResult = false;
	bool addIp(const ZeroTier::InetAddress& addr) override
	{
		// Simulate losing the ACK and readback after a real first add:
		// the cache is invalid but the address is installed.
		return LinuxEthernetTap::addIp(addr) && ! loseAddResult;
	}
	bool removeIp(const ZeroTier::InetAddress& addr) override
	{
		++removals;
		return LinuxEthernetTap::removeIp(addr);
	}
};

void checkManagedIps(TestTap& tap)
{
	using ZeroTier::InetAddress;
	auto& netlink = ZeroTier::LinuxNetLink::getInstance();
	const auto dev = tap.deviceName();
	const InetAddress original("198.51.100.9/24"), changed("198.51.100.9/28"), local("192.0.2.1/30");
	auto has = [&tap](const InetAddress& addr) {
		const auto ips = tap.ips();
		return std::binary_search(ips.begin(), ips.end(), addr);
	};
	if (! has(local) || has(original))
		fail("unexpected initial TAP addresses");

	// Check the live route table, not the listener's asynchronous cache.
	const InetAddress target("203.0.113.0/24"), gateway("192.0.2.2");
	auto routeDevice = [] {
		std::ifstream table("/proc/net/route");
		std::string line;
		while (std::getline(table, line)) {
			char name[IFNAMSIZ] = {};
			unsigned int dest = 0;
			if (std::sscanf(line.c_str(), "%15s %x", name, &dest) == 2 && dest == htonl(0xcb007100))
				return std::string(name);
		}
		return std::string();
	};
	netlink.addRoute(target, gateway, local, "missing-zt6");
	if (! routeDevice().empty())
		fail("installed a managed route without its requested interface");
	netlink.addRoute(target, gateway, local, dev.c_str());
	if (routeDevice() != dev)
		fail("managed route missing on new TAP");
	netlink.delRoute(target, gateway, local, "missing-zt6");
	if (routeDevice() != dev)
		fail("removed a managed route through the wrong interface");
	netlink.delRoute(target, gateway, local, dev.c_str());
	if (! routeDevice().empty())
		fail("managed route withdrawal failed");
	netlink.addRoute(target, InetAddress(), local, dev.c_str());
	if (routeDevice() != dev)
		fail("source-qualified route missing on new TAP");
	netlink.delRoute(target, InetAddress(), local, dev.c_str());
	if (! routeDevice().empty())
		fail("source-qualified route withdrawal failed");

	// Race another writer against the warm cache in both directions.
	ip("addr", "add", "198.51.100.9/24", "dev", dev.c_str());
	if (! tap.addIp(original) || ! has(original))
		fail("concurrent address add did not converge");
	ip("addr", "del", "198.51.100.9/24", "dev", dev.c_str());
	if (! tap.removeIp(original) || has(original))
		fail("concurrent address removal did not converge");

	tap.syncManagedIps({ original });
	if (! has(original) || ! tap.addIp(original))
		fail("managed address not immediately visible or idempotent");
	if (tap.addIp(InetAddress("198.51.100.9/33")) || ! has(original))
		fail("invalid prefix replaced a working address");
	if (! tap.addIp(changed) || has(original) || ! has(changed))
		fail("TAP prefix replacement failed");
	tap.syncManagedIps({ original });
	if (! has(original) || has(changed) || ! tap.removeIp(original) || has(original))
		fail("managed prefix reconciliation or immediate removal failed");
	tap.syncManagedIps();
	if (! has(original))
		fail("unchanged configuration did not restore missing address");

	// Temporarily deny this test process new sockets, including readback.
	// Existing TAP readers poll two descriptors and must keep working.
	struct rlimit saved;
	if (getrlimit(RLIMIT_NOFILE, &saved))
		fail("cannot read descriptor limit");
	const struct rlimit limited { 3, saved.rlim_max };
	if (setrlimit(RLIMIT_NOFILE, &limited))
		fail("cannot simulate address withdrawal failure");
	std::fprintf(stderr, "Expect one managed address error while sockets are unavailable\n");
	tap.syncManagedIps({});
	if (setrlimit(RLIMIT_NOFILE, &saved) || ! has(original))
		fail("failed withdrawal lost the original address");
	tap.syncManagedIps();
	if (has(original) || ! has(local))
		fail("managed withdrawal retry changed the wrong addresses");

	// Prime a negative cache, then restore the managed address behind the
	// TAP's back. Verify withdrawal through the kernel, not the same cache.
	tap.syncManagedIps({ original });
	if (! tap.removeIp(original) || has(original) || ! netlink.addAddress(original, dev.c_str()))
		fail("could not stage stale negative address snapshot");
	tap.syncManagedIps({});
	if (! netlink.addAddress(original, dev.c_str()) || ! netlink.removeAddress(original, dev.c_str()))
		fail("withdrawal forgot an address hidden by a stale negative cache");

	std::fprintf(stderr, "Expect one managed address error for a lost add result\n");
	tap.loseAddResult = true;
	tap.syncManagedIps({ original });
	tap.loseAddResult = false;
	if (! has(original))
		fail("could not stage lost first-add result");
	tap.syncManagedIps({});
	if (has(original))
		fail("withdrawal lost an uncertain first add");

	const auto& selected = tap.syncManagedIps({ original, changed });
	if (selected.size() != 1 || selected.front() != changed || ! has(changed) || has(original))
		fail("conflicting prefixes did not select the most specific prefix");
	const auto removals = tap.removals;
	tap.syncManagedIps();
	tap.syncManagedIps({ changed, original });
	tap.syncManagedIps({ original, changed, InetAddress("198.51.100.9/33") });
	tap.syncManagedIps();
	if (tap.removals != removals || ! has(changed) || has(original))
		fail("periodic refresh or reordered configuration churned prefixes");
	tap.syncManagedIps({});

	// Exercise real positive and negative IPv6 ACKs without TAP readback
	// masking a missing or incorrectly matched reply.
	const InetAddress v6("2001:db8::9/64");
	if (! netlink.addAddress(v6, dev.c_str()) || netlink.addAddress(v6, dev.c_str()) || errno != EEXIST)
		fail("unexpected IPv6 add or duplicate ACK");
	if (! netlink.removeAddress(v6, dev.c_str()) || netlink.removeAddress(v6, dev.c_str()) || errno != EADDRNOTAVAIL)
		fail("unexpected IPv6 removal or missing-address ACK");
}

struct Packet {
	iphdr ip;
	udphdr udp;
	uint32_t sequence;
};
static_assert(sizeof(Packet) == 32);

struct Observer {
	std::mutex mutex;
	std::condition_variable changed;
	std::array<std::thread::id, flows> owners {};
	std::array<uint32_t, flows> last {};
	std::vector<Packet> pending;
	unsigned int load = 0;

	static void receive(void* arg, void*, uint64_t, const MAC& from, const MAC& to, unsigned int type, unsigned int, const void* data, unsigned int size)
	{
		if (type != 0x0800 || from != localMac || to != peerMac || size != sizeof(Packet))
			return;
		Packet packet;
		std::memcpy(&packet, data, sizeof(packet));   // TAP payload may be unaligned.
		const unsigned int flow = ntohs(packet.udp.dest) - peerPort;
		if (packet.ip.ihl != 5 || packet.ip.protocol != IPPROTO_UDP || packet.ip.saddr != localIp || packet.ip.daddr != peerIp || packet.udp.source != htons(localPort) || flow >= flows)
			return;

		auto& self = *static_cast<Observer*>(arg);
		std::lock_guard<std::mutex> lock(self.mutex);
		auto& owner = self.owners[flow];
		if (owner == std::thread::id())
			owner = std::this_thread::get_id();
		if (owner != std::this_thread::get_id())
			fail("UDP flow changed callback thread");
		if (packet.sequence == 0) {   // Saturation phase can legitimately drop packets.
			if (++self.load == 1024)
				self.changed.notify_one();
			return;
		}
		if (packet.sequence != ++self.last[flow])
			fail("missing, duplicate or reordered UDP callback");
		self.pending.push_back(packet);
		if (self.pending.size() % flows == 0)
			self.changed.notify_one();
	}
};

void reply(LinuxEthernetTap& tap, int fd, Packet packet)
{
	// Swapping IPv4 addresses preserves the header checksum. Do not reflect
	// an offloaded UDP checksum; UDP over IPv4 permits a zero checksum.
	std::swap(packet.ip.saddr, packet.ip.daddr);
	std::swap(packet.udp.source, packet.udp.dest);
	packet.udp.check = 0;
	tap.put(peerMac, localMac, 0x0800, &packet, sizeof(packet));

	pollfd p { fd, POLLIN, 0 };
	sockaddr_in peer {};
	socklen_t len = sizeof(peer);
	uint32_t received;
	if (poll(&p, 1, 5000) != 1 || recvfrom(fd, &received, sizeof(received), MSG_TRUNC | MSG_DONTWAIT, (sockaddr*)&peer, &len) != sizeof(received))
		fail("missing UDP reply via tap.put()");
	if (peer.sin_addr.s_addr != peerIp || peer.sin_port != packet.udp.source || received != packet.sequence)
		fail("wrong UDP reply source or sequence");
}

void exercise(unsigned int round)
{
	Observer state;
	// /dev/null cannot contain a legacy devicemap: always use the generated name.
	const unsigned int workers = round <= 3 ? 2 : 4;
	auto tap = std::make_unique<TestTap>("/dev/null", workers, false, localMac, mtu, 0, 0x12340000ULL + round, "integration", Observer::receive, &state);
	const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		fail("cannot create UDP socket");
	configure(fd, tap->deviceName());
	if (round == 1)
		checkManagedIps(*tap);
	auto send = [fd](unsigned int flow, uint32_t sequence) {
		sockaddr_in peer { AF_INET, htons(peerPort + flow), { peerIp }, {} };
		return sendto(fd, &sequence, sizeof(sequence), MSG_DONTWAIT, (sockaddr*)&peer, sizeof(peer));
	};

	// Always complete the reverse trip before sending the next batch. Learning
	// the injection queue on a reply would move a flow on its very next send.
	uint32_t sequence = 0;
	for (unsigned int batch = 0; batch < 36; ++batch) {
		const unsigned int depth = batch < 4 ? 1 : 4;
		for (unsigned int n = 0; n < depth; ++n) {
			++sequence;
			for (unsigned int flow = 0; flow < flows; ++flow)
				if (send(flow, sequence) != sizeof(sequence))
					fail("UDP send failed");
		}
		std::vector<Packet> packets;
		{
			std::unique_lock<std::mutex> lock(state.mutex);
			if (! state.changed.wait_for(lock, 5s, [&] { return state.pending.size() == flows * depth; })) {
				std::fprintf(stderr, "round %u batch %u: got %zu/%u frames\n", round, batch, state.pending.size(), flows * depth);
				ip("-s", "link", "show", "dev", tap->deviceName().c_str());
				ip("addr", "show", "dev", tap->deviceName().c_str());
				ip("neigh", "show", "dev", tap->deviceName().c_str());
				fail("timed out waiting for ordered TAP callbacks");
			}
			packets.swap(state.pending);
		}
		for (const auto& packet : packets)
			reply(*tap, fd, packet);
	}

	// Only the UDP socket is used by the producer. No calls into a dying TAP.
	std::atomic<bool> stop { false };
	std::thread producer([&] {
		while (! stop.load())
			(void)send(0, 0);
	});
	{
		std::unique_lock<std::mutex> lock(state.mutex);
		if (! state.changed.wait_for(lock, 5s, [&] { return state.load >= 1024; }))
			fail("continuous traffic did not reach a TAP reader");
	}
	const auto start = std::chrono::steady_clock::now();
	auto teardown = std::async(std::launch::async, [&tap] { tap.reset(); });
	if (teardown.wait_for(5s) != std::future_status::ready)
		fail("TAP destruction exceeded 5 seconds under continuous UDP traffic");
	teardown.get();
	const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
	stop = true;
	producer.join();
	close(fd);
	const std::set<std::thread::id> readers(state.owners.begin(), state.owners.end());
	if (readers.size() != workers)
		fail("flows did not reach every configured TAP reader");
	std::printf("round %u: %u UDP round trips, %zu readers, %u load callbacks, teardown %lld ms\n", round, flows * sequence, readers.size(), state.load, (long long)elapsed.count());
}

int fdCount()
{
	DIR* dir = opendir("/proc/self/fd");
	if (! dir)
		fail("cannot open /proc/self/fd");
	int count = -1;   // Exclude the directory descriptor itself.
	errno = 0;
	while (const dirent* entry = readdir(dir))
		if (entry->d_name[0] != '.')
			++count;
	if (errno || closedir(dir) != 0)
		fail("cannot read /proc/self/fd");
	return count;
}
}   // namespace

int main(int argc, char** argv)
try {
	isolate(argc, argv);
	(void)ZeroTier::LinuxNetLink::getInstance();   // Process-lifetime netlink socket.
	const auto baseline = fdCount();
	for (unsigned int round = 1; round <= 6; ++round) {
		exercise(round);
		if (fdCount() != baseline)
			fail("file descriptor count changed after teardown");
	}
	std::puts("PASS: Linux TAP ordering, bidirectional steering, teardown and descriptors");
	return 0;
}
catch (const std::exception& ex) {
	fail(ex.what());
}
