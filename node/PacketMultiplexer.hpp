/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * (c) ZeroTier, Inc.
 * https://www.zerotier.com/
 */

#ifndef ZT_PACKET_MULTIPLEXER_HPP
#define ZT_PACKET_MULTIPLEXER_HPP

#include "../osdep/BlockingQueue.hpp"
#include "MAC.hpp"
#include "Mutex.hpp"
#include "Network.hpp"
#include "RuntimeEnvironment.hpp"

#ifdef __LINUX__
#include "DeliveryFlow.hpp"
#endif

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace ZeroTier {

class PacketMultiplexer {
  public:
	PacketMultiplexer(const RuntimeEnvironment* renv);
	~PacketMultiplexer();

	void setUpPostDecodeReceiveThreads(unsigned int concurrency, bool cpuPinningEnabled);
	void stop();

	void putFrame(void* tPtr, const SharedPtr<Network>& network, const MAC& source, const MAC& dest, unsigned int etherType, unsigned int vlanId, const void* data, unsigned int len, unsigned int flowId);

  private:
	struct PacketRecord {
		void* tPtr;
		SharedPtr<Network> network;
		uint64_t source;
		uint64_t dest;
		unsigned int etherType;
		unsigned int vlanId;
		uint8_t data[ZT_MAX_MTU];
		unsigned int len;
#ifdef __LINUX__
		unsigned int orderBucket;
#endif
	};
	typedef std::unique_ptr<PacketRecord> PacketPtr;
	typedef BlockingQueue<PacketPtr> PacketQueue;
	enum Mode { DIRECT, SINGLE_QUEUE, MULTI_QUEUE, STOPPED };

	void stopWorkers();

	const RuntimeEnvironment* const RR;
	std::atomic<Mode> _mode { DIRECT };
	Mutex _lifecycle_m;
	std::vector<std::shared_ptr<PacketQueue> > _rxPacketQueues;
	std::vector<std::thread> _rxThreads;
	std::mutex _pool_m;
#ifdef __LINUX__
	friend struct DeliveryWaiterTest;   // Observe shutdown preconditions without timing guesses.
	// Bounded by address-hash buckets, not by traffic or peer count. All
	// fields below use the same lock as packet checkout and recycling.
	struct OrderBucket {
		size_t pending = 0;
		unsigned int next = 0, serving = 0;
		bool fragment = false;
	};
	OrderBucket _order[DeliveryFlow::Order::count];
	std::condition_variable _drained;
	unsigned int _waiters = 0;
	void complete(unsigned int bucket);
#endif
	std::vector<PacketPtr> _pool;
};

}	// namespace ZeroTier

#endif	 // ZT_PACKET_MULTIPLEXER_HPP
