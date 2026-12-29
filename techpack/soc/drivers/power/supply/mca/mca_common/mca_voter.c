// SPDX-License-Identifier: GPL-2.0-only
/*
 * Vote arbitration for the mca charging modules: each votable elects one
 * result from the votes of its clients and passes it to a callback.
 */
#include <linux/debugfs.h>
#include <linux/err.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_voter.h>

#define MCA_LOG_TAG "mca_voter"

#define DEBUG_FORCE_CLIENT "DEBUG_FORCE_CLIENT"

#define MCA_VOTER_MAX_CLIENTS		32
#define MCA_VOTER_OVERRIDE_CLIENT_LEN	50

struct mca_client_vote {
	bool enabled;
	int value;
};

struct mca_votable {
	const char *name;
	char override_client[MCA_VOTER_OVERRIDE_CLIENT_LEN];
	struct list_head list;
	struct mca_client_vote votes[MCA_VOTER_MAX_CLIENTS];
	int num_clients;
	int type;
	int effective_client_id;
	int effective_result;
	int override_result;
	/* protects the votes, the results and the debugfs force state */
	struct mutex vote_lock;
	void *data;
	int (*callback)(struct mca_votable *votable, void *data, int effective_result,
			const char *effective_client);
	char *client_strs[MCA_VOTER_MAX_CLIENTS];
	bool voted_on;
	struct dentry *root;
	struct dentry *status_ent;
	u32 force_val;
	bool force_active;
	struct dentry *force_active_ent;
	int default_result;
};

static_assert(offsetof(struct mca_votable, override_client) == 0x8);
static_assert(offsetof(struct mca_votable, list) == 0x40);
static_assert(offsetof(struct mca_votable, votes) == 0x50);
static_assert(offsetof(struct mca_votable, num_clients) == 0x150);
static_assert(offsetof(struct mca_votable, type) == 0x154);
static_assert(offsetof(struct mca_votable, effective_client_id) == 0x158);
static_assert(offsetof(struct mca_votable, effective_result) == 0x15c);
static_assert(offsetof(struct mca_votable, override_result) == 0x160);
static_assert(offsetof(struct mca_votable, vote_lock) == 0x168);
static_assert(offsetof(struct mca_votable, data) == 0x198);
static_assert(offsetof(struct mca_votable, callback) == 0x1a0);
static_assert(offsetof(struct mca_votable, client_strs) == 0x1a8);
static_assert(offsetof(struct mca_votable, voted_on) == 0x2a8);
static_assert(offsetof(struct mca_votable, root) == 0x2b0);
static_assert(offsetof(struct mca_votable, status_ent) == 0x2b8);
static_assert(offsetof(struct mca_votable, force_val) == 0x2c0);
static_assert(offsetof(struct mca_votable, force_active) == 0x2c4);
static_assert(offsetof(struct mca_votable, force_active_ent) == 0x2c8);
static_assert(offsetof(struct mca_votable, default_result) == 0x2d0);
static_assert(sizeof(struct mca_votable) == 0x2d8);

static DEFINE_SPINLOCK(votable_list_slock);
static LIST_HEAD(votable_list);

static struct dentry *debug_root;

static const char * const votable_type_strs[MCA_NUM_VOTABLE_TYPES] = {
	"Min",
	"Max",
	"Set_Or",
	"Set_And",
};

void mca_lock_votable(struct mca_votable *votable)
{
	mutex_lock(&votable->vote_lock);
}
EXPORT_SYMBOL(mca_lock_votable);

void mca_unlock_votable(struct mca_votable *votable)
{
	mutex_unlock(&votable->vote_lock);
}
EXPORT_SYMBOL(mca_unlock_votable);

bool mca_is_override_vote_enabled_locked(struct mca_votable *votable)
{
	if (!votable)
		return false;

	return votable->override_result != -EINVAL;
}
EXPORT_SYMBOL(mca_is_override_vote_enabled_locked);

bool mca_is_override_vote_enabled(struct mca_votable *votable)
{
	bool enabled;

	if (!votable)
		return false;

	mca_lock_votable(votable);
	enabled = mca_is_override_vote_enabled_locked(votable);
	mca_unlock_votable(votable);

	return enabled;
}
EXPORT_SYMBOL(mca_is_override_vote_enabled);

/* Returns the slot of the client, a free slot gets the client name. */
static int mca_get_client_id(struct mca_votable *votable, const char *client_str)
{
	int i;

	for (i = 0; i < votable->num_clients; i++) {
		if (votable->client_strs[i] && !strcmp(votable->client_strs[i], client_str))
			return i;
	}

	for (i = 0; i < votable->num_clients; i++) {
		if (!votable->client_strs[i]) {
			votable->client_strs[i] = kstrdup(client_str, GFP_KERNEL);
			if (!votable->client_strs[i])
				return -ENOMEM;
			return i;
		}
	}

	return -EINVAL;
}

static char *mca_get_client_str(struct mca_votable *votable, int client_id)
{
	if (client_id == -EINVAL)
		return NULL;

	return votable->client_strs[client_id];
}

bool mca_is_client_vote_enabled_locked(struct mca_votable *votable, const char *client_str)
{
	int client_id;

	if (!votable || !client_str)
		return false;

	client_id = mca_get_client_id(votable, client_str);
	if (client_id < 0)
		return false;

	return votable->votes[client_id].enabled;
}
EXPORT_SYMBOL(mca_is_client_vote_enabled_locked);

bool mca_is_client_vote_enabled(struct mca_votable *votable, const char *client_str)
{
	bool enabled;

	if (!votable || !client_str)
		return false;

	mca_lock_votable(votable);
	enabled = mca_is_client_vote_enabled_locked(votable, client_str);
	mca_unlock_votable(votable);

	return enabled;
}
EXPORT_SYMBOL(mca_is_client_vote_enabled);

int mca_get_client_vote_locked(struct mca_votable *votable, const char *client_str)
{
	int client_id;

	if (!votable || !client_str)
		return -EINVAL;

	client_id = mca_get_client_id(votable, client_str);
	if (client_id < 0)
		return -EINVAL;

	/* a Set_Or vote keeps its value while disabled */
	if (votable->type != MCA_VOTE_SET_OR && !votable->votes[client_id].enabled)
		return -EINVAL;

	return votable->votes[client_id].value;
}
EXPORT_SYMBOL(mca_get_client_vote_locked);

int mca_get_client_vote(struct mca_votable *votable, const char *client_str)
{
	int value;

	if (!votable || !client_str)
		return -EINVAL;

	mca_lock_votable(votable);
	value = mca_get_client_vote_locked(votable, client_str);
	mca_unlock_votable(votable);

	return value;
}
EXPORT_SYMBOL(mca_get_client_vote);

int mca_get_effective_result_locked(struct mca_votable *votable)
{
	if (!votable)
		return -EINVAL;

	if (votable->force_active)
		return votable->force_val;

	if (votable->override_result != -EINVAL)
		return votable->override_result;

	if (votable->effective_result != -EINVAL)
		return votable->effective_result;

	return votable->default_result;
}
EXPORT_SYMBOL(mca_get_effective_result_locked);

int mca_get_effective_result(struct mca_votable *votable)
{
	int value;

	if (!votable)
		return -EINVAL;

	mca_lock_votable(votable);
	value = mca_get_effective_result_locked(votable);
	mca_unlock_votable(votable);

	return value;
}
EXPORT_SYMBOL(mca_get_effective_result);

const char *mca_get_effective_client_locked(struct mca_votable *votable)
{
	if (!votable)
		return NULL;

	if (votable->force_active)
		return DEBUG_FORCE_CLIENT;

	if (votable->override_result != -EINVAL)
		return votable->override_client;

	return mca_get_client_str(votable, votable->effective_client_id);
}
EXPORT_SYMBOL(mca_get_effective_client_locked);

const char *mca_get_effective_client(struct mca_votable *votable)
{
	const char *client_str;

	if (!votable)
		return NULL;

	mca_lock_votable(votable);
	client_str = mca_get_effective_client_locked(votable);
	mca_unlock_votable(votable);

	return client_str;
}
EXPORT_SYMBOL(mca_get_effective_client);

/* The lowest enabled value wins, the lower client index on a tie. */
static void mca_vote_min(struct mca_votable *votable, int *eff_res, int *eff_id)
{
	int i;

	*eff_res = INT_MAX;
	*eff_id = -EINVAL;
	for (i = 0; i < votable->num_clients && votable->client_strs[i]; i++) {
		if (votable->votes[i].enabled && *eff_res > votable->votes[i].value) {
			*eff_res = votable->votes[i].value;
			*eff_id = i;
		}
	}
}

/* The highest enabled value wins, the lower client index on a tie. */
static void mca_vote_max(struct mca_votable *votable, int *eff_res, int *eff_id)
{
	int i;

	*eff_res = INT_MIN;
	*eff_id = -EINVAL;
	for (i = 0; i < votable->num_clients && votable->client_strs[i]; i++) {
		if (votable->votes[i].enabled && *eff_res < votable->votes[i].value) {
			*eff_res = votable->votes[i].value;
			*eff_id = i;
		}
	}
}

/*
 * The first enabled non-zero value wins, else 0. The effective client is the
 * one that voted last.
 */
static void mca_vote_set_or(struct mca_votable *votable, int client_id, int *eff_res,
			    int *eff_id)
{
	int i;

	*eff_res = 0;
	*eff_id = -EINVAL;
	for (i = 0; i < votable->num_clients && votable->client_strs[i]; i++) {
		if (!votable->votes[i].enabled)
			continue;

		*eff_id = client_id;
		if (votable->votes[i].value) {
			*eff_res = votable->votes[i].value;
			break;
		}
	}
}

/*
 * The first enabled zero value wins, else the value of the last enabled client.
 * The effective client is the one that voted last.
 */
static void mca_vote_set_and(struct mca_votable *votable, int client_id, int *eff_res,
			     int *eff_id)
{
	int i;

	*eff_res = 0;
	*eff_id = -EINVAL;
	for (i = 0; i < votable->num_clients && votable->client_strs[i]; i++) {
		if (!votable->votes[i].enabled)
			continue;

		*eff_res = votable->votes[i].value;
		*eff_id = client_id;
		if (!*eff_res)
			break;
	}
}

static const char *mca_vote_log_tabs(int len)
{
	if (len < 2)
		return "\t\t\t\t\t\t";
	if (len < 6)
		return "\t\t\t\t\t";
	if (len < 10)
		return "\t\t\t\t";
	if (len < 14)
		return "\t\t\t";
	if (len < 18)
		return "\t\t";
	if (len < 22)
		return "\t";
	return "";
}

int mca_vote(struct mca_votable *votable, const char *client_str, bool enabled, int val)
{
	int effective_id, effective_result;
	bool similar_vote = false;
	int client_id, len, i;
	int rc = 0;

	if (!votable || !client_str)
		return -EINVAL;

	mca_lock_votable(votable);

	client_id = mca_get_client_id(votable, client_str);
	if (client_id < 0) {
		mca_log_err("can not find client id %s\n", client_str);
		rc = client_id;
		goto out;
	}

	if (votable->votes[client_id].enabled == enabled &&
	    votable->votes[client_id].value == val) {
		mca_log_debug("%s: %s,%d same vote %s of val=%d\n", votable->name, client_str,
			      client_id, enabled ? "on" : "off", val);
		similar_vote = true;
	}

	votable->votes[client_id].enabled = enabled;
	votable->votes[client_id].value = val;

	if (similar_vote && votable->voted_on) {
		mca_log_debug("%s: %s,%d Ignoring similar vote %s of val=%d\n", votable->name,
			      client_str, client_id, enabled ? "on" : "off", val);
		goto out;
	}

	switch (votable->type) {
	case MCA_VOTE_MIN:
		mca_vote_min(votable, &effective_result, &effective_id);
		break;
	case MCA_VOTE_MAX:
		mca_vote_max(votable, &effective_result, &effective_id);
		break;
	case MCA_VOTE_SET_OR:
		mca_vote_set_or(votable, client_id, &effective_result, &effective_id);
		break;
	case MCA_VOTE_SET_AND:
		mca_vote_set_and(votable, client_id, &effective_result, &effective_id);
		break;
	default:
		rc = -EINVAL;
		goto out;
	}

	if (effective_id == -EINVAL)
		effective_result = votable->default_result;

	if (!votable->voted_on || effective_result != votable->effective_result ||
	    effective_id != votable->effective_client_id) {
		votable->effective_client_id = effective_id;
		votable->effective_result = effective_result;
		if (votable->callback && !votable->force_active &&
		    votable->override_result == -EINVAL) {
			rc = votable->callback(votable, votable->data, effective_result,
					       mca_get_client_str(votable, effective_id));
			if (rc)
				mca_log_err("callback failed with rc=%d\n", rc);
		}
	}

	mca_log_info("%s: %s,%d voting %s of val=%d, effective vote is %d voted by %s,%d\n",
		     votable->name, client_str, client_id, enabled ? "on" : "off", val,
		     votable->effective_result,
		     mca_get_client_str(votable, votable->effective_client_id),
		     votable->effective_client_id);

	mca_log_info("%s VOTER:\n", votable->name);
	mca_log_info("\t\t\t\t\tclient\t\t\t\t\t\tenable\t\tvalue");
	for (i = 0; i < votable->num_clients && votable->client_strs[i]; i++) {
		/* two digit indexes take one more column */
		len = strlen(votable->client_strs[i]) + (i > 9 ? 1 : 0);
		mca_log_info("\t\t\t\t\t%d.%s%s\t%d\t\t\t%d\n", i, votable->client_strs[i],
			     mca_vote_log_tabs(len), votable->votes[i].enabled,
			     votable->votes[i].value);
	}

	votable->voted_on = true;
out:
	mca_unlock_votable(votable);
	return rc;
}
EXPORT_SYMBOL(mca_vote);

int mca_vote_override(struct mca_votable *votable, const char *override_client, bool enabled,
		      int val)
{
	int rc = 0;

	if (!votable || !override_client)
		return -EINVAL;

	mca_lock_votable(votable);

	if (votable->force_active) {
		votable->override_result = enabled ? val : -EINVAL;
		goto out;
	}

	if (enabled) {
		if (votable->callback) {
			rc = votable->callback(votable, votable->data, val, override_client);
			if (rc)
				goto out;
		}
		strscpy(votable->override_client, override_client,
			sizeof(votable->override_client));
		votable->override_client[sizeof(votable->override_client) - 1] = '\0';
		votable->override_result = val;
		mca_log_err("ovrried vote %d", votable->override_result);
	} else {
		if (votable->callback)
			rc = votable->callback(votable, votable->data,
					       votable->effective_result,
					       mca_get_client_str(votable,
								  votable->effective_client_id));
		votable->override_result = -EINVAL;
		mca_log_err("cleared ovrried vote %d", votable->override_result);
	}

out:
	mca_unlock_votable(votable);
	return rc;
}
EXPORT_SYMBOL(mca_vote_override);

int mca_rerun_election(struct mca_votable *votable)
{
	int effective_result;
	int rc = 0;

	if (!votable)
		return -EINVAL;

	mca_lock_votable(votable);
	effective_result = mca_get_effective_result_locked(votable);
	if (votable->callback)
		rc = votable->callback(votable, votable->data, effective_result,
				       mca_get_client_str(votable, votable->effective_client_id));
	mca_unlock_votable(votable);

	return rc;
}
EXPORT_SYMBOL(mca_rerun_election);

struct mca_votable *mca_find_votable(const char *name)
{
	struct mca_votable *v;
	unsigned long flags;
	bool found = false;

	if (!name)
		return NULL;

	spin_lock_irqsave(&votable_list_slock, flags);
	list_for_each_entry(v, &votable_list, list) {
		if (!strcmp(v->name, name)) {
			found = true;
			break;
		}
	}
	spin_unlock_irqrestore(&votable_list_slock, flags);

	return found ? v : NULL;
}
EXPORT_SYMBOL(mca_find_votable);

static int mca_force_active_get(void *data, u64 *val)
{
	struct mca_votable *votable = data;

	*val = votable->force_active;

	return 0;
}

static int mca_force_active_set(void *data, u64 val)
{
	struct mca_votable *votable = data;
	int effective_result;
	const char *client;
	int rc = 0;

	mca_lock_votable(votable);
	votable->force_active = !!val;

	if (!votable->callback)
		goto out;

	if (votable->force_active) {
		rc = votable->callback(votable, votable->data, votable->force_val,
				       DEBUG_FORCE_CLIENT);
	} else {
		if (votable->override_result != -EINVAL) {
			effective_result = votable->override_result;
			client = votable->override_client;
		} else {
			effective_result = votable->effective_result;
			client = mca_get_effective_client_locked(votable);
		}
		rc = votable->callback(votable, votable->data, effective_result, client);
	}
out:
	mca_unlock_votable(votable);
	return rc;
}
DEFINE_DEBUGFS_ATTRIBUTE(mca_votable_force_ops, mca_force_active_get, mca_force_active_set,
			 "%lld\n");

static int mca_show_votable_clients(struct seq_file *m, void *data)
{
	struct mca_votable *votable = m->private;
	const char *effective_client_str;
	const char *type_str;
	int i;

	mca_lock_votable(votable);

	for (i = 0; i < votable->num_clients; i++) {
		if (votable->client_strs[i])
			seq_printf(m, "%s: %s:\t\t\ten=%d v=%d\n", votable->name,
				   votable->client_strs[i], votable->votes[i].enabled,
				   votable->votes[i].value);
	}

	if (votable->type < 0 || votable->type >= MCA_NUM_VOTABLE_TYPES)
		type_str = "Unkonwn";
	else
		type_str = votable_type_strs[votable->type];

	effective_client_str = mca_get_effective_client_locked(votable);
	seq_printf(m, "%s: effective=%s type=%s v=%d\n", votable->name,
		   effective_client_str ? effective_client_str : "none", type_str,
		   mca_get_effective_result_locked(votable));

	mca_unlock_votable(votable);

	return 0;
}

static int mca_votable_status_open(struct inode *inode, struct file *file)
{
	struct mca_votable *votable = inode->i_private;

	return single_open(file, mca_show_votable_clients, votable);
}

static const struct file_operations mca_votable_status_ops = {
	.owner = THIS_MODULE,
	.open = mca_votable_status_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

struct mca_votable *mca_create_votable(const char *name, int votable_type,
				       int (*callback)(struct mca_votable *votable, void *data,
						       int effective_result,
						       const char *effective_client),
				       int default_value, void *data)
{
	struct mca_votable *votable;
	unsigned long flags;

	if (!name)
		return ERR_PTR(-EINVAL);

	votable = mca_find_votable(name);
	if (votable)
		return votable;

	if (!debug_root) {
		debug_root = debugfs_create_dir("business-votable", NULL);
		if (!debug_root) {
			mca_log_err("Couldn't create debug dir\n");
			return ERR_PTR(-ENOMEM);
		}
	}

	if (votable_type >= MCA_NUM_VOTABLE_TYPES) {
		mca_log_err("Invalid votable_type specified for voter\n");
		return ERR_PTR(-EINVAL);
	}

	votable = kzalloc(sizeof(*votable), GFP_KERNEL);
	if (!votable)
		return ERR_PTR(-ENOMEM);

	votable->name = kstrdup(name, GFP_KERNEL);
	if (!votable->name) {
		kfree(votable);
		return ERR_PTR(-ENOMEM);
	}

	votable->num_clients = MCA_VOTER_MAX_CLIENTS;
	votable->callback = callback;
	votable->type = votable_type;
	votable->data = data;
	votable->override_result = -EINVAL;
	mutex_init(&votable->vote_lock);

	/* a Set_Or votable reads 0 until the first vote */
	votable->effective_client_id = -EINVAL;
	if (votable->type == MCA_VOTE_SET_OR)
		votable->effective_result = 0;
	else
		votable->effective_result = -EINVAL;

	spin_lock_irqsave(&votable_list_slock, flags);
	list_add(&votable->list, &votable_list);
	spin_unlock_irqrestore(&votable_list_slock, flags);

	votable->root = debugfs_create_dir(name, debug_root);
	if (!votable->root) {
		mca_log_err("Couldn't create debug dir %s\n", name);
		goto err_list;
	}

	votable->status_ent = debugfs_create_file("status", S_IFREG | 0444, votable->root,
						  votable, &mca_votable_status_ops);
	if (!votable->status_ent) {
		mca_log_err("Couldn't create status dbg file for %s\n", name);
		goto err_debugfs;
	}

	debugfs_create_u32("force_val", S_IFREG | 0644, votable->root, &votable->force_val);

	votable->force_active_ent = debugfs_create_file("force_active", S_IFREG | 0444,
							votable->root, votable,
							&mca_votable_force_ops);
	if (!votable->force_active_ent) {
		mca_log_err("Couldn't create force_active dbg file for %s\n", name);
		goto err_debugfs;
	}

	votable->default_result = default_value;

	return votable;

err_debugfs:
	debugfs_remove(votable->root);
	spin_lock_irqsave(&votable_list_slock, flags);
	list_del(&votable->list);
	spin_unlock_irqrestore(&votable_list_slock, flags);
	kfree(votable->name);
	kfree(votable);
	return ERR_PTR(-EEXIST);

err_list:
	spin_lock_irqsave(&votable_list_slock, flags);
	list_del(&votable->list);
	spin_unlock_irqrestore(&votable_list_slock, flags);
	kfree(votable->name);
	kfree(votable);
	return ERR_PTR(-ENOMEM);
}
EXPORT_SYMBOL(mca_create_votable);

void mca_destroy_votable(struct mca_votable *votable)
{
	unsigned long flags;
	int i;

	if (!votable)
		return;

	spin_lock_irqsave(&votable_list_slock, flags);
	list_del(&votable->list);
	spin_unlock_irqrestore(&votable_list_slock, flags);

	debugfs_remove(votable->root);

	for (i = 0; i < votable->num_clients && votable->client_strs[i]; i++)
		kfree(votable->client_strs[i]);

	kfree(votable->name);
	kfree(votable);
}
EXPORT_SYMBOL(mca_destroy_votable);

MODULE_DESCRIPTION("mca voter");
MODULE_AUTHOR("getian@xiaomi.com");
MODULE_LICENSE("GPL v2");
