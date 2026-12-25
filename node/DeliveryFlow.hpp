/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#ifndef ZT_DELIVERY_FLOW_HPP
#define ZT_DELIVERY_FLOW_HPP

#include "Constants.hpp"

#include <linux/if_ether.h>
#include <stdint.h>

namespace ZeroTier {
namespace DeliveryFlow {

// FRAME and EXT_FRAME payloads need not be aligned.
inline unsigned int read16(const uint8_t* p)
{
	return (p[0] << 8) | p[1];
}

inline uint32_t read32(const uint8_t* p)
{
	return (read16(p) << 16) | read16(p + 2);
}

struct Order {
	static constexpr unsigned int count = 256;
	unsigned int bucket = count; // untracked
	bool fragment = false;
};

// Keep explicit path IDs unchanged. For unbonded traffic the delivery key
// includes ports, but the ordering bucket must also match later fragments.
inline unsigned int queueKey(uint64_t nwid, unsigned int etherType, const void* data, unsigned int len, unsigned int flowId, Order* order = nullptr)
{
	if (order)
		*order = {};
	if (flowId != static_cast<unsigned int>(ZT_QOS_NO_FLOW) || ! data) {
		return flowId;
	}

	const uint8_t* const ip = static_cast<const uint8_t*>(data);
	unsigned int pos, end, proto;
	bool fragment = false;
	if (etherType == ETH_P_IP && len >= 20 && (ip[0] >> 4) == 4) {
		pos = (ip[0] & 15) * 4;
		end = read16(ip + 2);
		if (pos < 20 || pos > end || end > len || (ip[6] & 0x80)) {
			return flowId;
		}
		proto = ip[9];
		fragment = (read16(ip + 6) & 0x3fff) != 0;
	}
	else if (etherType == ETH_P_IPV6 && len >= 40 && (ip[0] >> 4) == 6) {
		pos = 40;
		end = 40 + read16(ip + 4);
		if (end > len) {
			return flowId;
		}
		proto = ip[6];
		// Bound the walk through hop-by-hop, routing and destination options.
		unsigned int count = 0;
		while (proto == 0 || proto == 43 || proto == 60) {
			if (++count > 8 || (proto == 0 && pos != 40) || pos + 8 > end) {
				return flowId;
			}
			proto = ip[pos];
			pos += (ip[pos + 1] + 1) * 8;
			if (pos > end) {
				return flowId;
			}
		}
		fragment = proto == 44 && pos + 8 <= end;
	}
	else {
		return flowId;
	}

	// Validate against the IP length, not any trailing Ethernet padding.
	if (! fragment) {
		if (proto == 17 && pos + 8 <= end) {
			// Linux accepts a shorter UDP datagram and trims trailing IP
			// payload. Such packets still belong to the same transport flow.
			const unsigned int udpLen = read16(ip + pos + 4);
			if (udpLen < 8 || udpLen > end - pos)
				return flowId;
		}
		else if (proto == 6 && pos + 20 <= end) {
			const unsigned int tcpLen = (ip[pos + 12] >> 4) * 4;
			if (tcpLen < 20 || pos + tcpLen > end)
				return flowId;
		}
		else {
			return flowId;
		}
	}

	// Mix whole words, then avalanche (MurmurHash3 fmix32) so even ports
	// and fixed address prefixes still spread over power-of-two queue counts.
	uint32_t h = (uint32_t)(nwid >> 32) * 16777619U ^ (uint32_t)nwid;
	h = h * 16777619U ^ etherType;
	const bool v4 = etherType == ETH_P_IP;
	for (unsigned int i = v4 ? 12 : 8; i < (v4 ? 20U : 40U); i += 4) {
		h = h * 16777619U ^ read32(ip + i);
	}
	if (order) {
		order->bucket = (h ^ (h >> 8) ^ (h >> 16) ^ (h >> 24)) % Order::count;
		order->fragment = fragment;
	}
	if (fragment)
		return flowId;
	h = h * 16777619U ^ proto;
	h = h * 16777619U ^ read32(ip + pos); // source and destination ports
	h ^= h >> 16;
	h *= 0x85ebca6bU;
	h ^= h >> 13;
	h *= 0xc2b2ae35U;
	return h ^ (h >> 16);
}

}	// namespace DeliveryFlow
}	// namespace ZeroTier

#endif	 // ZT_DELIVERY_FLOW_HPP
