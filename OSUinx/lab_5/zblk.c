#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/version.h>
#include <linux/err.h>
#include <linux/blkdev.h>
#include <linux/bio.h>
#include <linux/highmem.h>

#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 15, 0)
#error "zblk требует ядро 5.15 или новее"
#endif

#define ZBLK_NAME       "zblk"
#define ZBLK_MAX_MIB    (1UL << 30)

static unsigned long size_mib = 1024;
module_param(size_mib, ulong, 0444);
MODULE_PARM_DESC(size_mib, "Размер устройства в МиБ (по умолчанию 1024)");

static int zblk_major;
static struct gendisk *zblk_disk;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 16, 0)
static void zblk_submit_bio(struct bio *bio)
#else
static blk_qc_t zblk_submit_bio(struct bio *bio)
#endif
{
	struct bio_vec bvec;
	struct bvec_iter iter;

	switch (bio_op(bio)) {
	case REQ_OP_READ:
		bio_for_each_segment(bvec, bio, iter)
			memzero_page(bvec.bv_page, bvec.bv_offset, bvec.bv_len);
		break;
	case REQ_OP_FLUSH:
		break;
	case REQ_OP_WRITE:
		bio->bi_status = BLK_STS_IOERR;
		break;
	default:
		bio->bi_status = BLK_STS_NOTSUPP;
		break;
	}

	bio_endio(bio);
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 16, 0)
	return BLK_QC_T_NONE;
#endif
}

static const struct block_device_operations zblk_fops = {
	.owner		= THIS_MODULE,
	.submit_bio	= zblk_submit_bio,
};

static void zblk_free_disk(struct gendisk *disk)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0)
	put_disk(disk);
#else
	blk_cleanup_disk(disk);
#endif
}

static int __init zblk_init(void)
{
	struct gendisk *disk;
	int err;
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 9, 0)
	struct queue_limits lim = {
		.logical_block_size = 512,
	};
#endif

	if (size_mib == 0 || size_mib > ZBLK_MAX_MIB) {
		pr_err(ZBLK_NAME ": size_mib должен быть от 1 до %lu\n", ZBLK_MAX_MIB);
		return -EINVAL;
	}

	zblk_major = register_blkdev(0, ZBLK_NAME);
	if (zblk_major < 0)
		return zblk_major;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 9, 0)
	disk = blk_alloc_disk(&lim, NUMA_NO_NODE);
#else
	disk = blk_alloc_disk(NUMA_NO_NODE);
#endif
	if (IS_ERR_OR_NULL(disk)) {
		err = disk ? PTR_ERR(disk) : -ENOMEM;
		goto out_unregister;
	}

	disk->major       = zblk_major;
	disk->first_minor = 0;
	disk->minors      = 1;
	disk->fops        = &zblk_fops;
	snprintf(disk->disk_name, sizeof(disk->disk_name), "%s0", ZBLK_NAME);

	set_capacity(disk, (sector_t)size_mib << (20 - 9));
	set_disk_ro(disk, true);

	err = add_disk(disk);
	if (err)
		goto out_free;

	zblk_disk = disk;
	pr_info(ZBLK_NAME ": /dev/%s, %lu МиБ, major %d, только чтение\n",
		disk->disk_name, size_mib, zblk_major);
	return 0;

out_free:
	zblk_free_disk(disk);
out_unregister:
	unregister_blkdev(zblk_major, ZBLK_NAME);
	return err;
}

static void __exit zblk_exit(void)
{
	del_gendisk(zblk_disk);
	zblk_free_disk(zblk_disk);
	unregister_blkdev(zblk_major, ZBLK_NAME);
	pr_info(ZBLK_NAME ": выгружен\n");
}

module_init(zblk_init);
module_exit(zblk_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Блочное устройство только для чтения, возвращающее нули (аналог /dev/zero)");
