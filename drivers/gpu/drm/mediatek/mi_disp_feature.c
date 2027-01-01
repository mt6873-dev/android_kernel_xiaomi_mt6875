// SPDX-License-Identifier: GPL-2.0
/*
 * mi_disp_feature: /dev/mi_display/disp_feature bridge for on-screen FOD
 *
 * SurfaceFlinger reports fingerprint sessions here, not finger presses.
 * Leave whole-panel HBM to the MTK CRTC so it stays in sync with the
 * display commit and the panel's HBM state.
 */

#define pr_fmt(fmt) "mi_disp_feature: " fmt

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/slab.h>
#include <linux/poll.h>
#include <linux/wait.h>
#include <linux/uaccess.h>
#include <linux/ioctl.h>
#include <linux/errno.h>
#include <linux/types.h>

#define MI_DISP_CLASS_NAME	"mi_display"
#define MI_DISP_DEV_NAME	"disp_feature"

/* feature ids used by SurfaceFlinger */
#define MI_DISP_FEATURE_LOW_BRIGHTNESS_FOD	0x0B
#define MI_DISP_FEATURE_FP_STATUS		0x0C

struct mi_disp_base {
	__u32 flag;
	__u32 disp_id;
};

struct mi_disp_feature_req {
	struct mi_disp_base base;
	__u32 feature_id;
	__s32 feature_val;
	__u32 tx_len;
	__u64 tx_ptr;
	__u32 rx_len;
	__u64 rx_ptr;
};

struct mi_disp_brightness_req {
	struct mi_disp_base base;
	__u32 brightness;
	__u32 brightness_clone;
};

struct mi_disp_event_req {
	struct mi_disp_base base;
	__u32 type;
};

struct mi_disp_version {
	struct mi_disp_base base;
	__u32 version;
};

#define MI_DISP_IOCTL_VERSION		_IOR('D', 0x00, struct mi_disp_version)
#define MI_DISP_IOCTL_SET_FEATURE	_IOWR('D', 0x01, struct mi_disp_feature_req)
#define MI_DISP_IOCTL_REGISTER_EVENT	_IOW('D', 0x07, struct mi_disp_event_req)
#define MI_DISP_IOCTL_DEREGISTER_EVENT	_IOW('D', 0x08, struct mi_disp_event_req)
#define MI_DISP_IOCTL_GET_BRIGHTNESS	_IOR('D', 0x0B, struct mi_disp_brightness_req)
#define MI_DISP_IOCTL_SET_BRIGHTNESS	_IOW('D', 0x0C, struct mi_disp_brightness_req)
#define MI_DISP_IOCTL_SET_COUNT_INFO	_IOWR('D', 0x0D, struct mi_disp_feature_req)
#define MI_DISP_IOCTL_GET_FEATURE	_IOWR('D', 0x0F, struct mi_disp_feature_req)

static dev_t mi_dev;
static struct cdev mi_cdev;
static struct class *mi_class;
static struct device *mi_device;

static DECLARE_WAIT_QUEUE_HEAD(mi_event_wq);

static const char *mi_fp_session_name(int status)
{
	switch (status) {
	case 1:
		return "enroll_start";
	case 2:
		return "enroll_complete";
	case 3:
		return "auth_start";
	case 4:
		return "auth_end_or_cancel";
	default:
		return "unknown";
	}
}

static long mi_disp_ioctl(struct file *file, unsigned int cmd,
			  unsigned long arg)
{
	struct mi_disp_feature_req freq;
	struct mi_disp_brightness_req breq;
	struct mi_disp_event_req ereq;
	struct mi_disp_version vreq;
	void __user *uarg = (void __user *)arg;

	if (_IOC_TYPE(cmd) != 'D')
		return -ENOTTY;

	switch (cmd) {
	case MI_DISP_IOCTL_VERSION:
		if (_IOC_SIZE(cmd) < sizeof(vreq))
			return -EINVAL;
		memset(&vreq, 0, sizeof(vreq));
		vreq.version = 1;
		if (copy_to_user(uarg, &vreq, sizeof(vreq)))
			return -EFAULT;
		return 0;

	case MI_DISP_IOCTL_SET_FEATURE:
		if (_IOC_SIZE(cmd) < sizeof(freq))
			return -EINVAL;
		if (copy_from_user(&freq, uarg, sizeof(freq)))
			return -EFAULT;
		if (freq.feature_id == MI_DISP_FEATURE_FP_STATUS) {
			pr_info_ratelimited("set feature id=0x%x val=%d session=%s\n",
					    freq.feature_id, freq.feature_val,
					    mi_fp_session_name(freq.feature_val));
			return 0;
		}
		pr_info_ratelimited("set feature id=0x%x val=%d\n",
				    freq.feature_id, freq.feature_val);
		if (freq.feature_id == MI_DISP_FEATURE_LOW_BRIGHTNESS_FOD)
			pr_info_ratelimited("low brightness fod, skip\n");
		return 0;

	case MI_DISP_IOCTL_GET_FEATURE:
		if (_IOC_SIZE(cmd) < sizeof(freq))
			return -EINVAL;
		if (copy_from_user(&freq, uarg, sizeof(freq)))
			return -EFAULT;
		freq.rx_len = 0;
		freq.rx_ptr = 0;
		if (copy_to_user(uarg, &freq, sizeof(freq)))
			return -EFAULT;
		return 0;

	case MI_DISP_IOCTL_GET_BRIGHTNESS:
		if (_IOC_SIZE(cmd) < sizeof(breq))
			return -EINVAL;
		memset(&breq, 0, sizeof(breq));
		breq.brightness = 0x7ff;
		breq.brightness_clone = 0x7ff;
		if (copy_to_user(uarg, &breq, sizeof(breq)))
			return -EFAULT;
		return 0;

	case MI_DISP_IOCTL_SET_BRIGHTNESS:
		if (_IOC_SIZE(cmd) < sizeof(breq))
			return -EINVAL;
		if (copy_from_user(&breq, uarg, sizeof(breq)))
			return -EFAULT;
		return 0;

	case MI_DISP_IOCTL_SET_COUNT_INFO:
		if (_IOC_SIZE(cmd) < sizeof(freq))
			return -EINVAL;
		if (copy_from_user(&freq, uarg, sizeof(freq)))
			return -EFAULT;
		return 0;

	case MI_DISP_IOCTL_REGISTER_EVENT:
	case MI_DISP_IOCTL_DEREGISTER_EVENT:
		if (_IOC_SIZE(cmd) < sizeof(ereq))
			return -EINVAL;
		if (copy_from_user(&ereq, uarg, sizeof(ereq)))
			return -EFAULT;
		return 0;

	default:
		pr_info_ratelimited("unknown ioctl 0x%x\n", cmd);
		return 0;
	}
}

static ssize_t mi_disp_read(struct file *file, char __user *buf,
			    size_t count, loff_t *ppos)
{
	return -EAGAIN;
}

static unsigned int mi_disp_poll(struct file *file, poll_table *wait)
{
	poll_wait(file, &mi_event_wq, wait);
	return 0;
}

static int mi_disp_open(struct inode *inode, struct file *file)
{
	return 0;
}

static int mi_disp_release(struct inode *inode, struct file *file)
{
	return 0;
}

static const struct file_operations mi_disp_fops = {
	.owner		= THIS_MODULE,
	.open		= mi_disp_open,
	.release	= mi_disp_release,
	.read		= mi_disp_read,
	.poll		= mi_disp_poll,
	.unlocked_ioctl	= mi_disp_ioctl,
};

static char *mi_disp_devnode(struct device *dev, umode_t *mode)
{
	if (mode)
		*mode = 0660;

	return kasprintf(GFP_KERNEL, "%s/%s", MI_DISP_CLASS_NAME, dev_name(dev));
}

static int __init mi_disp_feature_init(void)
{
	int ret;

	ret = alloc_chrdev_region(&mi_dev, 0, 1, MI_DISP_DEV_NAME);
	if (ret < 0) {
		pr_err("alloc_chrdev_region failed: %d\n", ret);
		return ret;
	}

	cdev_init(&mi_cdev, &mi_disp_fops);
	mi_cdev.owner = THIS_MODULE;
	ret = cdev_add(&mi_cdev, mi_dev, 1);
	if (ret < 0) {
		pr_err("cdev_add failed: %d\n", ret);
		goto err_chrdev;
	}

	mi_class = class_create(THIS_MODULE, MI_DISP_CLASS_NAME);
	if (IS_ERR(mi_class)) {
		ret = PTR_ERR(mi_class);
		pr_err("class_create failed: %d\n", ret);
		goto err_cdev;
	}
	mi_class->devnode = mi_disp_devnode;

	mi_device = device_create(mi_class, NULL, mi_dev, NULL, MI_DISP_DEV_NAME);
	if (IS_ERR(mi_device)) {
		ret = PTR_ERR(mi_device);
		pr_err("device_create failed: %d\n", ret);
		goto err_class;
	}

	pr_info("FOD bridge ready at /dev/%s/%s\n",
		MI_DISP_CLASS_NAME, MI_DISP_DEV_NAME);
	return 0;

err_class:
	class_destroy(mi_class);
err_cdev:
	cdev_del(&mi_cdev);
err_chrdev:
	unregister_chrdev_region(mi_dev, 1);
	return ret;
}

static void __exit mi_disp_feature_exit(void)
{
	device_destroy(mi_class, mi_dev);
	class_destroy(mi_class);
	cdev_del(&mi_cdev);
	unregister_chrdev_region(mi_dev, 1);
}

module_init(mi_disp_feature_init);
module_exit(mi_disp_feature_exit);

MODULE_DESCRIPTION("mi_display feature node FOD bridge");
MODULE_LICENSE("GPL v2");
