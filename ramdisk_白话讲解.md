# 块设备 ramdisk · 白话讲解（照着讲 30 分钟）

## 一句话开头

「前面做的密码锁是**字符设备**，这个 ramdisk 是**块设备**。两者完全是两套机制，这个项目就是 demonstrate 我会写块设备驱动——用 8MB 内存模拟一块硬盘，能格式化、能挂载、能存文件。」

## 1. 字符设备 vs 块设备（5 分钟）

| | 字符设备（keypad） | 块设备（ramdisk） |
|---|---|---|
| 访问单位 | 字节流，一个字节一个字节读 | **扇区**（512B），整块读写 |
| 能不能随机访问 | 不能，只能顺序读 | **能**，想读第几扇区读第几扇区 |
| 有没有缓存 | 没有，直接 read/write | 有 page cache，内核帮你缓存 |
| 用户接口 | `/dev/keypad`（c 设备） | `/dev/ramdisk`（**b** 设备） |
| 上层是谁 | 你的应用程序直接 read | **文件系统**（ext2/fat），你不会直接读写扇区 |
| 驱动要实现 | `file_operations` 的 read/write | `make_request` 或 `request_fn` 收 **bio** |

**关键理解**：你平时 `cat /mnt/ram/test.txt` 时，并不是直接调块设备驱动。是 ext2 文件系统把「读这个文件」翻译成「读第 N 个扇区」，包装成 `bio` 发给驱动。

## 2. bio 是什么（5 分钟）

`bio` = block I/O，内核描述一次块设备请求的结构体。里面最关键的字段：
- `bi_sector`：从哪个扇区开始
- `bi_size`：总共多少字节
- `bi_io_vec[]`：一组 `bio_vec`，每个描述「一页内存的哪一段」

**为什么用 bio_vec 而不是一个连续地址？** 因为内存是分页的，一次大 I/O 可能跨好几个不连续的页。bio_vec 把它们串起来，叫**分散/聚合 I/O（scatter-gather）**。

驱动的工作就是：遍历每个 bio_vec，把数据在「内核页」和「我的内存盘」之间搬。

## 3. 核心函数逐行讲（8 分钟）

```c
static int ramdisk_make_request(struct request_queue *q, struct bio *bio)
{
    struct bio_vec *bvec;
    sector_t sector = bio->bi_sector;      /* 起始扇区 */
    bio_for_each_segment(bvec, bio, i) {   /* 遍历每一段 */
        char *buf = page_address(bvec->bv_page) + bvec->bv_offset;
        /* ↑ 把 (页, 偏移) 换成内核能访问的虚拟地址 */
        loff_t offset = (loff_t)sector << 9;  /* 扇区号 × 512 = 字节偏移 */
        if (bio_data_dir(bio) == READ)
            memcpy(buf, ramdisk_data + offset, bvec->bv_len);  /* 读 */
        else
            memcpy(ramdisk_data + offset, buf, bvec->bv_len);  /* 写 */
        sector += bvec->bv_len >> 9;  /* 下一段从哪个扇区开始 */
    }
    bio_endio(bio, 0);   /* 必须！告诉内核这个 bio 处理完了 */
    return 0;
}
```

**三句话总结这个函数**：
1. 内核告诉我「读/写扇区 N，数据放在这些页里」
2. 我把数据 `memcpy` 到我的 8MB 内存数组里（或反过来）
3. 调 `bio_endio()` 说「办完了」

就这么简单，但这就是块设备驱动的本质。真实硬件（SD 卡、硬盘）驱动会把 memcpy 换成发命令给控制器，但 bio 那套接口完全一样。

## 4. 初始化五步（5 分钟）

```c
ramdisk_data = vmalloc(8 * 1024 * 1024);        /* 1. 申请 8MB 内存当磁盘 */
major = register_blkdev(0, "ramdisk");           /* 2. 注册块设备号 */
ramdisk_queue = blk_alloc_queue(GFP_KERNEL);     /* 3. 建请求队列 */
blk_queue_make_request(queue, ramdisk_make_request);  /* 挂上处理函数 */
ramdisk_disk = alloc_disk(1);                    /* 4. 分配 gendisk（内核眼里的"一块盘"） */
set_capacity(ramdisk_disk, RAMDISK_SECTORS);     /* 告诉内核盘多大 */
add_disk(ramdisk_disk);                          /* 5. 加入内核 → /dev/ramdisk 出现 */
```

**gendisk 是什么**：内核里代表「一块物理磁盘」的结构体。一块硬盘一个 gendisk，分区是它的子设备。我这个 ramdisk 就是一个 gendisk。

## 5. 面试常问 & 怎么答（7 分钟）

**Q1：块设备和字符设备最本质的区别？**
> 访问单位不同：字符设备是字节流，块设备是固定大小的块（512B 扇区）。块设备支持随机访问、有内核缓存、上面跑文件系统；字符设备没有这些。驱动接口也不同：字符设备实现 file_operations，块设备收 bio。

**Q2：为什么用户不直接读写块设备，要过文件系统？**
> 因为块设备只认「扇区号」，人没法用。文件系统把文件翻译成扇区、管理空闲空间、处理元数据。你可以 `dd if=/dev/ramdisk` 直接读原始扇区，但没人这么用。

**Q3：bio 是什么，为什么要有 bio_vec？**
> bio 是内核描述一次块 I/O 的结构。内存是分页的，一次大 I/O 的数据可能散落在多个不连续的页里，bio_vec 数组记录每个页和偏移，驱动遍历它做分散/聚合传输。

**Q4：为什么调 bio_endio()？不调会怎样？**
>  bio_endio 告诉上层「这个 bio 完成了」。不调的话，发起 I/O 的进程会永远卡在等待队列里（`D` 状态），系统看起来像卡死。

**Q5：断电后数据还在吗？**
> 不在，这是 ramdisk，数据全在内存里，掉电丢失。真实块设备驱动会把数据写到硬件介质。这个特性反而证明了它是真的块设备在跑——文件系统完整走了一遍 mkfs/mount/read/write。

## 6. 收尾一句（2 分钟）

「这个项目证明了我不只会写字符设备。bio、请求队列、gendisk、文件系统挂载这条链我完整走过一遍，真实硬件驱动无非是把 memcpy 换成控制器命令，机制是一样的。」

---

**上板验证时留意**：`ls -l /dev/ramdisk` 显示的是 `brw-r--r--`，开头是 **b**（block），这就是块设备的铁证。截图留着。
