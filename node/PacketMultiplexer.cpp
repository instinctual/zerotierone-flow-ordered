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

	PacketPtr packet;
	std::shared_ptr<PacketQueue> queue;
	{
		Mutex::Lock l(_pool_m);
		if (_mode != QUEUED) {
			return;
		}
		// A producer blocked in postLimit must keep its queue alive through stop.
		queue = _rxPacketQueues[flowId % _rxPacketQueues.size()];
		if (! _pool.empty()) {
			packet = std::move(_pool.back());
			_pool.pop_back();
		}
	}
	if (! packet) {
		packet.reset(new PacketRecord);
	}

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
					Mutex::Lock l(_pool_m);
					if (_pool.size() < _pool.capacity()) {
						_pool.push_back(std::move(packet));
					}
				}
			});
		}
		_mode = QUEUED;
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
		Mutex::Lock poolLock(_pool_m);
		_mode = STOPPED;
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
