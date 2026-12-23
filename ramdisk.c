/*
 * ramdisk.c —— 基于内存的块设备驱动（Linux 3.0.8-FriendlyARM）
 *
 * 这是一个「真」块设备：用 kmalloc 的一段内存当磁盘，
 * 注册到内核块设备层后，可以 mkfs.ext2 格式化、mount 挂载、读写文件。
 *
 * 两种实现方式：
 *   1. request 方式：实现 request_fn，内核 I/O 调度器参与
 *   2. make_request 方式：直接拿 bio 处理，绕过 I/O 调度器（本驱动用这个，简单）
 *
 * 块设备 vs 字符设备：
 *   字符设备：read()/write() 按字节流，如 /dev/keypad
 *   块设备  ：以「扇区」(512B) 为单位，可随机访问，内核会做缓存(CH),
 *             必须通过 make_request/request 收 bio，不能直接 read/write
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/blkdev.h>
#include <linux/bio.h>
#include <linux/genhd.h>
#include <linux/vmalloc.h>
#include <linux/slab.h>
#include <linux/hdreg.h>

#define RAMDISK_NAME      "ramdisk"
#define RAMDISK_SIZE      (8 * 1024 * 1024)   /* 8 MB */
#define RAMDISK_SECTORS   (RAMDISK_SIZE / 512) /* 扇区数，每扇区 512B */

static int ramdisk_major;
static struct request_queue *ramdisk_queue;
static struct gendisk *ramdisk_disk;
static u8 *ramdisk_data;

/* ---------------- 核心：处理 bio ---------------- */
/*
 * 内核（如 mkfs、mount、读写文件）把 I/O 请求包装成 bio 发下来。
 * 一个 bio 可能包含多个 bio_vec（分散/聚合 I/O）。
 * 我们的任务：把每个 bio_vec 的数据在「内存磁盘」和「页」之间搬。
 */
static int ramdisk_make_request(struct request_queue *q, struct bio *bio)
{
    struct bio_vec *bvec;
    sector_t sector = bio->bi_sector;   /* 起始扇区号 */
    int i;

    if (!bio->bi_size)
        goto done;

    bio_for_each_segment(bvec, bio, i) {
        char *buf;
        size_t len = bvec->bv_len;
        loff_t offset = (loff_t)sector << 9;   /* 扇区号 → 字节偏移 */

        /* 越界检查：bio 已 endio 过，必须返回 0；返回非 0 内核会重调本函数（double endio） */
        if (offset + len > RAMDISK_SIZE) {
            pr_err("ramdisk: bio out of range (sector=%llu len=%zu)\n",
                   (unsigned long long)sector, len);
            bio_endio(bio, -EIO);
            return 0;
        }

        /* 把页映射到内核地址（(page, offset) → 虚拟地址） */
        buf = page_address(bvec->bv_page) + bvec->bv_offset;

        if (bio_data_dir(bio) == READ)
            memcpy(buf, ramdisk_data + offset, len);     /* 读：内存盘 → 页 */
        else
            memcpy(ramdisk_data + offset, buf, len);     /* 写：页 → 内存盘 */

        sector += len >> 9;   /* 下一个 bio_vec 的扇区（len 是 512 的倍数） */
    }

done:
    /* 必须调用，告诉内核这个 bio 处理完了 */
    bio_endio(bio, 0);
    return 0;
}

/* ---------------- 块设备操作（可选，给 ioctl 用） ---------------- */
static int ramdisk_open(struct block_device *bdev, fmode_t mode)
{
    pr_info("ramdisk: open\n");
    return 0;
}

static int ramdisk_release(struct gendisk *disk, fmode_t mode)
{
    pr_info("ramdisk: release\n");
    return 0;
}

static int ramdisk_getgeo(struct block_device *bdev, struct hd_geometry *geo)
{
    /* 给 fdisk 看的假几何参数 */
    geo->heads     = 4;
    geo->sectors   = 16;
    geo->cylinders = RAMDISK_SECTORS / (4 * 16);
    return 0;
}

static struct block_device_operations ramdisk_fops = {
    .owner   = THIS_MODULE,
    .open    = ramdisk_open,
    .release = ramdisk_release,
    .getgeo  = ramdisk_getgeo,
};

/* ---------------- 初始化 / 卸载 ---------------- */
static int __init ramdisk_init(void)
{
    int ret;

    /* 1. 分配「磁盘」内存 */
    ramdisk_data = vmalloc(RAMDISK_SIZE);
    if (!ramdisk_data)
        return -ENOMEM;
    memset(ramdisk_data, 0, RAMDISK_SIZE);

    /* 2. 注册块设备号（动态主设备号） */
    ret = register_blkdev(0, RAMDISK_NAME);
    if (ret < 0) {
        pr_err("ramdisk: register_blkdev failed\n");
        goto err_free;
    }
    ramdisk_major = ret;

    /* 3. 分配请求队列，挂上我们的 make_request 函数 */
    ramdisk_queue = blk_alloc_queue(GFP_KERNEL);
    if (!ramdisk_queue) {
        ret = -ENOMEM;
        goto err_unregister;
    }
    blk_queue_make_request(ramdisk_queue, ramdisk_make_request);
    blk_queue_logical_block_size(ramdisk_queue, 512);

    /* 4. 分配 gendisk（内核看到的「一块盘」） */
    ramdisk_disk = alloc_disk(1);
    if (!ramdisk_disk) {
        ret = -ENOMEM;
        goto err_queue;
    }
    ramdisk_disk->major       = ramdisk_major;
    ramdisk_disk->first_minor = 0;
    ramdisk_disk->fops        = &ramdisk_fops;
    ramdisk_disk->queue       = ramdisk_queue;
    strcpy(ramdisk_disk->disk_name, RAMDISK_NAME);
    set_capacity(ramdisk_disk, RAMDISK_SECTORS);   /* 告诉内核这块盘多大 */

    /* 5. 加入内核 —— 这一步后 /dev/ramdisk 就出现了 */
    add_disk(ramdisk_disk);

    pr_info("ramdisk: loaded, major=%d, size=%d MB, /dev/ramdisk ready\n",
            ramdisk_major, RAMDISK_SIZE >> 20);
    return 0;

err_queue:
    blk_cleanup_queue(ramdisk_queue);
err_unregister:
    unregister_blkdev(ramdisk_major, RAMDISK_NAME);
err_free:
    vfree(ramdisk_data);
    return ret;
}

static void __exit ramdisk_exit(void)
{
    del_gendisk(ramdisk_disk);
    put_disk(ramdisk_disk);
    blk_cleanup_queue(ramdisk_queue);
    unregister_blkdev(ramdisk_major, RAMDISK_NAME);
    vfree(ramdisk_data);
    pr_info("ramdisk: unloaded\n");
}

module_init(ramdisk_init);
module_exit(ramdisk_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("lab");
MODULE_DESCRIPTION("A simple in-memory block device driver");
