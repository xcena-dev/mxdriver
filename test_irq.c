// SPDX-License-Identifier: GPL-2.0

#include "mx_dma.h"
#include "test_irq.h"

#define TEST_IRQ_MSI_VECTOR_COUNT	8
#define TEST_IRQ_MSI_VECTOR		7

static irqreturn_t test_irq_handler(int irq, void *data)
{
	struct mx_pci_dev *mx_pdev = data;

	atomic_inc(&mx_pdev->test_irq_count);
	return IRQ_HANDLED;
}

int test_irq_enable_msi(struct pci_dev *pdev)
{
	int ret = pci_alloc_irq_vectors(pdev, 1, TEST_IRQ_MSI_VECTOR_COUNT, PCI_IRQ_MSI);

	if (ret < 0)
		ret = pci_alloc_irq_vectors(pdev, 1, 1, PCI_IRQ_MSI);
	return ret < 0 ? ret : 0;
}

void test_irq_request(struct mx_pci_dev *mx_pdev)
{
	struct pci_dev *pdev = mx_pdev->pdev;
	int irq = pci_irq_vector(pdev, TEST_IRQ_MSI_VECTOR);

	if (irq < 0) {
		dev_dbg(&pdev->dev, "Test MSI vector %d is not allocated\n", TEST_IRQ_MSI_VECTOR);
		return;
	}
	if (request_irq(irq, test_irq_handler, 0, MXDMA_NODE_NAME "_test_irq", mx_pdev)) {
		dev_warn(&pdev->dev, "Failed to request the test MSI vector %d\n", TEST_IRQ_MSI_VECTOR);
		return;
	}
	mx_pdev->test_irq_requested = true;
}

void test_irq_free(struct mx_pci_dev *mx_pdev)
{
	if (!mx_pdev->test_irq_requested)
		return;
	free_irq(pci_irq_vector(mx_pdev->pdev, TEST_IRQ_MSI_VECTOR), mx_pdev);
	mx_pdev->test_irq_requested = false;
}

static ssize_t irq_count_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct mx_pci_dev *mx_pdev = dev_get_drvdata(dev);

	if (!mx_pdev || !mx_pdev->test_irq_requested)
		return -ENODEV;
	return sysfs_emit(buf, "%d\n", atomic_read(&mx_pdev->test_irq_count));
}
static DEVICE_ATTR_RO(irq_count);

static struct attribute *test_irq_attrs[] = {
	&dev_attr_irq_count.attr,
	NULL,
};

const struct attribute_group test_irq_group = {
	.name = "test_irq",
	.attrs = test_irq_attrs,
};
