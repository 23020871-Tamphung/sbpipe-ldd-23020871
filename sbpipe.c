// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/uaccess.h>
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/mm.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include <linux/poll.h>
#include <linux/sched.h>
#include <linux/string.h>

#define DEVICE_NAME      "sbpipe"
#define DEVICE_COUNT     2
#define MAX_ATOMIC_WRITE 64
#define MAX_CAPACITY     (1024 * 1024)

static unsigned int capacity = 4096;
module_param(capacity, uint, 0444);
MODULE_PARM_DESC(capacity, "Ring buffer capacity in bytes (64..1048576)");

struct sbpipe_device {
    struct cdev cdev;
    dev_t devt;
    char *buffer;
    size_t capacity;
    size_t head;
    size_t tail;
    size_t count;
    spinlock_t lock;
    struct mutex read_mutex;
    wait_queue_head_t read_queue;
    wait_queue_head_t write_queue;
    unsigned int writers;
};

static struct sbpipe_device devices[DEVICE_COUNT];
static dev_t first_dev;
static struct class *sbpipe_class;

static bool sbpipe_read_ready(struct sbpipe_device *dev)
{
    return READ_ONCE(dev->count) > 0 || READ_ONCE(dev->writers) == 0;
}

static bool sbpipe_write_ready(struct sbpipe_device *dev, size_t required)
{
    return READ_ONCE(dev->count) <= dev->capacity - required;
}

static void sbpipe_ring_write(struct sbpipe_device *dev,
                              const char *src, size_t len)
{
    size_t first = min(len, dev->capacity - dev->tail);
    memcpy(dev->buffer + dev->tail, src, first);
    if (len > first)
        memcpy(dev->buffer, src + first, len - first);
    dev->tail = (dev->tail + len) % dev->capacity;
    dev->count += len;
}

static void sbpipe_ring_peek(struct sbpipe_device *dev,
                             char *dst, size_t len)
{
    size_t first = min(len, dev->capacity - dev->head);
    memcpy(dst, dev->buffer + dev->head, first);
    if (len > first)
        memcpy(dst + first, dev->buffer, len - first);
}

static void sbpipe_ring_consume(struct sbpipe_device *dev, size_t len)
{
    dev->head = (dev->head + len) % dev->capacity;
    dev->count -= len;
}

static int sbpipe_open(struct inode *inode, struct file *filp)
{
    struct sbpipe_device *dev;
    unsigned long flags;

    dev = container_of(inode->i_cdev, struct sbpipe_device, cdev);
    filp->private_data = dev;
    stream_open(inode, filp);

    if (filp->f_mode & FMODE_WRITE) {
        spin_lock_irqsave(&dev->lock, flags);
        dev->writers++;
        spin_unlock_irqrestore(&dev->lock, flags);
        wake_up_interruptible(&dev->read_queue);
    }

    pr_info("sbpipe: opened minor=%u\n", iminor(inode));
    return 0;
}

static int sbpipe_release(struct inode *inode, struct file *filp)
{
    struct sbpipe_device *dev = filp->private_data;
    unsigned long flags;

    if (filp->f_mode & FMODE_WRITE) {
        spin_lock_irqsave(&dev->lock, flags);
        if (dev->writers > 0)
            dev->writers--;
        spin_unlock_irqrestore(&dev->lock, flags);
        wake_up_interruptible(&dev->read_queue);
    }

    pr_info("sbpipe: released minor=%u\n", iminor(inode));
    return 0;
}

static ssize_t sbpipe_read(struct file *filp, char __user *buf,
                           size_t count, loff_t *ppos)
{
    struct sbpipe_device *dev = filp->private_data;
    char *tmp;
    size_t n;
    unsigned long flags;
    int ret;

    (void)ppos;
    if (count == 0)
        return 0;

    ret = mutex_lock_interruptible(&dev->read_mutex);
    if (ret)
        return -ERESTARTSYS;

    tmp = kmalloc(min(count, dev->capacity), GFP_KERNEL);
    if (!tmp) {
        mutex_unlock(&dev->read_mutex);
        return -ENOMEM;
    }

    while (1) {
        spin_lock_irqsave(&dev->lock, flags);

        if (dev->count > 0) {
            n = min(count, dev->count);
            sbpipe_ring_peek(dev, tmp, n);
            spin_unlock_irqrestore(&dev->lock, flags);

            if (copy_to_user(buf, tmp, n)) {
                kfree(tmp);
                mutex_unlock(&dev->read_mutex);
                return -EFAULT;
            }

            spin_lock_irqsave(&dev->lock, flags);
            sbpipe_ring_consume(dev, n);
            spin_unlock_irqrestore(&dev->lock, flags);

            wake_up_interruptible(&dev->write_queue);
            kfree(tmp);
            mutex_unlock(&dev->read_mutex);
            return n;
        }

        if (dev->writers == 0) {
            spin_unlock_irqrestore(&dev->lock, flags);
            kfree(tmp);
            mutex_unlock(&dev->read_mutex);
            return 0; /* EOF */
        }

        spin_unlock_irqrestore(&dev->lock, flags);

        if (filp->f_flags & O_NONBLOCK) {
            kfree(tmp);
            mutex_unlock(&dev->read_mutex);
            return -EAGAIN;
        }

        ret = wait_event_interruptible(dev->read_queue,
                                       sbpipe_read_ready(dev));
        if (ret) {
            kfree(tmp);
            mutex_unlock(&dev->read_mutex);
            return -ERESTARTSYS;
        }
    }
}

static ssize_t sbpipe_write(struct file *filp, const char __user *buf,
                            size_t count, loff_t *ppos)
{
    struct sbpipe_device *dev = filp->private_data;
    char tmp[MAX_ATOMIC_WRITE];
    size_t n;
    unsigned long flags;
    int ret;

    (void)ppos;
    if (count == 0)
        return 0;

    n = min(count, (size_t)MAX_ATOMIC_WRITE);
    if (copy_from_user(tmp, buf, n))
        return -EFAULT;

    while (1) {
        spin_lock_irqsave(&dev->lock, flags);

        if (dev->capacity - dev->count >= n) {
            sbpipe_ring_write(dev, tmp, n);
            spin_unlock_irqrestore(&dev->lock, flags);
            wake_up_interruptible(&dev->read_queue);
            return n;
        }

        spin_unlock_irqrestore(&dev->lock, flags);

        if (filp->f_flags & O_NONBLOCK)
            return -EAGAIN;

        ret = wait_event_interruptible(dev->write_queue,
                                       sbpipe_write_ready(dev, n));
        if (ret)
            return -ERESTARTSYS;
    }
}

static __poll_t sbpipe_poll(struct file *filp, poll_table *wait)
{
    struct sbpipe_device *dev = filp->private_data;
    __poll_t mask = 0;
    unsigned long flags;

    poll_wait(filp, &dev->read_queue, wait);
    poll_wait(filp, &dev->write_queue, wait);

    spin_lock_irqsave(&dev->lock, flags);
    if (dev->count > 0)
        mask |= EPOLLIN | EPOLLRDNORM;
    if (dev->count < dev->capacity)
        mask |= EPOLLOUT | EPOLLWRNORM;
    spin_unlock_irqrestore(&dev->lock, flags);

    return mask;
}

static const struct file_operations sbpipe_fops = {
    .owner   = THIS_MODULE,
    .open    = sbpipe_open,
    .release = sbpipe_release,
    .read    = sbpipe_read,
    .write   = sbpipe_write,
    .poll    = sbpipe_poll,
    .llseek  = no_llseek,
};

static int __init sbpipe_init(void)
{
    int ret, i;
    int bufs_done = 0;
    int devs_done = 0;
    struct device *node;

    if (capacity < MAX_ATOMIC_WRITE || capacity > MAX_CAPACITY) {
        pr_err("sbpipe: invalid capacity=%u\n", capacity);
        return -EINVAL;
    }

    for (i = 0; i < DEVICE_COUNT; i++) {
        devices[i].capacity = capacity;
        devices[i].head = 0;
        devices[i].tail = 0;
        devices[i].count = 0;
        devices[i].writers = 0;
        spin_lock_init(&devices[i].lock);
        mutex_init(&devices[i].read_mutex);
        init_waitqueue_head(&devices[i].read_queue);
        init_waitqueue_head(&devices[i].write_queue);

        devices[i].buffer = kvzalloc(capacity, GFP_KERNEL);
        if (!devices[i].buffer) {
            ret = -ENOMEM;
            goto err_buffers;
        }
        bufs_done++;
    }

    ret = alloc_chrdev_region(&first_dev, 0, DEVICE_COUNT, DEVICE_NAME);
    if (ret < 0)
        goto err_buffers;

    /* Kernel 5.15 yeu cau 2 tham so: THIS_MODULE, DEVICE_NAME */
    sbpipe_class = class_create(THIS_MODULE, DEVICE_NAME);
    if (IS_ERR(sbpipe_class)) {
        ret = PTR_ERR(sbpipe_class);
        goto err_region;
    }

    for (i = 0; i < DEVICE_COUNT; i++) {
        devices[i].devt = MKDEV(MAJOR(first_dev), MINOR(first_dev) + i);
        cdev_init(&devices[i].cdev, &sbpipe_fops);
        devices[i].cdev.owner = THIS_MODULE;

        ret = cdev_add(&devices[i].cdev, devices[i].devt, 1);
        if (ret < 0)
            goto err_devices;

        node = device_create(sbpipe_class, NULL, devices[i].devt,
                             NULL, "sbpipe%d", i);
        if (IS_ERR(node)) {
            ret = PTR_ERR(node);
            cdev_del(&devices[i].cdev);
            goto err_devices;
        }
        devs_done++;
    }

    pr_info("sbpipe: registered major=%u count=%d capacity=%u\n",
            MAJOR(first_dev), DEVICE_COUNT, capacity);
    return 0;

err_devices:
    while (--devs_done >= 0) {
        device_destroy(sbpipe_class, devices[devs_done].devt);
        cdev_del(&devices[devs_done].cdev);
    }
    class_destroy(sbpipe_class);
err_region:
    unregister_chrdev_region(first_dev, DEVICE_COUNT);
err_buffers:
    while (--bufs_done >= 0) {
        kvfree(devices[bufs_done].buffer);
        devices[bufs_done].buffer = NULL;
    }
    return ret;
}

static void __exit sbpipe_exit(void)
{
    int i;
    for (i = DEVICE_COUNT - 1; i >= 0; i--) {
        device_destroy(sbpipe_class, devices[i].devt);
        cdev_del(&devices[i].cdev);
        kvfree(devices[i].buffer);
        devices[i].buffer = NULL;
    }
    class_destroy(sbpipe_class);
    unregister_chrdev_region(first_dev, DEVICE_COUNT);
    pr_info("sbpipe: module removed\n");
}

module_init(sbpipe_init);
module_exit(sbpipe_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Phung Khac Tam");
MODULE_DESCRIPTION("Concurrent stream character pipe driver");
