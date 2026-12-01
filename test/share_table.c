/*
 * ATLASPOOL: exercise the deferred workbase/share-table cleanup that takes
 * aging, userwb clearing and the share purge off the add_base() block path.
 *
 * Two identical pools are built. One runs the original inline path
 * (cleanupq == NULL), the other the deferred path (cleanupq set, requests
 * captured by a stub queue and run by hand). After the deferred request has
 * run, every table must match the inline one.
 */
#include "config.h"
#include <assert.h>
#include <stdio.h>
#include "../src/stratifier.c"

ckpool_t ckpool;

/* ckpool.c is not linked into the test */
static void *queued[16];
static int nqueued;
static ckmsgq_t fake_queue;

bool _ckmsgq_add(ckmsgq_t *ckmsgq, void *data, bool head, const char *file, const char *func, const int line)
{
	(void)head; (void)file; (void)func; (void)line;
	assert(ckmsgq == &fake_queue);
	assert(nqueued < 16);
	queued[nqueued++] = data;
	return true;
}

/* add_base() can reach the node workinfo sender, which would use the connector */
void connector_upstream_msg(char *msg)
{
	free(msg);
}

#ifdef HAVE_CAPNP
void mining_block_template_destroy(mining_block_template *t)
{
	(void)t;
}
#endif

#define NOLD	2	/* workbases 0 and 1 are older than 10 minutes */
#define NWB	5	/* workbases 0-4 */
#define PER_WB	40	/* shares per workbase */
#define NUSERS	12
#define IDLE_USER 3	/* has no clients and has been idle for an hour */
#define BUSY_WB	1	/* old but held by a reader: must not be aged */
#define DEAD_WB	999	/* never in the workbase table */

static stratum_instance_t dummy_client;

static workbase_t *mk_wb(sdata_t *sdata, int64_t id, time_t age)
{
	workbase_t *wb = ckzalloc(sizeof(workbase_t));

	wb->id = id;
	wb->mapped_id = id;
	wb->gentime.tv_sec = time(NULL) - age;
	wb->coinb2bin = ckalloc(4);
	wb->coinb2len = 4;
	wb->coinb3bin = ckalloc(2);
	wb->coinb3len = 2;
	memset(wb->prevhash, '0', 64);
	wb->prevhash[64] = 0;
	HASH_ADD_I64(sdata->workbases, id, wb);
	return wb;
}

static void mk_hash(uchar *hash, int64_t wb_id, int n)
{
	memset(hash, 0, 32);
	memcpy(hash, &wb_id, sizeof(wb_id));
	memcpy(hash + 8, &n, sizeof(n));
	hash[31] = 0x5a;
}

static bool add_share(sdata_t *sdata, int64_t wb_id, int n)
{
	uchar hash[32];

	mk_hash(hash, wb_id, n);
	return new_share(sdata, hash, wb_id);
}

static bool has_share(sdata_t *sdata, int64_t wb_id, int n)
{
	uchar hash[32];
	share_t *share;

	mk_hash(hash, wb_id, n);
	HASH_FIND(hh, sdata->shares, hash, 32, share);
	return share != NULL;
}

static sdata_t *mk_pool(bool deferred)
{
	sdata_t *sdata = ckzalloc(sizeof(sdata_t));
	int64_t id;
	int u, n;

	mutex_init(&sdata->share_lock);
	cklock_init(&sdata->workbase_lock);
	cklock_init(&sdata->instance_lock);
	sdata->workbase_id = 100;
	memset(sdata->lasthash, '0', 64);
	sdata->cleanupq = deferred ? &fake_queue : NULL;
	ckpool.sdata = sdata;

	for (id = 0; id < NWB; id++) {
		mk_wb(sdata, id, id < NOLD ? 700 : 30);
		for (n = 0; n < PER_WB; n++)
			assert(add_share(sdata, id, n));
	}
	/* Held by a share path, so aging must skip it */
	{
		workbase_t *busy;
		int64_t busy_id = BUSY_WB;

		HASH_FIND_I64(sdata->workbases, &busy_id, busy);
		busy->readcount = 1;
	}
	/* Entries of a workbase that is long gone */
	for (n = 0; n < PER_WB; n++)
		assert(add_share(sdata, DEAD_WB, n));

	for (u = 0; u < NUSERS; u++) {
		user_instance_t *user = ckzalloc(sizeof(user_instance_t));
		workbase_t *wb, *tmp;

		snprintf(user->username, sizeof(user->username), "user%d", u);
		user->btcaddress = true;
		user->txnlen = 3;
		if (u == IDLE_USER) {
			user->last_share.tv_sec = time(NULL) - 3600;
		} else {
			user->clients = &dummy_client;
			user->last_share.tv_sec = time(NULL);
		}
		HASH_ADD_STR(sdata->user_instances, username, user);
		HASH_ITER(hh, sdata->workbases, wb, tmp) {
			/* A user that was active when the old workbases were made */
			__generate_userwb(sdata, wb, user);
		}
	}
	sdata->current_workbase = NULL;
	return sdata;
}

static int count_userwbs(sdata_t *sdata, int64_t id)
{
	user_instance_t *user, *tmp;
	int count = 0;

	HASH_ITER(hh, sdata->user_instances, user, tmp) {
		struct userwb *userwb;

		HASH_FIND_I64(user->userwbs, &id, userwb);
		if (userwb)
			count++;
	}
	return count;
}

static void new_base(sdata_t *sdata, const char fill, bool *new_block)
{
	workbase_t *wb = ckzalloc(sizeof(workbase_t));

	wb->coinb2bin = ckalloc(4);
	wb->coinb2len = 4;
	wb->coinb3bin = ckalloc(2);
	wb->coinb3len = 2;
	memset(wb->prevhash, fill, 64);
	wb->prevhash[64] = 0;
	/* Compact nbits 0x1d00ffff, shift byte first */
	wb->headerbin[72] = 0x1d;
	wb->headerbin[73] = 0x00;
	wb->headerbin[74] = 0xff;
	wb->headerbin[75] = 0xff;
	*new_block = false;
	/* clear_workbase() works on the global sdata */
	ckpool.sdata = sdata;
	add_base(sdata, wb, new_block);
}

static void same_tables(sdata_t *a, sdata_t *b)
{
	share_t *share, *tmp, *match;
	workbase_t *wb, *wtmp, *wmatch;
	user_instance_t *user, *utmp, *umatch;

	assert(HASH_COUNT(a->shares) == HASH_COUNT(b->shares));
	HASH_ITER(hh, a->shares, share, tmp) {
		HASH_FIND(hh, b->shares, share->hash, 32, match);
		assert(match && match->workbase_id == share->workbase_id);
	}
	assert(HASH_COUNT(a->workbases) == HASH_COUNT(b->workbases));
	HASH_ITER(hh, a->workbases, wb, wtmp) {
		HASH_FIND_I64(b->workbases, &wb->id, wmatch);
		assert(wmatch);
	}
	HASH_ITER(hh, a->user_instances, user, utmp) {
		struct userwb *userwb, *utmpwb;

		HASH_FIND_STR(b->user_instances, user->username, umatch);
		assert(umatch);
		assert(HASH_COUNT(user->userwbs) == HASH_COUNT(umatch->userwbs));
		HASH_ITER(hh, user->userwbs, userwb, utmpwb) {
			struct userwb *m;

			HASH_FIND_I64(umatch->userwbs, &userwb->id, m);
			assert(m);
		}
	}
}

/* Process everything the stub queue captured, as the cleanup thread would */
static void run_queue(sdata_t *sdata, const int slice)
{
	int i;

	for (i = 0; i < nqueued; i++) {
		deferred_cleanup_t *dc = queued[i];
		cleanup_stats_t cs = {0};

		run_deferred_cleanup(sdata, dc, slice, &cs);
		assert(!dc->wbs);
		free(dc);
	}
	nqueued = 0;
}

static void test_aging(void)
{
	sdata_t *inl = mk_pool(false), *def = mk_pool(true);
	bool nb_inl, nb_def;
	int64_t old = 0;

	same_tables(inl, def);

	/* A refresh on the same tip: workbase 0 is old and idle, 1 is held */
	new_base(inl, '0', &nb_inl);
	new_base(def, '0', &nb_def);
	assert(!nb_inl && !nb_def);
	assert(nqueued == 1);

	/* (ii) Right after add_base returns, shares for the aged workbase can
	 * no longer be validated even though the entries are still there. */
	HASH_FIND_I64(def->workbases, &old, def->current_workbase);
	assert(!def->current_workbase);
	HASH_FIND_I64(inl->workbases, &old, inl->current_workbase);
	assert(!inl->current_workbase);
	assert(has_share(def, 0, 0));
	assert(!has_share(inl, 0, 0));
	assert(HASH_COUNT(def->shares) > HASH_COUNT(inl->shares));

	/* (i) A duplicate of a live share is still rejected during the delay */
	assert(!add_share(def, 3, 7));
	assert(!add_share(inl, 3, 7));
	/* The held workbase survives in both */
	assert(count_userwbs(def, BUSY_WB) == NUSERS && count_userwbs(inl, BUSY_WB) == NUSERS);

	/* (iii) After the deferred run the tables are identical */
	run_queue(def, CLEANUP_SLICE);
	same_tables(inl, def);
	assert(!has_share(def, 0, 0));
	assert(has_share(def, 3, 7));
	assert(has_share(def, BUSY_WB, 0));
	assert(count_userwbs(def, 0) == 0 && count_userwbs(inl, 0) == 0);

	/* (iv) No live-workbase entry was deleted: 4 workbases x PER_WB */
	assert(HASH_COUNT(def->shares) == (NWB - 1) * PER_WB + PER_WB /* dead wb */ );
	new_base(inl, '0', &nb_inl);
	new_base(def, '0', &nb_def);
	run_queue(def, CLEANUP_SLICE);
	same_tables(inl, def);

	/* (vii) The idle user got no userwb for the new bases and kept none for
	 * aged ones; nothing is left behind for any user. */
	{
		user_instance_t *idle;

		HASH_FIND_STR(def->user_instances, "user3", idle);
		assert(idle);
		assert(HASH_COUNT(idle->userwbs) == (unsigned)(NWB - 1));
		HASH_FIND_STR(inl->user_instances, "user3", idle);
		assert(HASH_COUNT(idle->userwbs) == (unsigned)(NWB - 1));
	}
}

static void test_block_change(void)
{
	sdata_t *inl = mk_pool(false), *def = mk_pool(true);
	bool nb_inl, nb_def;

	/* Same-day tip change; entries of the dead workbase are purged inline
	 * at once and by the deferred request later. */
	new_base(inl, '1', &nb_inl);
	new_base(def, '1', &nb_def);
	assert(nb_inl && nb_def);
	assert(nqueued == 1);
	assert(!has_share(inl, DEAD_WB, 0));
	assert(has_share(def, DEAD_WB, 0));
	/* Shares of live workbases are untouched in the meantime */
	assert(has_share(def, 4, PER_WB - 1));
	/* A dead workbase cannot be validated against, only its entries linger;
	 * a new share for a live one is accepted and counted normally. */
	assert(add_share(def, 4, 1000));
	assert(add_share(inl, 4, 1000));
	run_queue(def, 5);
	same_tables(inl, def);
	assert(has_share(def, 4, 1000));
	assert(!add_share(def, 4, 1000));
	assert(!has_share(def, DEAD_WB, 5));
}

/* Shares arriving between slices */
static sdata_t *hook_pool;
static int hook_calls;

static void slice_hook(sdata_t *sdata)
{
	hook_calls++;
	assert(sdata == hook_pool);
	/* Live and dead workbase entries, on the walk's cursor side and behind */
	assert(add_share(sdata, 4, 2000 + hook_calls));
	assert(add_share(sdata, DEAD_WB, 2000 + hook_calls));
}

static void test_slices(void)
{
	sdata_t *whole = mk_pool(false), *sliced = mk_pool(false);
	cleanup_stats_t cs = {0};
	int purged;
	int i;

	/* (v) Sliced and unsliced purges give identical tables */
	purge_share_hashtable(whole);
	purged = purge_shares_sliced(sliced, 7, NULL, 0, &cs);
	assert(purged == PER_WB);
	assert(cs.shares_walked >= (int)HASH_COUNT(sliced->shares));
	same_tables(whole, sliced);
	/* Userwb clearing too */
	clear_userwbs_sliced(whole, (int64_t[]){0, 2}, 2, 0, NULL);
	clear_userwbs_sliced(sliced, (int64_t[]){0, 2}, 2, 5, &cs);
	assert(cs.userwbs_cleared == 2 * NUSERS);
	assert(cs.users_walked >= NUSERS);
	same_tables(whole, sliced);
	assert(count_userwbs(sliced, 0) == 0 && count_userwbs(sliced, 2) == 0);
	assert(count_userwbs(sliced, 3) == NUSERS);

	/* (vi) A share arriving between slices is kept and counted */
	hook_pool = sliced;
	cleanup_slice_hook = slice_hook;
	for (i = 0; i < 10; i++)
		assert(add_share(sliced, DEAD_WB, 3000 + i));
	purged = purge_shares_sliced(sliced, 4, NULL, 0, NULL);
	cleanup_slice_hook = NULL;
	assert(hook_calls > 3);
	assert(purged >= 10);
	for (i = 1; i <= hook_calls; i++) {
		assert(has_share(sliced, 4, 2000 + i));
		/* Duplicate detection still sees it */
		assert(!add_share(sliced, 4, 2000 + i));
	}
	/* Dead-workbase entries added mid-walk are gone by the next pass */
	purge_shares_sliced(sliced, 4, NULL, 0, NULL);
	for (i = 1; i <= hook_calls; i++)
		assert(!has_share(sliced, DEAD_WB, 2000 + i));
	/* Live entries were never removed */
	for (i = 0; i < PER_WB; i++)
		assert(has_share(sliced, 4, i));
}

static void test_defer_env(void)
{
	/* Deferred cleanup is the default; only 0/off/false disable it */
	assert(defer_cleanup_from_env(NULL));
	assert(defer_cleanup_from_env("1"));
	assert(defer_cleanup_from_env(""));
	assert(!defer_cleanup_from_env("0"));
	assert(!defer_cleanup_from_env("off"));
	assert(!defer_cleanup_from_env("OFF"));
	assert(!defer_cleanup_from_env("false"));
}
static void test_earlytime_fields(void)
{
	sdata_t *def = mk_pool(true), *inl = mk_pool(false);
	earlytime_t et_def = {0}, et_inl = {0};
	bool nb;

	et_cur = &et_inl;
	new_base(inl, '0', &nb);
	et_cur = &et_def;
	new_base(def, '0', &nb);
	et_cur = NULL;
	assert(et_inl.aged == 1 && et_def.aged == 1);
	assert(!et_inl.defer && et_def.defer);
	assert(et_def.shares_pre == et_inl.shares_pre && et_def.shares_pre > 0);
	assert(et_def.users == NUSERS);
	/* The idle user is skipped, so one fewer userwb is built */
	assert(et_def.users_built == NUSERS - 1);
	assert(et_inl.t_ab_start <= et_inl.t_ab_locked && et_inl.t_ab_locked <= et_inl.t_ab_aged);
	assert(et_inl.t_ab_aged <= et_inl.t_ab_gen && et_inl.t_ab_gen <= et_inl.t_ab_purge);
	assert(et_inl.t_ab_purge <= et_inl.t_ab_end);
	assert(et_def.t_ab_end >= et_def.t_ab_start);
	run_queue(def, CLEANUP_SLICE);
}

int main(void)
{
	ckpool.logdir = "/tmp/";
	ckpool.btcsolo = true;
	ckpool.passthrough = true;
	test_aging();
	test_block_change();
	test_slices();
	test_defer_env();
	test_earlytime_fields();
	puts("share_table: all OK");
	return 0;
}
