

#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/printk.h>
#include <linux/proc_fs.h>
#include <linux/random.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/timekeeping.h>
#include <linux/version.h>
#include <linux/workqueue.h>

#define PROC_NAME		"tsulab"
#define QUEUE_NAME		"tsulab_queue"
#define DEFAULT_SESSION_START	1799600400ULL

#define LAB_MIN_ACTIVE		2
#define LAB_ACTIVE_SPREAD	2
#define LAB_MIN_WORKS		4
#define LAB_WORKS_SPREAD	3
#define LAB_MIN_STAGES		3
#define LAB_STAGES_SPREAD	4
#define LAB_MIN_STAGE_MS	1000
#define LAB_STAGE_MS_SPREAD	1001

static unsigned long long session_start = DEFAULT_SESSION_START;
module_param(session_start, ullong, 0444);
MODULE_PARM_DESC(session_start, "Начало сессии, Unix-время в секундах");

enum lab_work_state {
	LAB_CREATED,
	LAB_QUEUED,
	LAB_RUNNING,
	LAB_DONE,
	LAB_CANCELLED,
	LAB_STATE_COUNT
};

static const char * const lab_state_names[LAB_STATE_COUNT] = {
	[LAB_CREATED]   = "created",
	[LAB_QUEUED]    = "queued",
	[LAB_RUNNING]   = "running",
	[LAB_DONE]      = "done",
	[LAB_CANCELLED] = "cancelled",
};

struct lab_work {
	struct work_struct work;
	struct list_head node;
	unsigned int id;
	unsigned int stages;
	unsigned int stage_ms;
	unsigned int completed;
	enum lab_work_state state;
	bool cancel_requested;
};

static DEFINE_MUTEX(items_lock);
static LIST_HEAD(items);

static struct workqueue_struct *lab_wq;
static unsigned int lab_max_active;
static struct proc_dir_entry *proc_file;

static unsigned int lab_rand(unsigned int n)
{
	u32 value;

	get_random_bytes(&value, sizeof(value));
	return value % n;
}

static void lab_work_handler(struct work_struct *work)
{
	struct lab_work *item = container_of(work, struct lab_work, work);
	unsigned int stage;

	mutex_lock(&items_lock);
	if (READ_ONCE(item->cancel_requested)) {

		item->state = LAB_CANCELLED;
		mutex_unlock(&items_lock);
		pr_info("tsulab: work %u: cancelled before the first stage\n",
			item->id);
		return;
	}
	item->state = LAB_RUNNING;
	mutex_unlock(&items_lock);

	pr_info("tsulab: work %u: started, %u stages, %u ms each\n",
		item->id, item->stages, item->stage_ms);

	for (stage = 0; stage < item->stages; stage++) {

		if (READ_ONCE(item->cancel_requested)) {
			mutex_lock(&items_lock);
			item->state = LAB_CANCELLED;
			mutex_unlock(&items_lock);
			pr_info("tsulab: work %u: cancelled after %u of %u stages\n",
				item->id, stage, item->stages);
			return;
		}

		pr_info("tsulab: work %u: stage %u of %u\n",
			item->id, stage + 1, item->stages);

		msleep(item->stage_ms);

		mutex_lock(&items_lock);
		item->completed = stage + 1;
		mutex_unlock(&items_lock);
	}

	mutex_lock(&items_lock);
	item->state = LAB_DONE;
	mutex_unlock(&items_lock);
	pr_info("tsulab: work %u: finished, all %u stages done\n",
		item->id, item->stages);

}

static int lab_show(struct seq_file *m, void *unused)
{
	unsigned int counts[LAB_STATE_COUNT] = { 0 };
	struct lab_work *item;
	u64 now, left, days;
	u32 rest;

	now = (u64)ktime_get_real_seconds();
	if (now >= session_start) {
		seq_puts(m, "Сессия уже началась\n");
	} else {
		left = session_start - now;
		days = div_u64_rem(left, 86400, &rest);
		seq_printf(m, "До начала сессии: %llu с (%llu д %02u:%02u:%02u)\n",
			   left, days, rest / 3600, (rest % 3600) / 60, rest % 60);
	}

	seq_printf(m, "workqueue: %s, max_active=%u\n", QUEUE_NAME, lab_max_active);

	mutex_lock(&items_lock);
	list_for_each_entry(item, &items, node) {
		seq_printf(m, "work %u: %s, stages %u/%u, stage %u ms\n",
			   item->id, lab_state_names[item->state],
			   item->completed, item->stages, item->stage_ms);
		counts[item->state]++;
	}
	mutex_unlock(&items_lock);

	seq_printf(m, "queued: %u, running: %u, done: %u, cancelled: %u\n",
		   counts[LAB_QUEUED], counts[LAB_RUNNING],
		   counts[LAB_DONE], counts[LAB_CANCELLED]);
	return 0;
}

static int lab_open(struct inode *inode, struct file *file)
{
	return single_open(file, lab_show, NULL);
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 6, 0)
static const struct proc_ops lab_proc_ops = {
	.proc_open    = lab_open,
	.proc_read    = seq_read,
	.proc_lseek   = seq_lseek,
	.proc_release = single_release,
};
#else
static const struct file_operations lab_proc_ops = {
	.owner   = THIS_MODULE,
	.open    = lab_open,
	.read    = seq_read,
	.llseek  = seq_lseek,
	.release = single_release,
};
#endif

static void lab_teardown(void)
{
	struct lab_work *item, *tmp;
	unsigned int total = 0, done = 0, cancelled = 0;

	proc_remove(proc_file);
	proc_file = NULL;

	mutex_lock(&items_lock);
	list_for_each_entry(item, &items, node)
		WRITE_ONCE(item->cancel_requested, true);
	mutex_unlock(&items_lock);

	list_for_each_entry_safe(item, tmp, &items, node) {
		enum lab_work_state state;

		cancel_work_sync(&item->work);

		mutex_lock(&items_lock);
		if (item->state == LAB_QUEUED || item->state == LAB_CREATED) {

			item->state = LAB_CANCELLED;
			pr_info("tsulab: work %u: removed from the queue before start\n",
				item->id);
		}
		state = item->state;
		list_del(&item->node);
		mutex_unlock(&items_lock);

		total++;
		if (state == LAB_DONE)
			done++;
		else
			cancelled++;

		kfree(item);
	}

	if (lab_wq) {
		destroy_workqueue(lab_wq);
		lab_wq = NULL;
	}

	pr_info("tsulab: all %u works settled: %u done, %u cancelled; workqueue '%s' destroyed\n",
		total, done, cancelled, QUEUE_NAME);
}

static int __init tsulab_init(void)
{
	unsigned int count, i;
	int ret;

	lab_max_active = LAB_MIN_ACTIVE + lab_rand(LAB_ACTIVE_SPREAD);
	count = LAB_MIN_WORKS + lab_rand(LAB_WORKS_SPREAD);

	pr_info("Welcome to the Tomsk State University\n");

	lab_wq = alloc_workqueue(QUEUE_NAME, WQ_UNBOUND, lab_max_active);
	if (!lab_wq) {
		pr_err("tsulab: cannot create workqueue\n");
		return -ENOMEM;
	}

	proc_file = proc_create(PROC_NAME, 0444, NULL, &lab_proc_ops);
	if (!proc_file) {
		pr_err("tsulab: cannot create /proc/%s\n", PROC_NAME);
		ret = -ENOMEM;
		goto err_cleanup;
	}

	pr_info("tsulab: workqueue '%s' created, max_active=%u, queueing %u works\n",
		QUEUE_NAME, lab_max_active, count);

	for (i = 1; i <= count; i++) {
		struct lab_work *item = kzalloc(sizeof(*item), GFP_KERNEL);

		if (!item) {
			ret = -ENOMEM;
			goto err_cleanup;
		}

		item->id = i;
		item->stages = LAB_MIN_STAGES + lab_rand(LAB_STAGES_SPREAD);
		item->stage_ms = LAB_MIN_STAGE_MS + lab_rand(LAB_STAGE_MS_SPREAD);
		INIT_WORK(&item->work, lab_work_handler);

		mutex_lock(&items_lock);
		item->state = LAB_QUEUED;
		list_add_tail(&item->node, &items);
		mutex_unlock(&items_lock);

		pr_info("tsulab: work %u queued: %u stages, %u ms each\n",
			item->id, item->stages, item->stage_ms);

		if (!queue_work(lab_wq, &item->work))
			pr_err("tsulab: work %u: queue_work() refused\n", item->id);
	}

	return 0;

err_cleanup:
	lab_teardown();
	return ret;
}

static void __exit tsulab_exit(void)
{
	lab_teardown();
	pr_info("Tomsk State University forever!\n");
}

module_init(tsulab_init);
module_exit(tsulab_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("TSU lab 4: long-running works in a private workqueue");
