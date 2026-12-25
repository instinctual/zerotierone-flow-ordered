/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * (c) ZeroTier, Inc.
 * https://www.zerotier.com/
 */

#include "PacketMultiplexer.hpp"

#include "Constants.hpp"
#include "Node.hpp"
#include "RuntimeEnvironment.hpp"

#include <stdio.h>
#include <stdlib.h>

namespace ZeroTier {

PacketMultiplexer::PacketMultiplexer(const RuntimeEnvironment* renv) : RR(renv)
{
}

PacketMultiplexer::~PacketMultiplexer()
{
	stop();
}

void PacketMultiplexer::putFrame(void* tPtr, const SharedPtr<Network>& network, const MAC& source, const MAC& dest, unsigned int etherType, unsigned int vlanId, const void* data, unsigned int len, unsigned int flowId)
{
	const Mode mode = _mode.load();
	if (mode == DIRECT) {
		RR->node->putFrame(tPtr, network->id(), network->userPtr(), source, dest, etherType, vlanId, data, len);
		return;
	}
	if (mode == STOPPED || len > ZT_MAX_MTU) {
		return;
	}

#ifdef __LINUX__
	// Classify outside the pool lock, without touching queues that stop() can release.
	DeliveryFlow::Order order;
	const unsigned int queueKey = mode == MULTI_QUEUE ? DeliveryFlow::queueKey(network->id(), etherType, data, len, flowId, &order) : flowId;
#else
	const unsigned int queueKey = flowId;
#endif
	PacketPtr packet;
	std::shared_ptr<PacketQueue> queue;
	{
		std::unique_lock<std::mutex> l(_pool_m);
		if (_mode != mode)
			return;
#ifdef __LINUX__
		// Fragments have no reliable ports. Drain only on transitions to
		// or from the fragment FIFO. A waiting transition reserves its
		// turn so a concurrent producer cannot extend the previous batch.
		if (order.bucket < DeliveryFlow::Order::count) {
			auto& b = _order[order.bucket];
			if (b.next != b.serving || (b.pending && b.fragment != order.fragment)) {
				const auto ticket = b.next++;
				++_waiters;
				_drained.wait(l, [&] { return _mode != mode || (ticket == b.serving && (! b.pending || b.fragment == order.fragment)); });
				++b.serving;
				if (--_waiters)
					_drained.notify_all();
				if (_mode != mode)
					return;
			}
			++b.pending;
			b.fragment = order.fragment;
		}
#endif
		// A producer blocked in postLimit must keep its queue alive through stop.
		queue = _rxPacketQueues[queueKey % _rxPacketQueues.size()];
		if (! _pool.empty()) {
			packet = std::move(_pool.back());
			_pool.pop_back();
		}
	}
	try {
		if (! packet)
			packet.reset(new PacketRecord);
#ifdef __LINUX__
		packet->orderBucket = order.bucket;
#endif
		packet->tPtr = tPtr;
		packet->network = network;   // pins the original userPtr storage across leave/rejoin
		packet->source = source.toInt();
		packet->dest = dest.toInt();
		packet->etherType = etherType;
		packet->vlanId = vlanId;
		packet->len = len;
		memcpy(packet->data, data, len);
		queue->postLimit(std::move(packet), 2048);
	}
	catch (...) {
#ifdef __LINUX__
		std::lock_guard<std::mutex> lock(_pool_m);
		complete(order.bucket);
#endif
		throw;
	}
}

#ifdef __LINUX__
void PacketMultiplexer::complete(unsigned int bucket)
{
	if (bucket < DeliveryFlow::Order::count && --_order[bucket].pending == 0) {
		_order[bucket].fragment = false;
		if (_waiters)
			_drained.notify_all();
	}
}
#endif

void PacketMultiplexer::setUpPostDecodeReceiveThreads(unsigned int concurrency, bool cpuPinningEnabled)
{
#if defined(__APPLE__) || defined(__OpenBSD__) || defined(__NetBSD__) || defined(__WINDOWS__)
	return;
#else
	Mutex::Lock l(_lifecycle_m);
	// Reloading local.conf must not add a second consumer to any flow queue.
	if (! concurrency || _mode != DIRECT) {
		return;
	}

	try {
		_rxPacketQueues.reserve(concurrency);
		_rxThreads.reserve(concurrency);
		_pool.reserve(2048 * (size_t)concurrency);
		for (unsigned int i = 0; i < concurrency; ++i) {
			auto queue = std::make_shared<PacketQueue>();
			_rxPacketQueues.push_back(queue);
			_rxThreads.emplace_back([this, queue, i]() {
				fprintf(stderr, "Created post-decode packet ingestion thread %u\n", i);
				PacketPtr packet;
				while (queue->get(packet)) {
					try {
						RR->node->putFrame(packet->tPtr, packet->network->id(), packet->network->userPtr(), MAC(packet->source), MAC(packet->dest), packet->etherType, packet->vlanId, packet->data, packet->len);
					}
					catch (...) {
						fprintf(stderr, "ERROR: exception delivering virtual network frame\n");
					}
					packet->network.zero();
					std::lock_guard<std::mutex> l(_pool_m);
#ifdef __LINUX__
					complete(packet->orderBucket);
#endif
					if (_pool.size() < _pool.capacity()) {
						_pool.push_back(std::move(packet));
					}
				}
			});
		}
		_mode = concurrency > 1 ? MULTI_QUEUE : SINGLE_QUEUE;
	}
	catch (...) {
		stopWorkers();
		throw;
	}
#endif
}

void PacketMultiplexer::stop()
{
	Mutex::Lock l(_lifecycle_m);
	{
		std::lock_guard<std::mutex> poolLock(_pool_m);
		_mode = STOPPED;
#ifdef __LINUX__
		_drained.notify_all();
#endif
	}
	stopWorkers();
}

// Called with _lifecycle_m held and no new producers admitted. Do not hold
// _pool_m while joining: a worker may still be recycling its last frame.
void PacketMultiplexer::stopWorkers()
{
	for (auto& queue : _rxPacketQueues) {
		queue->stop();
	}
	for (auto& thread : _rxThreads) {
		if (thread.joinable()) {
			thread.join();
		}
	}
	_rxThreads.clear();
	_rxPacketQueues.clear();   // pending packets are owned by the queues
	_pool.clear();
}

}	// namespace ZeroTier
