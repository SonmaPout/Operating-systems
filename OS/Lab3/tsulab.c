#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/proc_fs.h>
#include <linux/timekeeping.h>
#include <linux/uaccess.h>
#include <linux/version.h>

#define PROC_NAME "tsulab"
#define DEFAULT_SESSION_START 1799600400ULL	/* 2027-01-11 00:00 +07:00 */
static unsigned long long session_start = DEFAULT_SESSION_START;
module_param(session_start, ullong, 0444);
MODULE_PARM_DESC(session_start, "Начало сессии, Unix-время в секундах");

static struct proc_dir_entry *proc_file;
static ssize_t procfile_read(struct file *file, char __user *buffer,
			     size_t buffer_length, loff_t *offset)
{
	char message[128];
	u64 now, left, days;
	u32 rest;
	int length;

	now = (u64)ktime_get_real_seconds();

	if (now >= session_start) {
		length = scnprintf(message, sizeof(message),
				   "Сессия уже началась\n");
	} else {
		left = session_start - now;
		days = div_u64_rem(left, 86400, &rest);	

		length = scnprintf(message, sizeof(message),
				   "До начала сессии: %llu с (%llu д %02u:%02u:%02u)\n",
				   left, days,
				   rest / 3600, (rest % 3600) / 60, rest % 60);
	}

	return simple_read_from_buffer(buffer, buffer_length, offset,
				       message, length);
}

/* Структура операций зависит от версии ядра: proc_ops — начиная с 5.6. */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 6, 0)
static const struct proc_ops proc_file_ops = {
	.proc_read = procfile_read,
};
#else
static const struct file_operations proc_file_ops = {
	.owner = THIS_MODULE,
	.read  = procfile_read,
};
#endif

static int __init tsulab_init(void)
{
	proc_file = proc_create(PROC_NAME, 0444, NULL, &proc_file_ops);
	if (!proc_file) {
		pr_err("tsulab: cannot create /proc/%s\n", PROC_NAME);
		return -ENOMEM;	
	}

	pr_info("Welcome to the Tomsk State University\n");
	return 0;
}

static void __exit tsulab_exit(void)
{
	proc_remove(proc_file);

	pr_info("Tomsk State University forever!\n");
}

module_init(tsulab_init);
module_exit(tsulab_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("TSU lab: /proc/tsulab with time left until the exam session");
