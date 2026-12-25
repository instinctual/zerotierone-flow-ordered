/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * (c) ZeroTier, Inc.
 * https://www.zerotier.com/
 */

#include "../node/Constants.hpp"

#include <cerrno>

// #define ZT_NETLINK_TRACE

#ifdef __LINUX__

#include "LinuxNetLink.hpp"

#include <chrono>
#include <net/if.h>
#include <poll.h>
#include <unistd.h>

#ifndef IFNAMSIZ
#define IFNAMSIZ 16
#endif
const int ZT_RTE_METRIC = 5000;

namespace ZeroTier {

struct nl_route_req {
	struct nlmsghdr nl;
	struct rtmsg rt;
	char buf[8192];
};

struct nl_if_req {
	struct nlmsghdr nl;
	struct ifinfomsg ifa;
	char buf[8192];
};

struct nl_adr_req {
	struct nlmsghdr nl;
	struct ifaddrmsg ifa;
	char buf[8192];
};

LinuxNetLink::LinuxNetLink() : _t(), _running(false), _seq(0), _interfaces(), _if_m(), _fd(socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE)), _la({ 0 })
{
	_la.nl_family = AF_NETLINK;
	_la.nl_pid = 0;	  // getpid()+1;
	_la.nl_groups = RTMGRP_LINK | RTMGRP_IPV4_IFADDR | RTMGRP_IPV6_IFADDR | RTMGRP_IPV4_ROUTE | RTMGRP_IPV6_ROUTE | RTMGRP_NOTIFY;
	if (bind(_fd, (struct sockaddr*)&_la, sizeof(_la))) {
		fprintf(stderr, "Error connecting to RTNETLINK: %s\n", strerror(errno));
		::exit(1);
	}

	_requestRoutes(AF_INET);
	_requestRoutes(AF_INET6);
	_requestInterfaceList();

	_running = true;
	_t = Thread::start(this);
}

LinuxNetLink::~LinuxNetLink()
{
	_running = false;
	Thread::join(_t);
	::close(_fd);
}

bool LinuxNetLink::_request(struct nlmsghdr& req)
{
	// Only _fd subscribes to multicast. Each request has its own unicast port.
	int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
	if (fd < 0)
		return false;

	do {
		req.nlmsg_seq = ++_seq;
	} while (! req.nlmsg_seq);

	struct sockaddr_nl kernel = {};
	kernel.nl_family = AF_NETLINK;
	const ssize_t sent = sendto(fd, &req, req.nlmsg_len, MSG_DONTWAIT, (struct sockaddr*)&kernel, sizeof(kernel));
	if (sent >= 0 && sent != req.nlmsg_len)
		errno = EIO;
	const bool ok = sent == req.nlmsg_len && _doRecv(fd, &req);
	const int error = errno;
	close(fd);
	errno = error;
	return ok;
}

bool LinuxNetLink::_doRecv(int fd, const struct nlmsghdr* request)
{
	// An unrelated reply or signal must not restart the timeout.
	using namespace std::chrono;
	const auto deadline = steady_clock::now() + seconds(1);
	alignas(struct nlmsghdr) char buf[65536];
	for (;;) {
		const auto remaining = duration_cast<milliseconds>(deadline - steady_clock::now()).count();
		struct pollfd pfd = { fd, POLLIN, 0 };
		const int ready = remaining > 0 ? poll(&pfd, 1, (int)remaining) : 0;
		if (ready <= 0) {
			if (ready < 0 && errno == EINTR)
				continue;
			if (! ready)
				errno = ETIMEDOUT;
			return false;
		}

		struct sockaddr_nl peer = {};
		struct iovec iov = { buf, sizeof(buf) };
		struct msghdr msg = {};
		msg.msg_name = &peer;
		msg.msg_namelen = sizeof(peer);
		msg.msg_iov = &iov;
		msg.msg_iovlen = 1;
		const ssize_t len = recvmsg(fd, &msg, MSG_DONTWAIT);
		if (len < 0) {
			if (errno == EINTR || errno == EAGAIN)
				continue;
			return false;
		}
		if (! len || (msg.msg_flags & MSG_TRUNC) || msg.msg_namelen != sizeof(peer)) {
			errno = EBADMSG;
			return false;
		}
		const int result = LinuxNetLinkDetail::parseMessages((struct nlmsghdr*)buf, (unsigned int)len, peer, request, [this](struct nlmsghdr* nlp) { return _processMessage(nlp); });
		if (result < 0)
			errno = -result;
		if (result)
			return result > 0;
	}
}

void LinuxNetLink::threadMain() throw()
{
	while (_running) {
		if (! _doRecv(_fd, nullptr) && errno != ETIMEDOUT)
			Thread::sleep(250);
	}
}

bool LinuxNetLink::_processMessage(struct nlmsghdr* nlp)
{
	switch (nlp->nlmsg_type) {
		case RTM_NEWLINK:
			return _linkAdded(nlp);
		case RTM_DELLINK:
			_linkDeleted(nlp);
			break;
		case RTM_NEWADDR:
		case RTM_DELADDR:
			return _ipAddressChanged(nlp);
		case RTM_NEWROUTE:
		case RTM_DELROUTE:
			return _routeChanged(nlp);
	}
	return true;
}

bool LinuxNetLink::_ipAddressChanged(struct nlmsghdr* nlp)
{
#ifdef ZT_NETLINK_TRACE
	struct ifaddrmsg* ifap = (struct ifaddrmsg*)NLMSG_DATA(nlp);
	struct rtattr* rtap = (struct rtattr*)IFA_RTA(ifap);
	int ifal = IFA_PAYLOAD(nlp);
	if (ifap->ifa_family != AF_INET && ifap->ifa_family != AF_INET6)
		return true;
	const unsigned int addrLen = ifap->ifa_family == AF_INET ? 4 : 16;

	char addr[INET6_ADDRSTRLEN] = { 0 };
	char local[INET6_ADDRSTRLEN] = { 0 };
	char label[INET6_ADDRSTRLEN] = { 0 };
	char bcast[INET6_ADDRSTRLEN] = { 0 };

	for (; RTA_OK(rtap, ifal); rtap = RTA_NEXT(rtap, ifal)) {
		switch (rtap->rta_type) {
			case IFA_ADDRESS:
				if (RTA_PAYLOAD(rtap) < addrLen)
					return false;
				inet_ntop(ifap->ifa_family, RTA_DATA(rtap), addr, INET6_ADDRSTRLEN);
				break;
			case IFA_LOCAL:
				if (RTA_PAYLOAD(rtap) < addrLen)
					return false;
				inet_ntop(ifap->ifa_family, RTA_DATA(rtap), local, INET6_ADDRSTRLEN);
				break;
			case IFA_LABEL:
				if (RTA_PAYLOAD(rtap) >= sizeof(label))
					return false;
				memcpy(label, RTA_DATA(rtap), RTA_PAYLOAD(rtap));
				break;
			case IFA_BROADCAST:
				if (RTA_PAYLOAD(rtap) < addrLen)
					return false;
				inet_ntop(ifap->ifa_family, RTA_DATA(rtap), bcast, INET6_ADDRSTRLEN);
				break;
		}
	}

	if (ifal)
		return false;
	fprintf(stderr, "%s IP Address %s local: %s label: %s broadcast: %s\n", nlp->nlmsg_type == RTM_NEWADDR ? "Added" : "Removed", addr, local, label, bcast);
#endif
	return true;
}

bool LinuxNetLink::_routeChanged(struct nlmsghdr* nlp)
{
	struct rtmsg* rtp = (struct rtmsg*)NLMSG_DATA(nlp);
	struct rtattr* rtap = (struct rtattr*)RTM_RTA(rtp);
	int rtl = RTM_PAYLOAD(nlp);
	if (rtp->rtm_family != AF_INET && rtp->rtm_family != AF_INET6)
		return true;
	const unsigned int addrLen = rtp->rtm_family == AF_INET ? 4 : 16;

	Route r = {};
	bool wecare = false;
	for (; RTA_OK(rtap, rtl); rtap = RTA_NEXT(rtap, rtl)) {
		switch (rtap->rta_type) {
			case RTA_DST:
			case RTA_SRC:
			case RTA_GATEWAY: {
				if (RTA_PAYLOAD(rtap) < addrLen)
					return false;
				InetAddress& addr = rtap->rta_type == RTA_DST ? r.target : (rtap->rta_type == RTA_SRC ? r.src : r.via);
				addr.set(RTA_DATA(rtap), addrLen, 0);
				wecare = true;
				break;
			}
			case RTA_OIF:
				if (RTA_PAYLOAD(rtap) < sizeof(r.ifidx))
					return false;
				memcpy(&r.ifidx, RTA_DATA(rtap), sizeof(r.ifidx));
				wecare = true;
				break;
		}
	}
	if (rtl)
		return false;

	if (wecare) {
		Mutex::Lock rl(_routes_m);
		if (nlp->nlmsg_type == RTM_NEWROUTE)
			_routes[r.target].insert(r);
		else
			_routes[r.target].erase(r);
	}

#ifdef ZT_NETLINK_TRACE
	char dsts[64], gws[64], srcs[64];
	fprintf(stderr, "Route %s: dst %s/%u gw %s src %s if %d\n", nlp->nlmsg_type == RTM_NEWROUTE ? "Added" : "Deleted", r.target.toIpString(dsts), (unsigned int)rtp->rtm_dst_len, r.via.toIpString(gws), r.src.toIpString(srcs), r.ifidx);
#endif
	return true;
}

bool LinuxNetLink::_linkAdded(struct nlmsghdr* nlp)
{
	unsigned char mac_bin[6] = { 0 };
	unsigned int mtu = 0;
	char ifname[IFNAMSIZ] = { 0 };

	struct ifinfomsg* ifip = (struct ifinfomsg*)NLMSG_DATA(nlp);
	struct rtattr* rtap = (struct rtattr*)IFLA_RTA(ifip);
	int ifil = IFLA_PAYLOAD(nlp);

	for (; RTA_OK(rtap, ifil); rtap = RTA_NEXT(rtap, ifil)) {
		switch (rtap->rta_type) {
			case IFLA_ADDRESS:
				// Not all link types have an Ethernet address.
				if (RTA_PAYLOAD(rtap) >= sizeof(mac_bin))
					memcpy(mac_bin, RTA_DATA(rtap), sizeof(mac_bin));
				break;
			case IFLA_IFNAME:
				if (! RTA_PAYLOAD(rtap) || RTA_PAYLOAD(rtap) > sizeof(ifname) || ((const char*)RTA_DATA(rtap))[RTA_PAYLOAD(rtap) - 1])
					return false;
				memcpy(ifname, RTA_DATA(rtap), RTA_PAYLOAD(rtap));
				break;
			case IFLA_MTU:
				if (RTA_PAYLOAD(rtap) < sizeof(mtu))
					return false;
				memcpy(&mtu, RTA_DATA(rtap), sizeof(unsigned int));
				break;
		}
	}

	if (ifil || ! ifname[0])
		return false;

	{
		Mutex::Lock l(_if_m);
		struct iface_entry& entry = _interfaces[ifip->ifi_index];
		entry.index = ifip->ifi_index;
		memcpy(entry.ifacename, ifname, sizeof(ifname));
		snprintf(
			entry.mac,
			sizeof(entry.mac),
			"%.02x:%.02x:%.02x:%.02x:%.02x:%.02x",
			(unsigned int)mac_bin[0],
			(unsigned int)mac_bin[1],
			(unsigned int)mac_bin[2],
			(unsigned int)mac_bin[3],
			(unsigned int)mac_bin[4],
			(unsigned int)mac_bin[5]);
		memcpy(entry.mac_bin, mac_bin, 6);
		entry.mtu = mtu;
	}
	return true;
}

void LinuxNetLink::_linkDeleted(struct nlmsghdr* nlp)
{
	struct ifinfomsg* ifip = (struct ifinfomsg*)NLMSG_DATA(nlp);
	Mutex::Lock l(_if_m);
	_interfaces.erase(ifip->ifi_index);
}

void LinuxNetLink::_requestRoutes(int family)
{
	struct nl_route_req req = {};
	req.nl.nlmsg_len = NLMSG_LENGTH(sizeof(struct rtmsg));
	req.nl.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
	req.nl.nlmsg_type = RTM_GETROUTE;
	req.rt.rtm_family = family;
	req.rt.rtm_table = RT_TABLE_MAIN;

	// These dumps run only during construction, before the listener starts.
	// Don't leave a partial snapshot in the cache after a failed dump.
	if (! _request(req.nl)) {
		fprintf(stderr, "Error dumping RTNETLINK routes for family %d: %s\n", family, strerror(errno));
		for (auto it = _routes.begin(); it != _routes.end();) {
			if (it->first.ss_family == family || ! it->first)
				it = _routes.erase(it);
			else
				++it;
		}
	}
}

void LinuxNetLink::_requestInterfaceList()
{
	struct nl_if_req req = {};
	req.nl.nlmsg_len = NLMSG_LENGTH(sizeof(struct ifinfomsg));
	req.nl.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
	req.nl.nlmsg_type = RTM_GETLINK;
	req.ifa.ifi_family = AF_UNSPEC;

	if (! _request(req.nl)) {
		fprintf(stderr, "Error dumping RTNETLINK interfaces: %s\n", strerror(errno));
		_interfaces.clear();
	}
}

void LinuxNetLink::addRoute(const InetAddress& target, const InetAddress& via, const InetAddress& src, const char* ifaceName)
{
	if (! target)
		return;

#ifdef ZT_NETLINK_TRACE
	char tmp[64];
	char tmp2[64];
	char tmp3[64];
	fprintf(stderr, "Adding Route. target: %s via: %s src: %s iface: %s\n", target.toString(tmp), via.toString(tmp2), src.toString(tmp3), ifaceName);
#endif

	int rtl = sizeof(struct rtmsg);
	struct nl_route_req req;
	bzero(&req, sizeof(req));

	struct rtattr* rtap = (struct rtattr*)req.buf;
	rtap->rta_type = RTA_DST;
	if (target.isV4()) {
		rtap->rta_len = RTA_LENGTH(sizeof(struct in_addr));
		memcpy(RTA_DATA(rtap), &((struct sockaddr_in*)&target)->sin_addr, sizeof(struct in_addr));
	}
	else {
		rtap->rta_len = RTA_LENGTH(sizeof(struct in6_addr));
		memcpy(RTA_DATA(rtap), &((struct sockaddr_in6*)&target)->sin6_addr, sizeof(struct in6_addr));
	}
	rtl += rtap->rta_len;

	if (via) {
		/*
		 *  Setting a metric keeps zerotier routes from taking priority over physical
		 *  At best the computer would use zerotier through the router instead of the LAN.
		 *  At worst it stops working at all.
		 *
		 *  default via 192.168.82.1 dev eth0 proto dhcp src 192.168.82.169 metric 202
		 *  10.147.17.0/24 dev zt5u4uptmb proto kernel scope link src 10.147.17.94
		 *  192.168.82.0/24 dev eth0 proto dhcp scope link src 192.168.82.169 metric 202
		 *  192.168.82.0/24 via 10.147.17.1 dev zt5u4uptmb proto static metric 5000
		 *
		 */
		rtap = (struct rtattr*)(((char*)rtap) + rtap->rta_len);
		rtap->rta_type = RTA_PRIORITY;
		rtap->rta_len = RTA_LENGTH(sizeof(ZT_RTE_METRIC));
		memcpy(RTA_DATA(rtap), &ZT_RTE_METRIC, sizeof(ZT_RTE_METRIC));
		rtl += rtap->rta_len;

		rtap = (struct rtattr*)(((char*)rtap) + rtap->rta_len);
		rtap->rta_type = RTA_GATEWAY;
		if (via.isV4()) {
			rtap->rta_len = RTA_LENGTH(sizeof(struct in_addr));
			memcpy(RTA_DATA(rtap), &((struct sockaddr_in*)&via)->sin_addr, sizeof(struct in_addr));
		}
		else {
			rtap->rta_len = RTA_LENGTH(sizeof(struct in6_addr));
			memcpy(RTA_DATA(rtap), &((struct sockaddr_in6*)&via)->sin6_addr, sizeof(struct in6_addr));
		}
		rtl += rtap->rta_len;
	}
	else if (src) {
		rtap = (struct rtattr*)(((char*)rtap) + rtap->rta_len);
		rtap->rta_type = RTA_SRC;
		if (src.isV4()) {
			rtap->rta_len = RTA_LENGTH(sizeof(struct in_addr));
			memcpy(RTA_DATA(rtap), &((struct sockaddr_in*)&src)->sin_addr, sizeof(struct in_addr));
		}
		else {
			rtap->rta_len = RTA_LENGTH(sizeof(struct in6_addr));
			memcpy(RTA_DATA(rtap), &((struct sockaddr_in6*)&src)->sin6_addr, sizeof(struct in6_addr));
		}
		rtl += rtap->rta_len;
		req.rt.rtm_src_len = src.netmaskBits();
	}

	if (ifaceName != NULL) {
		const unsigned int interface_index = if_nametoindex(ifaceName);
		if (! interface_index)
			return;
		rtap = (struct rtattr*)(((char*)rtap) + rtap->rta_len);
		rtap->rta_type = RTA_OIF;
		rtap->rta_len = RTA_LENGTH(sizeof(interface_index));
		memcpy(RTA_DATA(rtap), &interface_index, sizeof(interface_index));
		rtl += rtap->rta_len;
	}

	req.nl.nlmsg_len = NLMSG_LENGTH(rtl);
	req.nl.nlmsg_flags = NLM_F_REQUEST | NLM_F_EXCL | NLM_F_CREATE | NLM_F_ACK;
	req.nl.nlmsg_type = RTM_NEWROUTE;
	req.nl.nlmsg_pid = 0;
	req.rt.rtm_family = target.ss_family;
	req.rt.rtm_table = RT_TABLE_MAIN;
	req.rt.rtm_protocol = RTPROT_STATIC;
	req.rt.rtm_scope = RT_SCOPE_UNIVERSE;
	req.rt.rtm_type = RTN_UNICAST;
	req.rt.rtm_dst_len = target.netmaskBits();
	req.rt.rtm_flags = 0;

	_request(req.nl);
}

void LinuxNetLink::delRoute(const InetAddress& target, const InetAddress& via, const InetAddress& src, const char* ifaceName)
{
	if (! target)
		return;

#ifdef ZT_NETLINK_TRACE
	char tmp[64];
	char tmp2[64];
	char tmp3[64];
	fprintf(stderr, "Removing Route. target: %s via: %s src: %s iface: %s\n", target.toString(tmp), via.toString(tmp2), src.toString(tmp3), ifaceName);
#endif

	int rtl = sizeof(struct rtmsg);
	struct nl_route_req req;
	bzero(&req, sizeof(req));

	struct rtattr* rtap = (struct rtattr*)req.buf;
	rtap->rta_type = RTA_DST;
	if (target.isV4()) {
		rtap->rta_len = RTA_LENGTH(sizeof(struct in_addr));
		memcpy(RTA_DATA(rtap), &((struct sockaddr_in*)&target)->sin_addr, sizeof(struct in_addr));
	}
	else {
		rtap->rta_len = RTA_LENGTH(sizeof(struct in6_addr));
		memcpy(RTA_DATA(rtap), &((struct sockaddr_in6*)&target)->sin6_addr, sizeof(struct in6_addr));
	}
	rtl += rtap->rta_len;

	if (via) {
		rtap = (struct rtattr*)(((char*)rtap) + rtap->rta_len);
		rtap->rta_type = RTA_GATEWAY;
		if (via.isV4()) {
			rtap->rta_len = RTA_LENGTH(sizeof(struct in_addr));
			memcpy(RTA_DATA(rtap), &((struct sockaddr_in*)&via)->sin_addr, sizeof(struct in_addr));
		}
		else {
			rtap->rta_len = RTA_LENGTH(sizeof(struct in6_addr));
			memcpy(RTA_DATA(rtap), &((struct sockaddr_in6*)&via)->sin6_addr, sizeof(struct in6_addr));
		}
		rtl += rtap->rta_len;
	}
	else if (src) {
		rtap = (struct rtattr*)(((char*)rtap) + rtap->rta_len);
		rtap->rta_type = RTA_SRC;
		if (src.isV4()) {
			rtap->rta_len = RTA_LENGTH(sizeof(struct in_addr));
			memcpy(RTA_DATA(rtap), &((struct sockaddr_in*)&src)->sin_addr, sizeof(struct in_addr));
		}
		else {
			rtap->rta_len = RTA_LENGTH(sizeof(struct in6_addr));
			memcpy(RTA_DATA(rtap), &((struct sockaddr_in6*)&src)->sin6_addr, sizeof(struct in6_addr));
		}
		rtl += rtap->rta_len;
		req.rt.rtm_src_len = src.netmaskBits();
	}

	if (ifaceName != NULL) {
		const unsigned int interface_index = if_nametoindex(ifaceName);
		if (! interface_index)
			return;
		rtap = (struct rtattr*)(((char*)rtap) + rtap->rta_len);
		rtap->rta_type = RTA_OIF;
		rtap->rta_len = RTA_LENGTH(sizeof(interface_index));
		memcpy(RTA_DATA(rtap), &interface_index, sizeof(interface_index));
		rtl += rtap->rta_len;
	}

	req.nl.nlmsg_len = NLMSG_LENGTH(rtl);
	req.nl.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
	req.nl.nlmsg_type = RTM_DELROUTE;
	req.nl.nlmsg_pid = 0;
	req.rt.rtm_family = target.ss_family;
	req.rt.rtm_table = RT_TABLE_MAIN;
	req.rt.rtm_protocol = RTPROT_STATIC;
	req.rt.rtm_scope = RT_SCOPE_UNIVERSE;
	req.rt.rtm_type = RTN_UNICAST;
	req.rt.rtm_dst_len = target.netmaskBits();
	req.rt.rtm_flags = 0;

	_request(req.nl);
}

bool LinuxNetLink::addAddress(const InetAddress& addr, const char* iface)
{
	return _changeAddress(addr, iface, true);
}

bool LinuxNetLink::removeAddress(const InetAddress& addr, const char* iface)
{
	return _changeAddress(addr, iface, false);
}

bool LinuxNetLink::_changeAddress(const InetAddress& addr, const char* iface, bool add)
{
	if (! iface || ! *iface || strnlen(iface, IFNAMSIZ) == IFNAMSIZ || ! addr.netmaskBitsValid()) {
		errno = EINVAL;
		return false;
	}

	// The asynchronous link cache can lag creation, rename or deletion.
	const unsigned int interface_index = if_nametoindex(iface);
	if (! interface_index)
		return false;

#ifdef ZT_NETLINK_TRACE
	char tmp[128];
	fprintf(stderr, "%s IP address %s on interface %s\n", add ? "Adding" : "Removing", addr.toString(tmp), iface);
#endif

	int rtl = sizeof(struct ifaddrmsg);
	struct nl_adr_req req;
	bzero(&req, sizeof(struct nl_adr_req));

	struct rtattr* rtap = (struct rtattr*)req.buf;
	if (addr.isV4()) {
		struct sockaddr_in* addr_v4 = (struct sockaddr_in*)&addr;
		rtap->rta_type = IFA_ADDRESS;
		rtap->rta_len = RTA_LENGTH(sizeof(struct in_addr));
		memcpy(RTA_DATA(rtap), &addr_v4->sin_addr, sizeof(struct in_addr));
		rtl += rtap->rta_len;

		rtap = (struct rtattr*)(((char*)rtap) + rtap->rta_len);
		rtap->rta_type = IFA_LOCAL;
		rtap->rta_len = RTA_LENGTH(sizeof(struct in_addr));
		memcpy(RTA_DATA(rtap), &addr_v4->sin_addr, sizeof(struct in_addr));
		rtl += rtap->rta_len;

		InetAddress broadcast = addr.broadcast();
		if (broadcast) {
			rtap = (struct rtattr*)(((char*)rtap) + rtap->rta_len);
			struct sockaddr_in* bcast = (struct sockaddr_in*)&broadcast;
			rtap->rta_type = IFA_BROADCAST;
			rtap->rta_len = RTA_LENGTH(sizeof(struct in_addr));
			memcpy(RTA_DATA(rtap), &bcast->sin_addr, sizeof(struct in_addr));
			rtl += rtap->rta_len;
		}
	}
	else {	 // V6
		rtap->rta_type = IFA_ADDRESS;
		struct sockaddr_in6* addr_v6 = (struct sockaddr_in6*)&addr;
		rtap->rta_len = RTA_LENGTH(sizeof(struct in6_addr));
		memcpy(RTA_DATA(rtap), &addr_v6->sin6_addr, sizeof(struct in6_addr));
		rtl += rtap->rta_len;
	}

	rtap = (struct rtattr*)(((char*)rtap) + rtap->rta_len);
	rtap->rta_type = IFA_LABEL;
	rtap->rta_len = RTA_LENGTH(strlen(iface) + 1);
	memcpy(RTA_DATA(rtap), iface, strlen(iface) + 1);
	rtl += RTA_ALIGN(rtap->rta_len);

	req.nl.nlmsg_len = NLMSG_LENGTH(rtl);
	req.nl.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK | (add ? NLM_F_CREATE | NLM_F_EXCL : 0);
	req.nl.nlmsg_type = add ? RTM_NEWADDR : RTM_DELADDR;
	req.ifa.ifa_family = addr.ss_family;
	req.ifa.ifa_prefixlen = addr.port();
	req.ifa.ifa_flags = IFA_F_PERMANENT;
	req.ifa.ifa_scope = 0;
	req.ifa.ifa_index = interface_index;

	return _request(req.nl);
}

bool LinuxNetLink::routeIsSet(const InetAddress& target, const InetAddress& via, const InetAddress& src, const char* ifname)
{
	Mutex::Lock rl(_routes_m);
	const std::set<LinuxNetLink::Route>& rs = _routes[target];
	for (std::set<LinuxNetLink::Route>::const_iterator ri(rs.begin()); ri != rs.end(); ++ri) {
		if ((ri->via == via) && (ri->src == src)) {
			if (ifname) {
				Mutex::Lock ifl(_if_m);
				const iface_entry* ife = _interfaces.get(ri->ifidx);
				if ((ife) && (! strncmp(ife->ifacename, ifname, IFNAMSIZ)))
					return true;
			}
			else {
				return true;
			}
		}
	}
	return false;
}

}	// namespace ZeroTier

#endif
