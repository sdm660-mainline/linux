// SPDX-License-Identifier: GPL-2.0

/* Copyright (c) 2012-2018, The Linux Foundation. All rights reserved.
 * Copyright (C) 2018-2024 Linaro Ltd.
 */

#include <linux/delay.h>
#include <linux/io.h>
#include <linux/pm_runtime.h>
#include <linux/types.h>

#include "ipa.h"
#include "ipa_interrupt.h"
#include "ipa_power.h"
#include "ipa_reg.h"
#include "ipa_uc.h"

/**
 * DOC:  The IPA embedded microcontroller
 *
 * The IPA incorporates a microcontroller that is able to do some additional
 * handling/offloading of network activity.  The current code makes
 * essentially no use of the microcontroller, but it still requires some
 * initialization.  It needs to be notified in the event the AP crashes.
 *
 * The microcontroller can generate two interrupts to the AP.  One interrupt
 * is used to indicate that a response to a request from the AP is available.
 * The other is used to notify the AP of the occurrence of an event.  In
 * addition, the AP can interrupt the microcontroller by writing a register.
 *
 * A 128 byte block of structured memory within the IPA SRAM is used together
 * with these interrupts to implement the communication interface between the
 * AP and the IPA microcontroller.  Each side writes data to the shared area
 * before interrupting its peer, which will read the written data in response
 * to the interrupt.  Some information found in the shared area is currently
 * unused.  All remaining space in the shared area is reserved, and must not
 * be read or written by the AP.
 */
/* Supports hardware interface version 0x2000 */

/* Delay to allow a the microcontroller to save state when crashing */
#define IPA_SEND_DELAY		100	/* microseconds */

/**
 * union ipa_uc_mem_area - AP/microcontroller shared memory area
 * @v2:		IPA v2.x layout; no command_param_hi, so response,
 *		response_param, event and event_param sit four bytes lower
 *		than in the v3 layout
 * @v3:		IPA v3.x layout
 *
 * A shared memory area at the base of IPA resident memory is used for
 * communication with the microcontroller.  The region is 128 bytes in
 * size, but only the first 40 bytes (structured this way) are used.
 *
 * The v2.x layout has no high 32 bits of command parameter, and
 * instead has an extra reserved field after event_param: response
 * through event_param therefore sit four bytes lower than in the
 * v3.x layout, while first_error_address onward are at the same
 * offsets in both arms.  The reserved fields are placed differently
 * in each arm.  Access members only through the UC_FIELD() macro,
 * which selects the arm matching the IPA version; reserved bytes
 * must not be read or written.
 */
union ipa_uc_mem_area {
	struct {
		u8 command;		/* enum ipa_uc_command */
		u8 reserved0[3];
		__le32 command_param;
		u8 response;		/* enum ipa_uc_response */
		u8 reserved1[3];
		__le32 response_param;
		u8 event;		/* enum ipa_uc_event */
		u8 reserved2[3];

		__le32 event_param;
		__le32 reserved3;
		__le32 first_error_address;
		u8 hw_state;
		u8 warning_counter;
		__le16 reserved4;
		__le16 interface_version;
		__le16 reserved5;
	} v2;
	struct {
		u8 command;		/* enum ipa_uc_command */
		u8 reserved0[3];
		__le32 command_param;
		__le32 command_param_hi;
		u8 response;		/* enum ipa_uc_response */
		u8 reserved1[3];
		__le32 response_param;
		u8 event;		/* enum ipa_uc_event */
		u8 reserved2[3];

		__le32 event_param;
		__le32 first_error_address;
		u8 hw_state;
		u8 warning_counter;
		__le16 reserved3;
		__le16 interface_version;
		__le16 reserved4;
	} v3;
};

#define UC_FIELD(_ipa, _field)					\
	(*(((_ipa)->version >= IPA_VERSION_3_0) ?		\
	   &(ipa_uc_shared(_ipa)->v3._field) :			\
	   &(ipa_uc_shared(_ipa)->v2._field)))

/** enum ipa_uc_command - commands from the AP to the microcontroller */
enum ipa_uc_command {
	IPA_UC_COMMAND_NO_OP		= 0x0,
	IPA_UC_COMMAND_UPDATE_FLAGS	= 0x1,
	IPA_UC_COMMAND_DEBUG_RUN_TEST	= 0x2,
	IPA_UC_COMMAND_DEBUG_GET_INFO	= 0x3,
	IPA_UC_COMMAND_ERR_FATAL	= 0x4,
	IPA_UC_COMMAND_CLK_GATE		= 0x5,
	IPA_UC_COMMAND_CLK_UNGATE	= 0x6,
	IPA_UC_COMMAND_MEMCPY		= 0x7,
	IPA_UC_COMMAND_RESET_PIPE	= 0x8,
	IPA_UC_COMMAND_REG_WRITE	= 0x9,
	IPA_UC_COMMAND_GSI_CH_EMPTY	= 0xa,
};

/** enum ipa_uc_response - microcontroller response codes */
enum ipa_uc_response {
	IPA_UC_RESPONSE_NO_OP		= 0x0,
	IPA_UC_RESPONSE_INIT_COMPLETED	= 0x1,
	IPA_UC_RESPONSE_CMD_COMPLETED	= 0x2,
	IPA_UC_RESPONSE_DEBUG_GET_INFO	= 0x3,
};

/** enum ipa_uc_event - common cpu events reported by the microcontroller */
enum ipa_uc_event {
	IPA_UC_EVENT_NO_OP		= 0x0,
	IPA_UC_EVENT_ERROR		= 0x1,
	IPA_UC_EVENT_LOG_INFO		= 0x2,
};

static union ipa_uc_mem_area *ipa_uc_shared(struct ipa *ipa)
{
	const struct ipa_mem *mem = ipa_mem_find(ipa, IPA_MEM_UC_SHARED);
	u32 offset = ipa->mem_offset + mem->offset;

	return ipa->mem_virt + offset;
}

/* Microcontroller event IPA interrupt handler */
static void ipa_uc_event_handler(struct ipa *ipa)
{
	struct device *dev = ipa->dev;
	u32 event = UC_FIELD(ipa, event);

	if (event == IPA_UC_EVENT_ERROR)
		dev_err(dev, "microcontroller error event\n");
	else if (event != IPA_UC_EVENT_LOG_INFO)
		dev_err(dev, "unsupported microcontroller event %u\n",
			event);
	/* The LOG_INFO event can be safely ignored */
}

/* Microcontroller response IPA interrupt handler */
static void ipa_uc_response_hdlr(struct ipa *ipa)
{
	struct device *dev = ipa->dev;
	u32 response = UC_FIELD(ipa, response);

	/* An INIT_COMPLETED response message is sent to the AP by the
	 * microcontroller when it is operational.  Other than this, the AP
	 * should only receive responses from the microcontroller when it has
	 * sent it a request message.
	 *
	 * We can drop the power reference taken in ipa_uc_power() once we
	 * know the microcontroller has finished its initialization.
	 */
	mutex_lock(&ipa->uc_lock);
	switch (response) {
	case IPA_UC_RESPONSE_INIT_COMPLETED:
		if (ipa->uc_loaded)
			break;
		/* Accept a response with no power reference only on
		 * v2.x, where the modem may have booted before this
		 * driver probed.  On v3+ a stale/pre-SSR response
		 * must be ignored: setting uc_loaded would make
		 * INIT_DRIVER carry skip_uc_load, so the modem
		 * never loads the microcontroller and
		 * DRIVER_INIT_COMPLETE never arrives.
		 */
		if (!ipa->uc_powered && ipa->version > IPA_VERSION_2_6L) {
			dev_warn(dev, "unexpected init_completed response\n");
			break;
		}
		/* Drop the power reference and clear uc_powered only
		 * together, under uc_lock, so a concurrent
		 * ipa_uc_power() store cannot be overwritten.
		 */
		if (ipa->uc_powered) {
			(void)pm_runtime_put_autosuspend(dev);
			ipa->uc_powered = false;
		} else {
			dev_dbg(dev, "uC ready before modem powerup event\n");
		}
		ipa->uc_loaded = true;
		ipa_power_retention(ipa, true);
		dev_dbg(dev, "microcontroller ready; signalling QMI\n");
		ipa_qmi_signal_uc_loaded(ipa);
		break;
	default:
		dev_warn(dev, "unsupported microcontroller response %u\n",
			 response);
		break;
	}
	mutex_unlock(&ipa->uc_lock);
}

void ipa_uc_interrupt_handler(struct ipa *ipa, enum ipa_irq_id irq_id)
{
	/* Silently ignore anything unrecognized */
	if (irq_id == IPA_IRQ_UC_0)
		ipa_uc_event_handler(ipa);
	else if (irq_id == IPA_IRQ_UC_1)
		ipa_uc_response_hdlr(ipa);
}

/**
 * ipa_uc_check_ready() - Recover a missed uC INIT_COMPLETED response
 * @ipa:	IPA pointer
 *
 * If the modem (and its IPA microcontroller) started before this driver
 * registered its interrupt handler, the INIT_COMPLETED response from the
 * microcontroller can be missed.  The response remains readable in the
 * microcontroller shared area until the AP writes a new command, so look
 * for it here and run the normal response handler.
 */
static void ipa_uc_check_ready(struct ipa *ipa)
{
	if (UC_FIELD(ipa, response) != IPA_UC_RESPONSE_INIT_COMPLETED)
		return;

	/* Run the normal response handler, which deals with the power
	 * reference, the uc_loaded flag and signalling the QMI layer.
	 */
	ipa_uc_response_hdlr(ipa);
}

/* Configure the IPA microcontroller subsystem */
void ipa_uc_config(struct ipa *ipa)
{
	mutex_lock(&ipa->uc_lock);
	ipa->uc_powered = false;
	ipa->uc_loaded = false;
	mutex_unlock(&ipa->uc_lock);

	/* The uC may have signalled INIT_COMPLETED before this driver
	 * enabled its interrupt; recover that now, while the UC interrupts
	 * are still masked.  This also keeps the response handler
	 * single-threaded: it is otherwise reachable only from the
	 * (single-threaded) ISR, and a concurrent call could drop the
	 * proxy power reference twice.  The recovery must run before the
	 * QMI setup: the service lookup there can immediately trigger the
	 * INIT_DRIVER request, which must see the up-to-date uc_loaded
	 * flag.
	 *
	 * v2.x only: on v3+ a stale response must be ignored, as the
	 * upstream driver does.  Adopting it would set uc_loaded, so
	 * INIT_DRIVER would carry skip_uc_load; the microcontroller is
	 * then not loaded, and DRIVER_INIT_COMPLETE - a one-shot report
	 * tied to that load - never arrives, leaving the QMI handshake
	 * incomplete forever.
	 */
	if (ipa->version <= IPA_VERSION_2_6L)
		ipa_uc_check_ready(ipa);

	ipa_interrupt_enable(ipa, IPA_IRQ_UC_0);
	ipa_interrupt_enable(ipa, IPA_IRQ_UC_1);
}

/* Inverse of ipa_uc_config() */
void ipa_uc_deconfig(struct ipa *ipa)
{
	struct device *dev = ipa->dev;

	/* Quiesce the UC interrupts: masking alone is not enough,
	 * because an in-flight ipa_isr_thread() cached the enabled mask
	 * at entry and could still dispatch a UC response.  A response
	 * handler running after this point could re-enable power
	 * retention (which the uc_loaded check below would skip) or drop
	 * the proxy power reference a second time.
	 */
	ipa_interrupt_uc_quiesce(ipa);

	mutex_lock(&ipa->uc_lock);
	if (ipa->uc_loaded)
		ipa_power_retention(ipa, false);

	if (!ipa->uc_powered) {
		mutex_unlock(&ipa->uc_lock);
		return;
	}
	(void)pm_runtime_put_autosuspend(dev);
	mutex_unlock(&ipa->uc_lock);
}

/* Take a proxy power reference for the microcontroller */
void ipa_uc_power(struct ipa *ipa)
{
	struct device *dev = ipa->dev;
	static bool already;
	int ret;

	if (already)
		return;

	/* Serialize the uc_loaded/uc_powered check-and-set against
	 * ipa_uc_response_hdlr(): without this, a response landing
	 * during pm_runtime_get_sync() could set uc_loaded first,
	 * then this store would set uc_powered with no later
	 * INIT_COMPLETED to drop the reference.
	 */
	mutex_lock(&ipa->uc_lock);
	if (ipa->uc_loaded) {
		mutex_unlock(&ipa->uc_lock);
		return;
	}

	already = true;		/* Only do this on first boot */

	/* This power reference dropped in ipa_uc_response_hdlr() above */
	ret = pm_runtime_get_sync(dev);
	if (ret < 0) {
		pm_runtime_put_noidle(dev);
		dev_err(dev, "error %d getting proxy power\n", ret);
	} else {
		ipa->uc_powered = true;
	}
	mutex_unlock(&ipa->uc_lock);
}

/* Send a command to the microcontroller */
static void send_uc_command(struct ipa *ipa, u32 command, u32 command_param)
{
	const struct reg *reg;
	u32 val;

	/* Fill in the command data */
	UC_FIELD(ipa, command) = command;
	UC_FIELD(ipa, command_param) = cpu_to_le32(command_param);
	if (ipa->version >= IPA_VERSION_3_0)
		ipa_uc_shared(ipa)->v3.command_param_hi = 0;
	UC_FIELD(ipa, response) = 0;
	UC_FIELD(ipa, response_param) = 0;

	/* Use an interrupt to tell the microcontroller the command is ready */
	reg = ipa_reg(ipa, IPA_IRQ_UC);
	val = reg_bit(reg, UC_INTR);

	iowrite32(val, ipa->reg_virt + reg_offset(reg));
}

/* Tell the microcontroller the AP is shutting down */
void ipa_uc_panic_notifier(struct ipa *ipa)
{
	if (!ipa->uc_loaded)
		return;

	send_uc_command(ipa, IPA_UC_COMMAND_ERR_FATAL, 0);

	/* give uc enough time to save state */
	udelay(IPA_SEND_DELAY);
}
