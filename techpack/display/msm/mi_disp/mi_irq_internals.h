/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef _MI_IRQ_INTERNALS_H_
#define _MI_IRQ_INTERNALS_H_

#include <linux/irq.h>
#include <linux/irqdesc.h>

/* Same values as kernel/irq/internals.h, which modules cannot include */
#define istate core_internal_state__do_not_mess_with_it
#define IRQS_PENDING	0x00000200

static inline bool irq_settings_is_level(struct irq_desc *desc)
{
	return desc->status_use_accessors & IRQ_LEVEL;
}

#endif
