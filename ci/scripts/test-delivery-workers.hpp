/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include "../../node/DeliveryFlow.hpp"
#include "../../node/Node.hpp"
#include "../../node/PacketMultiplexer.hpp"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <future>
#include <linux/if_ether.h>
#include <mutex>
#include <set>
#include <thread>

static bool testDeliveryWorkers()
try {
	constexpr uint64_t nwid = 0x0123456789abcdefULL;
	constexpr unsigned int flows = 31, rounds = 4;   // Odd flow count exposes round-robin dispatch.
	constexpr unsigned int original = flows * rounds, steps = 5;
	constexpr unsigned int none = static_cast<unsigned int>(ZT_QOS_NO_FLOW);
	struct Observations {
		std::mutex mutex;
		std::condition_variable done;
		std::thread::id worker[flows];
		std::thread::id mixed[2];   // Complete packets, fragments.
		unsigned int next[flows] {};
		unsigned int received = 0;
		bool valid = true;
	} observed;

	ZT_Node_Callbacks cb {};
	cb.stateGetFunction = [](ZT_Node*, void*, void*, ZT_StateObjectType type, const uint64_t*, void* data, unsigned int capacity) -> int {
		constexpr unsigned int len = sizeof(KNOWN_GOOD_IDENTITY) - 1;
		if (type != ZT_STATE_OBJECT_IDENTITY_SECRET || capacity < len)
			return -1;
		std::memcpy(data, KNOWN_GOOD_IDENTITY, len);
		return len;
	};
	cb.statePutFunction = [](ZT_Node*, void*, void*, ZT_StateObjectType, const uint64_t*, const void*, int) {};
	cb.eventCallback = [](ZT_Node*, void*, void*, ZT_Event, const void*) {};
	cb.wirePacketSendFunction = [](ZT_Node*, void*, void*, int64_t, const sockaddr_storage*, const void*, unsigned int, unsigned int) { return -1; };
	cb.virtualNetworkConfigFunction = [](ZT_Node*, void*, void*, uint64_t, void**, ZT_VirtualNetworkConfigOperation, const ZT_VirtualNetworkConfig*) { return 0; };
	cb.virtualNetworkFrameFunction = [](ZT_Node*, void* user, void*, uint64_t id, void**, uint64_t, uint64_t, unsigned int type, unsigned int, const void* data, unsigned int len) {
		auto& s = *static_cast<Observations*>(user);
		std::unique_lock<std::mutex> lock(s.mutex);
		const auto* ip = static_cast<const uint8_t*>(data);
		const auto thread = std::this_thread::get_id();
		if (id != nwid || ! ip || ! len) {
			s.valid = false;
		}
		else if (s.received >= original) {
			const unsigned int step = (s.received - original) % steps;
			auto& worker = s.mixed[step % 2];
			if (worker == std::thread::id())
				worker = thread;
			if (type != (s.received < original + steps ? ETH_P_IP : ETH_P_IPV6) || ip[len - 1] != step || worker != thread)
				s.valid = false;
			// Leave this callback unfinished with the mutex released. If the
			// other queue overtakes it, it will see the wrong expected step.
			if (step + 1 < steps)
				s.done.wait_for(lock, std::chrono::milliseconds(5), [&] { return ! s.valid; });
		}
		else if (type != ETH_P_IP || len != 29 || ip[21] % 2 || ip[21] / 2U >= flows) {
			s.valid = false;
		}
		else {
			const unsigned int flow = ip[21] / 2;
			if (! s.next[flow])
				s.worker[flow] = thread;
			if (s.worker[flow] != thread || ip[28] != s.next[flow])
				s.valid = false;
			++s.next[flow];
		}
		if (++s.received >= original)
			s.done.notify_all();
	};

	ZT_Node_Config config {};
	ZeroTier::Node node(&observed, nullptr, &config, &cb, 1);
	// Exercise two writers targeting the same expected-reply bucket, then
	// check matching and FIFO eviction after multiple cursor wraparounds.
	const auto replyId = [](unsigned int n) { return (uint64_t(n) << 40) | (1ULL << 32); };
	const auto registerReplies = [&](unsigned int n) {
		for (unsigned int i = 0; i < 1024; ++i) {
			node.expectReplyTo(replyId(n + i));
			(void)node.expectingReplyTo(replyId(n + i));
		}
	};
	std::thread writer(registerReplies, 1);
	registerReplies(1025);
	writer.join();
	for (unsigned int i = 1; i <= 300; ++i)
		node.expectReplyTo(replyId(i));
	for (unsigned int i = 1; i <= 300; ++i) {
		if (node.expectingReplyTo(replyId(i) | 0xffffffffULL) != (i > 300 - (ZT_EXPECTING_REPLIES_BUCKET_MASK2 + 1)))
			return false;
	}
	if (node.join(nwid, nullptr, nullptr) != ZT_RESULT_OK)
		return false;
	const auto network = node.network(nwid);
	if (! network)
		return false;
	node.initMultithreading(2, false);
	const auto put = [&](unsigned int type, const uint8_t* ip, unsigned int len) {
		node.RR->pm->putFrame(nullptr, network, ZeroTier::MAC(0x020000000001ULL), network->mac(), type, 0, ip, len, none);
	};
	const auto waitFor = [&](unsigned int count) {
		std::unique_lock<std::mutex> lock(observed.mutex);
		return observed.done.wait_for(lock, std::chrono::seconds(5), [&] { return observed.received >= count; }) && observed.valid && observed.received == count;
	};
	const auto send = [&](unsigned int flow, unsigned int seq) {
		// IPv4 UDP, 10.0.0.1:49152+2*flow -> 10.0.0.2:5000, one payload byte.
		uint8_t ip[] = { 0x45, 0, 0, 29, 0, 0, 0, 0, 64, 17, 0x66, 0xce, 10, 0, 0, 1, 10, 0, 0, 2,
						 0xc0, static_cast<uint8_t>(2 * flow), 0x13, 0x88, 0, 9, 0, 0, static_cast<uint8_t>(seq) };
		put(ETH_P_IP, ip, sizeof(ip));
	};
	for (unsigned int seq = 0; seq < rounds; ++seq)
		for (unsigned int flow = 0; flow < flows; ++flow)
			send(flow, seq);

	if (! waitFor(original))
		return false;

	// Complete, first fragment, complete, later fragment, complete. Split a
	// 24-byte UDP datagram at byte 16, so the last fragment has no ports.
	const auto sendMixed = [&](unsigned int type) {
		using ZeroTier::DeliveryFlow::Order;
		using ZeroTier::DeliveryFlow::queueKey;
		const bool v4 = type == ETH_P_IP;
		unsigned int flow = 0, bucket = 0;
		for (unsigned int step = 0; step < steps; ++step) {
			const bool first = step == 1, later = step == 3;
			const bool fragment = first || later;
			const unsigned int pos = v4 ? 20 : (fragment ? 48 : 40);
			const unsigned int len = pos + (first ? 16 : later ? 8 : 24);
			uint8_t ip[64] {};
			if (v4) {
				ip[0] = 0x45;
				ip[3] = len;
				ip[5] = fragment ? 1 : 0;
				ip[6] = first ? 0x20 : 0;   // MF
				ip[7] = later ? 2 : 0;      // Offset in 8-byte units
				ip[8] = 64;
				ip[9] = 17;
				ip[12] = ip[16] = 10;
				ip[15] = 1;
				ip[19] = 2;
			}
			else {
				ip[0] = 0x60;
				ip[5] = len - 40;
				ip[6] = fragment ? 44 : 17;
				ip[7] = 64;
				ip[8] = ip[24] = 0xfd;
				ip[23] = 1;
				ip[39] = 2;
				if (fragment) {
					ip[40] = 17;
					ip[43] = first ? 1 : 16;   // M flag or offset
					ip[47] = 1;
				}
			}
			if (! later) {
				ip[pos] = 0xc0;
				ip[pos + 1] = 2 * flow;
				ip[pos + 2] = 0x13;
				ip[pos + 3] = 0x88;
				ip[pos + 5] = 24;
			}
			ip[len - 1] = step;
			// Require a shared ordering bucket but opposite delivery queues.
			while (! step && queueKey(nwid, type, ip, len, none) % 2 == none % 2) {
				if (++flow == flows)
					return flows;
				ip[pos + 1] = 2 * flow;
			}
			Order order;
			const bool fallback = queueKey(nwid, type, ip, len, none, &order) % 2 == none % 2;
			if (! step)
				bucket = order.bucket;
			if (fallback != fragment || order.fragment != fragment || order.bucket != bucket || bucket >= Order::count)
				return flows;
			put(type, ip, len);
		}
		return flow;
	};
	for (const unsigned int type : { ETH_P_IP, ETH_P_IPV6 }) {
		// A transition can block in putFrame itself. Stop wakes a stuck producer.
		auto producer = std::async(std::launch::async, sendMixed, type);
		if (producer.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
			node.stopMultithreading();
			return false;
		}
		const unsigned int flow = producer.get();
		if (flow == flows || ! waitFor(original + (type == ETH_P_IP ? steps : 2 * steps)))
			return false;
		if (type == ETH_P_IP && observed.mixed[0] != observed.worker[flow])
			return false;
	}
	node.stopMultithreading();
	send(0, rounds);   // Stopped delivery must not fall back to a synchronous callback.

	std::lock_guard<std::mutex> lock(observed.mutex);
	std::set<std::thread::id> workers;
	for (unsigned int flow = 0; flow < flows; ++flow) {
		if (observed.next[flow] != rounds)
			return false;
		workers.insert(observed.worker[flow]);
	}
	return observed.valid && observed.received == original + 2 * steps && workers.size() == 2 && ! workers.count(std::this_thread::get_id()) &&
		observed.mixed[0] != observed.mixed[1] && workers.count(observed.mixed[0]) && workers.count(observed.mixed[1]);
}
catch (...) {
	return false;
}
