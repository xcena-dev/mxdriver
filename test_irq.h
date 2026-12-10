/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MX_DMA_TEST_IRQ_H
#define _MX_DMA_TEST_IRQ_H

#include <linux/pci.h>
#include <linux/sysfs.h>

struct mx_pci_dev;

#ifdef MX_DMA_TEST_IRQ
int test_irq_enable_msi(struct pci_dev *pdev);
void test_irq_request(struct mx_pci_dev *mx_pdev);
void test_irq_free(struct mx_pci_dev *mx_pdev);
extern const struct attribute_group test_irq_group;
#else
static inline int test_irq_enable_msi(struct pci_dev *pdev)
{
	return pci_enable_msi(pdev);
}

static inline void test_irq_request(struct mx_pci_dev *mx_pdev)
{
}

static inline void test_irq_free(struct mx_pci_dev *mx_pdev)
{
}
#endif

#endif
