/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#ifndef ZT_TEST_DELIVERY_FLOW_HPP
#define ZT_TEST_DELIVERY_FLOW_HPP

#include "../../node/DeliveryFlow.hpp"

#include <initializer_list>
#include <stdio.h>
#include <string.h>

static int testDeliveryFlow()
{
	using ZeroTier::DeliveryFlow::queueKey;
	const unsigned int none = static_cast<unsigned int>(ZT_QOS_NO_FLOW);
	const uint64_t nwid = 0x123456789abcdef0ULL;
	for (const unsigned int type : { ETH_P_IP, ETH_P_IPV6 }) {
		const bool v4 = type == ETH_P_IP;
		for (const unsigned int proto : { 6U, 17U }) {
			const unsigned int base = v4 ? 20 : 40;
			unsigned int len = base + 24;
			uint8_t storage[96] = {};
			uint8_t* const ip = storage + 1; // deliberately unaligned
			ip[0] = v4 ? 0x45 : 0x60;
			ip[v4 ? 3 : 5] = v4 ? len : len - base;
			ip[v4 ? 9 : 6] = proto;
			ip[v4 ? 15 : 23] = 1;
			ip[base - 1] = 2;
			ip[base] = 0xc0;
			ip[base + 2] = 0x1f;
			ip[base + 3] = 0x90;
			ip[base + 5] = 24;   // UDP length
			ip[base + 12] = 0x50; // TCP data offset

			auto key = [&]() { return queueKey(nwid, type, ip, len, none); };
			auto fail = [&](const char* what) {
				fprintf(stderr, "[delivery] IPv%d protocol %u: %s FAILED\n", v4 ? 4 : 6, proto, what);
				return -1;
			};
			const unsigned int original = key();
			if (original == none || queueKey(nwid, type, ip, len, 0) != 0 || queueKey(nwid, type, ip, len, 123) != 123) {
				return fail("missing vs explicit flow ID");
			}
			if (queueKey(nwid ^ 1, type, ip, len, none) == original || queueKey(nwid ^ (1ULL << 63), type, ip, len, none) == original) {
				return fail("network discriminator");
			}
			for (unsigned int n = 0; n < len; ++n) {
				if (queueKey(nwid, type, ip, n, none) != none) {
					return fail("truncated frame");
				}
			}
			if (queueKey(nwid, ETH_P_ARP, ip, len, none) != none) {
				return fail("non-IP EtherType");
			}
			ip[0] ^= 0x10;
			if (key() != none) {
				return fail("wrong IP version");
			}
			ip[0] ^= 0x10;
			ip[v4 ? 3 : 5] -= 20; // only ports inside the declared IP length
			if (key() != none) {
				return fail("transport header in padding");
			}
			ip[v4 ? 3 : 5] += 20;
			for (unsigned int i = v4 ? 12 : 8; i < base + 4; ++i) {
				ip[i] ^= 1;
				if (key() == original) {
					return fail("address or port byte ignored");
				}
				ip[i] ^= 1;
			}
			// A simple XOR modulo the worker count strands fixed-parity flows.
			for (unsigned int i : { base + 1, base + 3 }) {
				const uint8_t saved = ip[i];
				unsigned int used[2] = {};
				for (unsigned int port = 0; port < 256; ++port) {
					ip[i] = port;
					used[port & 1] |= 1U << (key() % 8);
				}
				if (used[0] != 255 || used[1] != 255) {
					return fail("even/odd port distribution");
				}
				ip[i] = saved;
			}

			ip[v4 ? 4 : 3]++; // identification or flow label
			ip[v4 ? 8 : 7]++; // TTL or hop limit
			ip[base + 6]++;   // sequence or checksum
			ip[len - 1]++;
			if (key() != original || queueKey(nwid, type, ip, len + 8, none) != original) {
				return fail("per-packet fields or padding changed key");
			}
			if (proto == 17) {
				// Linux trims trailing IP payload beyond the UDP length. Both
				// forms must use the same worker and fragment ordering bucket.
				ZeroTier::DeliveryFlow::Order full;
				queueKey(nwid, type, ip, len, none, &full);
				for (unsigned int udpLen : { 8U, 23U, 24U }) {
					ip[base + 5] = udpLen;
					ZeroTier::DeliveryFlow::Order order;
					if (queueKey(nwid, type, ip, len, none, &order) != original || order.bucket != full.bucket || order.fragment)
						return fail("trailing IP payload changed UDP steering");
				}
				for (unsigned int udpLen : { 0U, 7U, 25U }) {
					ip[base + 5] = udpLen;
					if (queueKey(nwid, type, ip, len + 8, none) != none)
						return fail("invalid UDP length accepted");
				}
				ip[base + 5] = 24;
			}
			ip[v4 ? 9 : 6] = proto == 6 ? 17 : 6;
			if (key() == original || key() == none) {
				return fail("transport protocol ignored");
			}
			ip[v4 ? 9 : 6] = 1;
			if (key() != none) {
				return fail("unparsed traffic");
			}
			ip[v4 ? 9 : 6] = proto;
			ip[base + 12] = 0x40;
			ip[base + 5] = 7;
			if (key() != none) {
				return fail("invalid transport length");
			}
			ip[base + 12] = 0x50;
			ip[base + 5] = 24;

			// Insert IPv4 options or an IPv6 destination options header.
			memmove(ip + base + 8, ip + base, 24);
			memset(ip + base, 0, 8);
			len += 8;
			ip[v4 ? 3 : 5] += 8;
			if (v4) {
				ip[0] = 0x47;
				ip[6] = 0x40; // DF is not fragmentation
			}
			else {
				ip[6] = 60;
				ip[base] = proto;
			}
			if (key() != original) {
				return fail("IP options changed key");
			}
			if (v4) {
				ip[0] = 0x44;
			}
			else {
				ip[base + 1] = 255;
			}
			if (key() != none) {
				return fail("invalid IP header length");
			}
			if (v4) {
				ip[0] = 0x47;
				ip[6] = 0x20; // MF
			}
			else {
				ip[6] = 44;
				ip[base + 1] = 0;
				ip[base + 3] = 1; // M
			}
			if (key() != none) {
				return fail("first fragment");
			}
			if (v4) {
				ip[6] = 0;
				ip[7] = 1;
			}
			else {
				ip[base + 3] = 8;
			}
			ip[base + 8] ^= 1;
			if (key() != none) {
				return fail("later fragment");
			}
		}
	}
	printf("[delivery] Linux receive queue steering OK\n");
	return 0;
}

#endif	 // ZT_TEST_DELIVERY_FLOW_HPP
