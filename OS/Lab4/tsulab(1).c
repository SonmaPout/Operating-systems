// SPDX-License-Identifier: GPL-2.0
/*
 * tsulab — учебный модуль ядра Linux (практика 4: длинные работы в workqueue).
 *
 * Основан на модуле практики 3: сохранены сообщения в dmesg и файл /proc/tsulab
 * (обратный отсчёт до сессии), к которому добавлен отчёт о состоянии работ.
 *
 * При загрузке модуль:
 *   1. создаёт собственную очередь работ (WQ_UNBOUND) со случайным max_active;
 *   2. ставит в неё несколько работ со случайными параметрами;
 *   3. сразу возвращает управление — вся длительная часть выполняется в
 *      рабочих потоках ядра, а не в контексте insmod.
 *
 * Работа — серия последовательных этапов по >= 1 секунды (msleep, поток спит).
 * Перед каждым этапом в журнал пишутся: id работы, номер этапа, число этапов.
 *
 * При выгрузке модуль: убирает интерфейс /proc, просит все работы остановиться
 * (кооперативная отмена между этапами), снимает с очереди ещё не начатые,
 * дожидается работающих, освобождает структуры, уничтожает очередь и пишет
 * в журнал итог: сколько работ завершено и сколько отменено.
 */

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
#define DEFAULT_SESSION_START	1799600400ULL	/* 2027-01-11 00:00 +07:00 */

/* Границы случайных параметров, выбираемых программой при загрузке. */
#define LAB_MIN_ACTIVE		2	/* одновременно выполняемых работ: 2..3 */
#define LAB_ACTIVE_SPREAD	2
#define LAB_MIN_WORKS		4	/* работ в очереди: 4..6 (больше max_active) */
#define LAB_WORKS_SPREAD	3
#define LAB_MIN_STAGES		3	/* этапов в работе: 3..6 */
#define LAB_STAGES_SPREAD	4
#define LAB_MIN_STAGE_MS	1000	/* длительность этапа: 1000..2000 мс */
#define LAB_STAGE_MS_SPREAD	1001

static unsigned long long session_start = DEFAULT_SESSION_START;
module_param(session_start, ullong, 0444);
MODULE_PARM_DESC(session_start, "Начало сессии, Unix-время в секундах");

/* ------------------------------------------------------------------------ */
/* Данные работ                                                             */
/* ------------------------------------------------------------------------ */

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
	struct work_struct work;	/* обработчик получает адрес этого поля */
	struct list_head node;		/* элемент списка items */
	unsigned int id;
	unsigned int stages;		/* всего этапов */
	unsigned int stage_ms;		/* длительность одного этапа */
	unsigned int completed;		/* завершённых этапов (под items_lock) */
	enum lab_work_state state;	/* под items_lock */
	bool cancel_requested;		/* пишется/читается через WRITE/READ_ONCE */
};

/*
 * items_lock защищает список items, а также поля state и completed у всех
 * работ. Mutex допустим: и обработчики, и /proc, и init/exit могут засыпать.
 */
static DEFINE_MUTEX(items_lock);
static LIST_HEAD(items);

static struct workqueue_struct *lab_wq;
static unsigned int lab_max_active;	/* задаётся один раз в init до /proc */
static struct proc_dir_entry *proc_file;

/* Случайное число в диапазоне [0, n). */
static unsigned int lab_rand(unsigned int n)
{
	u32 value;

	get_random_bytes(&value, sizeof(value));
	return value % n;
}

/* ------------------------------------------------------------------------ */
/* Обработчик работы (выполняется в kernel worker thread)                   */
/* ------------------------------------------------------------------------ */

static void lab_work_handler(struct work_struct *work)
{
	struct lab_work *item = container_of(work, struct lab_work, work);
	unsigned int stage;

	mutex_lock(&items_lock);
	if (READ_ONCE(item->cancel_requested)) {
		/* Отмена пришла раньше, чем работа успела начаться. */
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
		/* Безопасная точка остановки — только между этапами. */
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

		msleep(item->stage_ms);	/* поток спит, процессор свободен */

		mutex_lock(&items_lock);
		item->completed = stage + 1;
		mutex_unlock(&items_lock);
	}

	mutex_lock(&items_lock);
	item->state = LAB_DONE;
	mutex_unlock(&items_lock);
	pr_info("tsulab: work %u: finished, all %u stages done\n",
		item->id, item->stages);
	/*
	 * Объект item здесь ещё жив: освободить его можно только после того,
	 * как этот обработчик вернётся (cancel_work_sync в lab_teardown()).
	 */
}

/* ------------------------------------------------------------------------ */
/* /proc/tsulab: обратный отсчёт до сессии + состояние работ                 */
/* ------------------------------------------------------------------------ */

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

	mutex_lock(&items_lock);	/* список меняется — обходим под замком */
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

/* ------------------------------------------------------------------------ */
/* Остановка и освобождение всего (используется и в init, и в exit)         */
/* ------------------------------------------------------------------------ */

static void lab_teardown(void)
{
	struct lab_work *item, *tmp;
	unsigned int total = 0, done = 0, cancelled = 0;

	/*
	 * 1. Убираем интерфейс управления. proc_remove() дожидается читателей,
	 *    которые уже находятся внутри lab_show(), и не пускает новых.
	 *    Новые работы больше никто не создаёт (они ставятся только в init).
	 */
	proc_remove(proc_file);
	proc_file = NULL;

	/* 2. Просим все работы остановиться между этапами. */
	mutex_lock(&items_lock);
	list_for_each_entry(item, &items, node)
		WRITE_ONCE(item->cancel_requested, true);
	mutex_unlock(&items_lock);

	/*
	 * 3. Для каждой работы: cancel_work_sync() снимает её с очереди, если
	 *    она ещё не стартовала, а если уже выполняется — дожидается возврата
	 *    обработчика (он увидит флаг на границе этапа). Вызывать её под
	 *    items_lock нельзя: обработчик сам берёт этот mutex — будет deadlock.
	 *    Список в этот момент никто, кроме нас, не меняет.
	 */
	list_for_each_entry_safe(item, tmp, &items, node) {
		enum lab_work_state state;

		cancel_work_sync(&item->work);

		mutex_lock(&items_lock);
		if (item->state == LAB_QUEUED || item->state == LAB_CREATED) {
			/* Работа так и не дошла до выполнения. */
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

		kfree(item);	/* обработчика уже нет — освобождать безопасно */
	}

	/* 4. Очередь пуста, обработчиков нет — уничтожаем её. */
	if (lab_wq) {
		destroy_workqueue(lab_wq);
		lab_wq = NULL;
	}

	pr_info("tsulab: all %u works settled: %u done, %u cancelled; workqueue '%s' destroyed\n",
		total, done, cancelled, QUEUE_NAME);
}

/* ------------------------------------------------------------------------ */
/* Загрузка и выгрузка                                                      */
/* ------------------------------------------------------------------------ */

static int __init tsulab_init(void)
{
	unsigned int count, i;
	int ret;

	/* Параметры очереди и число работ определяет сама программа. */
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

		/*
		 * Состояние QUEUED и включение в список — ДО queue_work():
		 * обработчик может стартовать мгновенно и поставить RUNNING,
		 * этот статус нельзя затирать после постановки.
		 */
		mutex_lock(&items_lock);
		item->state = LAB_QUEUED;
		list_add_tail(&item->node, &items);
		mutex_unlock(&items_lock);

		pr_info("tsulab: work %u queued: %u stages, %u ms each\n",
			item->id, item->stages, item->stage_ms);

		if (!queue_work(lab_wq, &item->work))
			pr_err("tsulab: work %u: queue_work() refused\n", item->id);
	}

	return 0;	/* работы выполняются позже, в рабочих потоках */

err_cleanup:
	lab_teardown();	/* корректно останавливает уже поставленные работы */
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
