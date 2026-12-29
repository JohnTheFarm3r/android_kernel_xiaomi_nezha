// SPDX-License-Identifier: GPL-2.0-only

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/icmp.h>
#include <linux/if.h>
#include <linux/ip.h>
#include <linux/module.h>
#include <linux/netfilter.h>
#include <linux/netfilter_ipv4.h>
#include <linux/skbuff.h>
#include <net/genetlink.h>
#include <net/net_namespace.h>
#include <net/rtnetlink.h>

/*
 * Reports ICMP destination unreachable packets sent on Wi-Fi to userspace.
 * A client subscribes to the "events" group and sends ICMP_UNREACH_CMD_OPEN
 * to install the hook.
 */
enum {
	ICMP_UNREACH_ATTR_UNSPEC,
	ICMP_UNREACH_ATTR_PORT,
	ICMP_UNREACH_ATTR_ADDR,
	ICMP_UNREACH_ATTR_IFNAME,
	__ICMP_UNREACH_ATTR_MAX,
};
#define ICMP_UNREACH_ATTR_MAX (__ICMP_UNREACH_ATTR_MAX - 1)

enum {
	ICMP_UNREACH_CMD_UNSPEC,
	ICMP_UNREACH_CMD_OPEN,
	ICMP_UNREACH_CMD_CLOSE,
	ICMP_UNREACH_CMD_EVENT,
	__ICMP_UNREACH_CMD_MAX,
};

static bool hook_registered;
static struct genl_family icmp_unreach_family;

static void icmp_unreach_notify(u16 port, const char *addr, const char *ifname)
{
	struct sk_buff *skb;
	void *hdr;
	int ret;

	skb = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_ATOMIC);
	if (!skb)
		return;

	hdr = genlmsg_put(skb, 0, 0, &icmp_unreach_family, 0, ICMP_UNREACH_CMD_EVENT);
	if (!hdr)
		goto free;

	if (nla_put_u16(skb, ICMP_UNREACH_ATTR_PORT, port) ||
	    nla_put(skb, ICMP_UNREACH_ATTR_ADDR, strlen(addr), addr) ||
	    nla_put(skb, ICMP_UNREACH_ATTR_IFNAME, strlen(ifname), ifname))
		goto free;

	genlmsg_end(skb, hdr);
	ret = genlmsg_multicast(&icmp_unreach_family, skb, 0, 0, GFP_ATOMIC);
	if (ret < 0 && ret != -ESRCH)
		pr_err_ratelimited("failed to send genl msg: %d\n", ret);
	return;

free:
	nlmsg_free(skb);
}

static unsigned int icmp_unreach_hook(void *priv, struct sk_buff *skb,
				      const struct nf_hook_state *state)
{
	const struct icmphdr *icmph;
	struct icmphdr _icmph;
	__be16 _port;
	const __be16 *port;
	unsigned int offset;
	char addr[16];

	if (!skb || !skb->dev)
		return NF_ACCEPT;
	if (strcmp(skb->dev->name, "wlan0") && strcmp(skb->dev->name, "wlan1"))
		return NF_ACCEPT;
	if (ip_hdr(skb)->protocol != IPPROTO_ICMP)
		return NF_ACCEPT;

	offset = skb_transport_offset(skb);
	icmph = skb_header_pointer(skb, offset, sizeof(_icmph), &_icmph);
	if (!icmph || icmph->type != ICMP_DEST_UNREACH)
		return NF_ACCEPT;

	/* Destination port of the returned packet, after the ICMP header and a 20 byte IP header */
	port = skb_header_pointer(skb, offset + sizeof(struct icmphdr) + sizeof(struct iphdr) + 2,
				  sizeof(_port), &_port);
	if (!port)
		return NF_ACCEPT;

	snprintf(addr, sizeof(addr), "%pI4", &ip_hdr(skb)->saddr);
	icmp_unreach_notify(ntohs(*port), addr, skb->dev->name);

	return NF_ACCEPT;
}

static const struct nf_hook_ops icmp_unreach_ops = {
	.hook = icmp_unreach_hook,
	.pf = NFPROTO_IPV4,
	.hooknum = NF_INET_POST_ROUTING,
	.priority = NF_IP_PRI_FIRST,
};

static int icmp_unreach_open(struct sk_buff *skb, struct genl_info *info)
{
	if (!hook_registered && !nf_register_net_hooks(&init_net, &icmp_unreach_ops, 1))
		hook_registered = true;

	return 0;
}

static int icmp_unreach_close(struct sk_buff *skb, struct genl_info *info)
{
	if (hook_registered) {
		nf_unregister_net_hooks(&init_net, &icmp_unreach_ops, 1);
		hook_registered = false;
	}

	return 0;
}

static const struct nla_policy icmp_unreach_policy[ICMP_UNREACH_ATTR_MAX + 1] = {
	[ICMP_UNREACH_ATTR_PORT] = { .type = NLA_U16 },
	[ICMP_UNREACH_ATTR_ADDR] = { .len = 16 },
	[ICMP_UNREACH_ATTR_IFNAME] = { .len = IFNAMSIZ },
};

static const struct genl_ops icmp_unreach_genl_ops[] = {
	{
		.cmd = ICMP_UNREACH_CMD_OPEN,
		.validate = GENL_DONT_VALIDATE_STRICT | GENL_DONT_VALIDATE_DUMP,
		.flags = GENL_ADMIN_PERM,
		.doit = icmp_unreach_open,
	},
	{
		.cmd = ICMP_UNREACH_CMD_CLOSE,
		.validate = GENL_DONT_VALIDATE_STRICT | GENL_DONT_VALIDATE_DUMP,
		.flags = GENL_ADMIN_PERM,
		.doit = icmp_unreach_close,
	},
};

static const struct genl_multicast_group icmp_unreach_mcgrps[] = {
	{ .name = "events" },
};

static struct genl_family icmp_unreach_family __ro_after_init = {
	.name = "icmp_unreach",
	.version = 1,
	.maxattr = ICMP_UNREACH_ATTR_MAX,
	.policy = icmp_unreach_policy,
	.ops = icmp_unreach_genl_ops,
	.n_ops = ARRAY_SIZE(icmp_unreach_genl_ops),
	.resv_start_op = __ICMP_UNREACH_CMD_MAX,
	.mcgrps = icmp_unreach_mcgrps,
	.n_mcgrps = ARRAY_SIZE(icmp_unreach_mcgrps),
	.module = THIS_MODULE,
};

static int __init miicmpfilter_init(void)
{
	int ret;

	ret = genl_register_family(&icmp_unreach_family);
	if (ret)
		pr_err("failed to register genl family: %d\n", ret);

	return ret;
}

static void __exit miicmpfilter_exit(void)
{
	genl_unregister_family(&icmp_unreach_family);
	if (hook_registered)
		nf_unregister_net_hooks(&init_net, &icmp_unreach_ops, 1);
}

module_init(miicmpfilter_init);
module_exit(miicmpfilter_exit);

MODULE_AUTHOR("Deshou Lin <lindeshou@xiaomi.com>");
MODULE_DESCRIPTION("Report ICMP destination unreachable packets on Wi-Fi");
MODULE_VERSION("1.0");
MODULE_LICENSE("GPL");
MODULE_ALIAS_RTNL_LINK("miicmpfilter");
