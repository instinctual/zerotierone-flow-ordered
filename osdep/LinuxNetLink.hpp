/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * (c) ZeroTier, Inc.
 * https://www.zerotier.com/
 */

#ifndef ZT_LINUX_NETLINK_HPP
#define ZT_LINUX_NETLINK_HPP

#include "../node/Constants.hpp"

#ifdef __LINUX__

#include <asm/types.h>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <linux/rtnetlink.h>
#include <map>
#include <set>
#include <sys/socket.h>
#include <vector>
// #include <linux/if.h>

#include "../node/Hashtable.hpp"
#include "../node/InetAddress.hpp"
#include "../node/MAC.hpp"
#include "../node/Mutex.hpp"
#include "Thread.hpp"

namespace ZeroTier {

namespace LinuxNetLinkDetail {

// Parse exactly one datagram. Return 1 on completion, 0 to keep receiving,
// or a negative errno. Only the notification socket has no request.
template <typename Handler> inline int parseMessages(struct nlmsghdr* msg, unsigned int len, const struct sockaddr_nl& peer, const struct nlmsghdr* request, Handler handle)
{
	// Multicast notifications can carry the sequence of the originating request.
	if (peer.nl_family != AF_NETLINK || peer.nl_pid != 0 || (request ? peer.nl_groups != 0 : peer.nl_groups == 0))
		return 0;

	if (! len)
		return -EBADMSG;
	const bool dump = request && (request->nlmsg_type == RTM_GETLINK || request->nlmsg_type == RTM_GETROUTE);
	bool complete = false;
	for (; len; msg = NLMSG_NEXT(msg, len)) {
		if (! NLMSG_OK(msg, len) || NLMSG_ALIGN(msg->nlmsg_len) > len)
			return -EBADMSG;
		if (complete || (request && msg->nlmsg_seq != request->nlmsg_seq))
			continue;
		if (msg->nlmsg_type == NLMSG_OVERRUN)
			return -ENOBUFS;
		if (dump && (msg->nlmsg_flags & NLM_F_DUMP_INTR))
			return -EINTR;
		if (msg->nlmsg_type == NLMSG_ERROR) {
			if (msg->nlmsg_len < NLMSG_LENGTH(sizeof(struct nlmsgerr)))
				return -EBADMSG;
			const struct nlmsgerr* ack = (const struct nlmsgerr*)NLMSG_DATA(msg);
			if (! request || ack->msg.nlmsg_seq != request->nlmsg_seq || ack->msg.nlmsg_type != request->nlmsg_type || ack->msg.nlmsg_len != request->nlmsg_len)
				continue;
			if (ack->error)
				return (ack->error < 0 && ack->error >= -4095) ? ack->error : -EBADMSG;
			complete = ! dump;
			continue;
		}
		if (msg->nlmsg_type == NLMSG_DONE && dump) {
			int status = 0;
			if (msg->nlmsg_len != NLMSG_HDRLEN) {
				if (msg->nlmsg_len < NLMSG_LENGTH(sizeof(status)))
					return -EBADMSG;
				memcpy(&status, NLMSG_DATA(msg), sizeof(status));
			}
			if (status)
				return (status < 0 && status >= -4095) ? status : -EBADMSG;
			complete = true;
			continue;
		}
		if (msg->nlmsg_type < NLMSG_MIN_TYPE)
			continue;
		if (request && (! dump || msg->nlmsg_type != (request->nlmsg_type == RTM_GETLINK ? RTM_NEWLINK : RTM_NEWROUTE)))
			continue;
		switch (msg->nlmsg_type) {
			case RTM_NEWLINK:
			case RTM_DELLINK:
				if (msg->nlmsg_len < NLMSG_LENGTH(sizeof(struct ifinfomsg)))
					return -EBADMSG;
				break;
			case RTM_NEWADDR:
			case RTM_DELADDR:
				if (msg->nlmsg_len < NLMSG_LENGTH(sizeof(struct ifaddrmsg)))
					return -EBADMSG;
				break;
			case RTM_NEWROUTE:
			case RTM_DELROUTE:
				if (msg->nlmsg_len < NLMSG_LENGTH(sizeof(struct rtmsg)))
					return -EBADMSG;
				break;
			default:
				continue;
		}
		if (! handle(msg))
			return -EBADMSG;
	}
	return ! request || complete;
}

}	// namespace LinuxNetLinkDetail

/**
 * Interface with Linux's RTNETLINK
 */
class LinuxNetLink {
  private:
	LinuxNetLink();
	~LinuxNetLink();

  public:
	struct Route {
		InetAddress target;
		InetAddress via;
		InetAddress src;
		int ifidx;

		inline bool operator==(const Route& r) const
		{
			return ((target == r.target) && (via == r.via) && (src == r.src) && (ifidx == r.ifidx));
		}
		inline bool operator!=(const Route& r) const
		{
			return (! (*this == r));
		}
		inline bool operator<(const Route& r) const
		{
			if (target < r.target) {
				return true;
			}
			else if (target == r.target) {
				if (via < r.via) {
					return true;
				}
				else if (via == r.via) {
					if (src < r.src) {
						return true;
					}
					else if (src == r.src) {
						return (ifidx < r.ifidx);
					}
				}
			}
			return false;
		}
		inline bool operator>(const Route& r) const
		{
			return (r < *this);
		}
		inline bool operator<=(const Route& r) const
		{
			return ! (r < *this);
		}
		inline bool operator>=(const Route& r) const
		{
			return ! (*this < r);
		}
	};

	static LinuxNetLink& getInstance()
	{
		static LinuxNetLink instance;
		return instance;
	}

	LinuxNetLink(LinuxNetLink const&) = delete;
	void operator=(LinuxNetLink const&) = delete;

	void addRoute(const InetAddress& target, const InetAddress& via, const InetAddress& src, const char* ifaceName);
	void delRoute(const InetAddress& target, const InetAddress& via, const InetAddress& src, const char* ifaceName);

	// True only on a successful kernel ACK. On failure errno describes the error.
	bool addAddress(const InetAddress& addr, const char* iface);
	bool removeAddress(const InetAddress& addr, const char* iface);

	bool routeIsSet(const InetAddress& target, const InetAddress& via, const InetAddress& src, const char* ifname);

	void threadMain() throw();

  private:
	bool _request(struct nlmsghdr& req);
	bool _doRecv(int fd, const struct nlmsghdr* request);
	bool _changeAddress(const InetAddress& addr, const char* iface, bool add);

	bool _processMessage(struct nlmsghdr* nlp);
	bool _routeChanged(struct nlmsghdr* nlp);
	bool _linkAdded(struct nlmsghdr* nlp);
	void _linkDeleted(struct nlmsghdr* nlp);
	bool _ipAddressChanged(struct nlmsghdr* nlp);

	void _requestInterfaceList();
	void _requestRoutes(int family);

	Thread _t;
	std::atomic<bool> _running;

	std::atomic<uint32_t> _seq;

	std::map<InetAddress, std::set<LinuxNetLink::Route> > _routes;
	Mutex _routes_m;

	struct iface_entry {
		iface_entry()
		{
			memset(this, 0, sizeof(iface_entry));
		}
		int index;
		char ifacename[16];	  // IFNAMSIZ on Linux == 16
		char mac[18];
		char mac_bin[6];
		unsigned int mtu;
	};
	Hashtable<int, iface_entry> _interfaces;
	Mutex _if_m;

	// socket communication vars;
	int _fd;
	struct sockaddr_nl _la;
};

}	// namespace ZeroTier

#endif

#endif	 // ZT_LINUX_NETLINK_HPPS
