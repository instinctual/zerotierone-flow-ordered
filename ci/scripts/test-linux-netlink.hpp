/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#ifndef ZT_TEST_LINUX_NETLINK_HPP
#define ZT_TEST_LINUX_NETLINK_HPP

#include "../../osdep/LinuxNetLink.hpp"

namespace ZeroTier {

// Feed synthetic datagrams to the production parser without opening a socket
// or referencing LinuxNetLink::getInstance().
inline bool testLinuxNetLink()
{
	using LinuxNetLinkDetail::parseMessages;
	struct sockaddr_nl peer = {};
	peer.nl_family = AF_NETLINK;
	struct nlmsghdr request = { NLMSG_LENGTH(sizeof(struct ifinfomsg)), RTM_GETLINK, NLM_F_REQUEST | NLM_F_DUMP, 42, 0 };
	int seen = 0;
	const auto count = [&](struct nlmsghdr*) {
		++seen;
		return true;
	};
	const auto parse = [&](struct nlmsghdr& msg, unsigned int len) { return parseMessages(&msg, len, peer, &request, count); };

	struct Link {
		struct nlmsghdr nl;
		struct ifinfomsg info;
	} links[2] = {};
	links[0].nl = links[1].nl = { sizeof(Link), RTM_NEWLINK, NLM_F_MULTI, 42, 0 };
	struct {
		Link link;
		struct nlmsghdr done;
		int status;
	} last = { links[0], { NLMSG_LENGTH(sizeof(int)), NLMSG_DONE, NLM_F_MULTI, 42, 0 }, 0 };
	if (parse(links[0].nl, sizeof(links)) != 0 || seen != 2 || parse(last.link.nl, sizeof(last)) != 1 || seen != 3)
		return false;
	++last.done.nlmsg_seq;
	if (parse(last.done, last.done.nlmsg_len) != 0)
		return false;
	--last.done.nlmsg_seq;
	last.status = -EINTR;
	if (parse(last.done, last.done.nlmsg_len) != -EINTR)
		return false;
	links[0].nl.nlmsg_flags |= NLM_F_DUMP_INTR;
	if (parse(links[0].nl, sizeof(Link)) != -EINTR || parse(links[1].nl, sizeof(Link) - 1) != -EBADMSG)
		return false;
	links[0].nl = { NLMSG_HDRLEN, RTM_NEWLINK, 0, 42, 0 };
	if (parse(links[0].nl, NLMSG_HDRLEN) != -EBADMSG || seen != 3)
		return false;

	// A notification can have the right sequence but cannot confirm a change.
	request = { NLMSG_LENGTH(sizeof(struct ifaddrmsg)), RTM_NEWADDR, NLM_F_REQUEST | NLM_F_ACK, 42, 0 };
	peer.nl_groups = RTMGRP_LINK;
	if (parse(links[1].nl, sizeof(Link)) != 0 || seen != 3 || parseMessages(&links[1].nl, sizeof(Link), peer, nullptr, count) != 1 || seen != 4)
		return false;
	peer.nl_groups = 0;
	struct {
		struct nlmsghdr nl;
		struct nlmsgerr ack;
	} reply = { { NLMSG_LENGTH(sizeof(struct nlmsgerr)), NLMSG_ERROR, 0, 42, 0 }, { 0, request } };
	const auto ack = [&]() { return parse(reply.nl, sizeof(reply)); };
	peer.nl_pid = 123;
	if (ack() != 0)
		return false;
	peer.nl_pid = 0;
	if (ack() != 1)
		return false;
	reply.ack.error = -EEXIST;
	if (ack() != -EEXIST)
		return false;
	reply.ack.msg.nlmsg_type = RTM_DELADDR;
	if (ack() != 0)
		return false;
	request.nlmsg_type = RTM_DELADDR;
	reply.ack.error = -EADDRNOTAVAIL;
	if (ack() != -EADDRNOTAVAIL)
		return false;
	reply.nl.nlmsg_len = NLMSG_HDRLEN;
	return ack() == -EBADMSG && seen == 4;
}

}	// namespace ZeroTier

#endif
