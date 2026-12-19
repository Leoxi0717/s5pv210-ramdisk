# S5PV210 ramdisk · 内存块设备驱动

基于 **Linux 3.0.8-FriendlyARM**。这是「驱动三件套」第 2 个：**块设备驱动**。
用 8MB 内存模拟一块磁盘，上板后能 `mkfs.ext2` 格式化、`mount` 挂载、读写文件——**它不是字符设备，是内核眼里真正的「一块盘」**。

## 为什么这个项目值钱

面试官问「你写过块设备驱动吗」，大部分学生只会写字符设备。这个项目能证明你懂：
- 块设备 vs 字符设备的本质区别
- `bio` / `request_queue` / `gendisk` 这套内核块层机制
- 文件系统是怎么通过块设备读写数据的（`mkfs` → `mount` → `read/write` 全链路）

## 核心机制（30 秒看懂）

```
用户程序 read("/mnt/ramdisk/file")
   ↓ VFS → ext2 文件系统
   ↓ 组装 bio（读哪个扇区、放到哪个内存页）
请求队列 request_queue
   ↓ 调用驱动注册的 make_request()
ramdisk_make_request():  memcpy(页, 内存盘, len)  ← 我们写的就这一句
   ↓ bio_endio() 通知内核完成
数据回到用户程序
```

**驱动干的事**：把 bio 里描述的「内核页」和「我的内存盘」之间做 `memcpy`。就这么简单，但这是块设备的完整链路。

## 关键代码

```c
static int ramdisk_make_request(struct request_queue *q, struct bio *bio)
{
    struct bio_vec *bvec;
    sector_t sector = bio->bi_sector;
    bio_for_each_segment(bvec, bio, i) {       /* 一个 bio 可能有多段 */
        char *buf = page_address(bvec->bv_page) + bvec->bv_offset;
        loff_t offset = (loff_t)sector << 9;   /* 扇区 → 字节 */
        if (bio_data_dir(bio) == READ)
            memcpy(buf, ramdisk_data + offset, bvec->bv_len);
        else
            memcpy(ramdisk_data + offset, buf, bvec->bv_len);
        sector += bvec->bv_len >> 9;
    }
    bio_endio(bio, 0);   /* 必须：告诉内核 bio 处理完了 */
    return 0;
}
```

初始化五步：`vmalloc(8MB)` → `register_blkdev()` → `blk_alloc_queue()` + `blk_queue_make_request()` → `alloc_disk()` + `set_capacity()` → `add_disk()`。

## 编译

```sh
export ARCH=arm CROSS_COMPILE=arm-linux-
make     # 生成 ramdisk.ko
```

产物 `ramdisk.ko`（114254 B），vermagic `3.0.8-FriendlyARM preempt mod_unload ARMv7`，2026-12-19 虚拟机编译通过。

## 上板运行（完整验证链）

```sh
insmod ramdisk.ko
dmesg | tail -3        # ramdisk: loaded, major=NNN, size=8 MB, /dev/ramdisk ready
ls -l /dev/ramdisk     # 没自动建就 mknod /dev/ramdisk b <major> 0  （注意是 b 不是 c！）

mkfs.ext2 /dev/ramdisk             # 格式化
mkdir -p /mnt/ram && mount /dev/ramdisk /mnt/ram
echo "hello ramdisk" > /mnt/ram/test.txt
cat /mnt/ram/test.txt              # 输出 hello ramdisk → 块设备跑通
sync && umount /mnt/ram
rmmod ramdisk
```

**关键点**：`/dev/ramdisk` 是块设备文件，主设备号后面是 `b`（block），不是字符设备的 `c`。这是最直观的区别。

**断电数据丢失**：内存在，数据在；掉电即无——这是 ramdisk 的正常特性，不是 bug。面试可以主动说这点。

## 目录

```
ramdisk.c       块设备驱动（make_request + bio + gendisk）
ramdisk.ko      编译好的模块
Makefile        编译脚本
README.md       本文件
```
