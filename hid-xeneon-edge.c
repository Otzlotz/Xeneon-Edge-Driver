// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * HID driver for the Corsair Xeneon Edge control channel (1b1c:1d0d)
 *
 * The picture and the touchscreen of the Edge are handled by the generic
 * kernel drivers (DRM and hid-multitouch). What is missing is brightness
 * control. This driver registers the panel as a regular backlight device,
 * /sys/class/backlight/xeneon_edge, and exposes two more picture settings as
 * attributes of the HID device: contrast and panel_brightness.
 *
 * The protocol is described in PROTOCOL.md, section 6.
 */

#include <linux/backlight.h>
#include <linux/completion.h>
#include <linux/device.h>
#include <linux/hid.h>
#include <linux/jiffies.h>
#include <linux/kstrtox.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/version.h>

#define USB_VENDOR_ID_CORSAIR		0x1b1c
#define USB_DEVICE_ID_XENEON_EDGE	0x1d0d

#define XE_REPORT_ID		0x01
#define XE_REPORT_SIZE		64	/* including the report ID */
#define XE_CMD_OFFSET		1
#define XE_DATA_OFFSET		6
#define XE_TIMEOUT_MS		500

#define XE_CMD_GET_PARAMS	0x0e
#define XE_CMD_SET_PARAM	0x0f

#define XE_GROUP_PICTURE	0x02
#define XE_MAX_VALUE		100

/* Item numbers in a SET_PARAM request. */
enum xe_item {
	XE_ITEM_BACKLIGHT	= 0x00,
	XE_ITEM_CONTRAST	= 0x01,
	XE_ITEM_BRIGHTNESS	= 0x02,
};

/* Positions in a GET_PARAMS reply; the order differs from enum xe_item. */
enum xe_param {
	XE_PARAM_BRIGHTNESS	= XE_DATA_OFFSET,
	XE_PARAM_BACKLIGHT,
	XE_PARAM_CONTRAST,
};

struct xe_device {
	struct hid_device *hdev;
	struct backlight_device *backlight;

	struct mutex lock;	/* one request at a time; protects tx */
	u8 *tx;			/* separate allocation, used for DMA */

	spinlock_t rx_lock;	/* protects rx and pending_cmd */
	u8 rx[XE_REPORT_SIZE];
	u8 pending_cmd;		/* 0 when no reply is expected */
	struct completion reply;
};

/* Sends xe->tx and waits for the reply that echoes its command byte. */
static int xe_transfer(struct xe_device *xe)
{
	struct hid_device *hdev = xe->hdev;
	unsigned long flags;
	int ret;

	lockdep_assert_held(&xe->lock);

	spin_lock_irqsave(&xe->rx_lock, flags);
	reinit_completion(&xe->reply);
	xe->pending_cmd = xe->tx[XE_CMD_OFFSET];
	spin_unlock_irqrestore(&xe->rx_lock, flags);

	ret = hid_hw_output_report(hdev, xe->tx, XE_REPORT_SIZE);
	/* No interrupt OUT endpoint: use the control endpoint, like hidraw. */
	if (ret == -ENOSYS)
		ret = hid_hw_raw_request(hdev, XE_REPORT_ID, xe->tx,
					 XE_REPORT_SIZE, HID_OUTPUT_REPORT,
					 HID_REQ_SET_REPORT);
	if (ret >= 0)
		ret = wait_for_completion_timeout(&xe->reply,
				msecs_to_jiffies(XE_TIMEOUT_MS)) ? 0 : -ETIMEDOUT;

	spin_lock_irqsave(&xe->rx_lock, flags);
	xe->pending_cmd = 0;
	spin_unlock_irqrestore(&xe->rx_lock, flags);

	return ret;
}

static int xe_get(struct xe_device *xe, enum xe_param param)
{
	int ret;

	mutex_lock(&xe->lock);
	memset(xe->tx, 0, XE_REPORT_SIZE);
	xe->tx[0] = XE_REPORT_ID;
	xe->tx[XE_CMD_OFFSET] = XE_CMD_GET_PARAMS;
	ret = xe_transfer(xe);
	if (!ret)
		ret = min_t(int, xe->rx[param], XE_MAX_VALUE);
	mutex_unlock(&xe->lock);

	return ret;
}

static int xe_set(struct xe_device *xe, enum xe_item item, u8 value)
{
	int ret;

	mutex_lock(&xe->lock);
	memset(xe->tx, 0, XE_REPORT_SIZE);
	xe->tx[0] = XE_REPORT_ID;
	xe->tx[XE_CMD_OFFSET] = XE_CMD_SET_PARAM;
	xe->tx[XE_DATA_OFFSET] = XE_GROUP_PICTURE;
	xe->tx[XE_DATA_OFFSET + 1] = item;
	xe->tx[XE_DATA_OFFSET + 2] = value;
	ret = xe_transfer(xe);
	mutex_unlock(&xe->lock);

	return ret;
}

static int xe_raw_event(struct hid_device *hdev, struct hid_report *report,
			u8 *data, int size)
{
	struct xe_device *xe = hid_get_drvdata(hdev);
	unsigned long flags;

	if (size < XE_REPORT_SIZE || data[0] != XE_REPORT_ID)
		return 0;

	spin_lock_irqsave(&xe->rx_lock, flags);
	if (xe->pending_cmd && data[XE_CMD_OFFSET] == xe->pending_cmd) {
		memcpy(xe->rx, data, XE_REPORT_SIZE);
		xe->pending_cmd = 0;
		complete(&xe->reply);
	}
	spin_unlock_irqrestore(&xe->rx_lock, flags);

	return 0;	/* hidraw users still get the report */
}

/* Backlight device */

static int xe_backlight_update_status(struct backlight_device *bd)
{
	return xe_set(bl_get_data(bd), XE_ITEM_BACKLIGHT, bd->props.brightness);
}

static int xe_backlight_get_brightness(struct backlight_device *bd)
{
	return xe_get(bl_get_data(bd), XE_PARAM_BACKLIGHT);
}

/*
 * The panel cannot be matched to a display device from here. Without this
 * callback, blanking any screen would write the last brightness again and
 * undo a change made in the on-screen menu.
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 10, 0)
static bool xe_backlight_controls_device(struct backlight_device *bd,
					 struct device *display_dev)
{
	return false;
}
#else
static int xe_backlight_check_fb(struct backlight_device *bd,
				 struct fb_info *info)
{
	return 0;
}
#endif

static const struct backlight_ops xe_backlight_ops = {
	.update_status	= xe_backlight_update_status,
	.get_brightness	= xe_backlight_get_brightness,
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 10, 0)
	.controls_device = xe_backlight_controls_device,
#else
	.check_fb	= xe_backlight_check_fb,
#endif
};

/* Attributes of the HID device */

static ssize_t xe_show(struct device *dev, char *buf, enum xe_param param)
{
	int ret = xe_get(hid_get_drvdata(to_hid_device(dev)), param);

	return ret < 0 ? ret : sysfs_emit(buf, "%d\n", ret);
}

static ssize_t xe_store(struct device *dev, const char *buf, size_t count,
			enum xe_item item)
{
	u8 value;
	int ret;

	ret = kstrtou8(buf, 10, &value);
	if (ret)
		return ret;
	if (value > XE_MAX_VALUE)
		return -EINVAL;

	ret = xe_set(hid_get_drvdata(to_hid_device(dev)), item, value);
	return ret ? ret : count;
}

static ssize_t contrast_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	return xe_show(dev, buf, XE_PARAM_CONTRAST);
}

static ssize_t contrast_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	return xe_store(dev, buf, count, XE_ITEM_CONTRAST);
}
static DEVICE_ATTR_RW(contrast);

/* What iCUE calls "Brightness"; independent of the backlight. */
static ssize_t panel_brightness_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	return xe_show(dev, buf, XE_PARAM_BRIGHTNESS);
}

static ssize_t panel_brightness_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	return xe_store(dev, buf, count, XE_ITEM_BRIGHTNESS);
}
static DEVICE_ATTR_RW(panel_brightness);

static struct attribute *xe_attrs[] = {
	&dev_attr_contrast.attr,
	&dev_attr_panel_brightness.attr,
	NULL
};
ATTRIBUTE_GROUPS(xe);

static int xe_probe(struct hid_device *hdev, const struct hid_device_id *id)
{
	struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.max_brightness = XE_MAX_VALUE,
	};
	struct xe_device *xe;
	int ret;

	xe = devm_kzalloc(&hdev->dev, sizeof(*xe), GFP_KERNEL);
	if (!xe)
		return -ENOMEM;
	xe->tx = devm_kzalloc(&hdev->dev, XE_REPORT_SIZE, GFP_KERNEL);
	if (!xe->tx)
		return -ENOMEM;

	xe->hdev = hdev;
	mutex_init(&xe->lock);
	spin_lock_init(&xe->rx_lock);
	init_completion(&xe->reply);
	hid_set_drvdata(hdev, xe);

	ret = hid_parse(hdev);
	if (ret)
		return ret;

	ret = hid_hw_start(hdev, HID_CONNECT_HIDRAW);
	if (ret)
		return ret;

	ret = hid_hw_open(hdev);
	if (ret)
		goto err_stop;

	/* Replies must be delivered while probe is still running. */
	hid_device_io_start(hdev);

	ret = xe_get(xe, XE_PARAM_BACKLIGHT);
	if (ret < 0) {
		/* Reads go to the panel, so this corrects itself later. */
		hid_warn(hdev, "cannot read the backlight level: %d\n", ret);
		ret = XE_MAX_VALUE;
	}
	props.brightness = ret;

	xe->backlight = backlight_device_register("xeneon_edge", &hdev->dev, xe,
						  &xe_backlight_ops, &props);
	if (IS_ERR(xe->backlight)) {
		ret = PTR_ERR(xe->backlight);
		hid_err(hdev, "cannot register the backlight: %d\n", ret);
		goto err_close;
	}

	return 0;

err_close:
	hid_hw_close(hdev);
err_stop:
	hid_hw_stop(hdev);
	return ret;
}

static void xe_remove(struct hid_device *hdev)
{
	struct xe_device *xe = hid_get_drvdata(hdev);

	backlight_device_unregister(xe->backlight);
	hid_hw_close(hdev);
	hid_hw_stop(hdev);
}

static const struct hid_device_id xe_id_table[] = {
	{ HID_USB_DEVICE(USB_VENDOR_ID_CORSAIR, USB_DEVICE_ID_XENEON_EDGE) },
	{ }
};
MODULE_DEVICE_TABLE(hid, xe_id_table);

static struct hid_driver xe_driver = {
	.name		= "xeneon-edge",
	.id_table	= xe_id_table,
	.probe		= xe_probe,
	.remove		= xe_remove,
	.raw_event	= xe_raw_event,
	.driver = {
		.dev_groups = xe_groups,
	},
};
module_hid_driver(xe_driver);

MODULE_DESCRIPTION("Corsair Xeneon Edge backlight driver");
MODULE_LICENSE("GPL");
