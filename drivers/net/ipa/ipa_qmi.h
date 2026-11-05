/* SPDX-License-Identifier: GPL-2.0 */

/* Copyright (c) 2018, The Linux Foundation. All rights reserved.
 * Copyright (C) 2018-2024 Linaro Ltd.
 */
#ifndef _IPA_QMI_H_
#define _IPA_QMI_H_

#include <linux/types.h>
#include <linux/workqueue.h>
#include <linux/mutex.h>

#include <linux/soc/qcom/qmi.h>

struct ipa;

/**
 * struct ipa_qmi - QMI state associated with an IPA
 * @client_handle:	Used to send an QMI requests to the modem
 * @server_handle:	Used to handle QMI requests from the modem
 * @modem_sq:		QMAP socket address for the modem QMI server
 * @modem_sq_lock:	Mutex protecting modem_sq
 * @init_driver_work:	Work structure used for INIT_DRIVER message handling
 * @teardown_started:	True once teardown has started (no new init_driver_work)
 * @initial_boot:	True if first boot has not yet completed
 * @uc_ready:		True once DRIVER_INIT_COMPLETE request received
 * @modem_ready:	True when INIT_DRIVER response received
 * @indication_requested: True when INDICATION_REGISTER request received
 * @indication_sent:	True when INIT_COMPLETE indication sent
 */
struct ipa_qmi {
	struct qmi_handle client_handle;
	struct qmi_handle server_handle;

	/* Information used for the client handle */
	struct sockaddr_qrtr modem_sq;
	struct mutex modem_sq_lock;
	struct work_struct init_driver_work;

	/* Set by ipa_qmi_teardown(): NEW_SERVER must not schedule work */
	bool teardown_started;

	/* Flags used in negotiating readiness, protected by
	 * handshake_lock (all callers are sleepable).
	 */
	struct mutex handshake_lock;
	bool initial_boot;
	bool uc_ready;
	bool modem_ready;
	bool indication_requested;
	bool indication_sent;
};

/**
 * ipa_qmi_setup() - Set up for QMI message exchange
 * @ipa:		IPA pointer
 *
 * This is called at the end of ipa_setup(), to prepare for the exchange
 * of QMI messages that perform a "handshake" between the AP and modem.
 * When the modem QMI server announces its presence, an AP request message
 * supplies operating parameters to be used to the modem, and the modem
 * acknowledges receipt of those parameters.  The modem will not touch the
 * IPA hardware until this handshake is complete.
 *
 * If the modem crashes (or shuts down) a new handshake begins when the
 * modem's QMI server is started again.
 */
int ipa_qmi_setup(struct ipa *ipa);

/**
 * ipa_qmi_signal_uc_loaded() - Signal that the UC has been loaded
 * @ipa:		IPA pointer
 *
 * This is called when the microcontroller indicates that it is ready.
 * On IPA v2.x the modem does not send a DRIVER_INIT_COMPLETED request,
 * so the microcontroller's INIT_COMPLETED response is used to determine
 * when the IPA is ready.
 */
void ipa_qmi_signal_uc_loaded(struct ipa *ipa);

/**
 * ipa_qmi_teardown() - Tear down IPA QMI handles
 * @ipa:		IPA pointer
 */
void ipa_qmi_teardown(struct ipa *ipa);

/**
 * ipa_qmi_modem_clear() - Forget the modem's QMI socket address
 * @ipa:		IPA pointer
 *
 * Called when the modem is going away (SSR or a clean shutdown) and
 * before the tables are reset, so that in-flight or delayed filter-rule
 * requests from the dying modem are rejected.  The next boot's service
 * announcement repopulates the address.
 */
void ipa_qmi_modem_clear(struct ipa *ipa);

/**
 * ipa_qmi_modem_valid() - Whether the modem's QMI address is still valid
 * @ipa:		IPA pointer
 *
 * Re-checked under cmd_lock by ipa_table_install_filter_rules() to
 * close the TOCTOU window between the server's address check and
 * the install (an SSR may clear the address in between).
 */
bool ipa_qmi_modem_valid(struct ipa *ipa);

#endif /* !_IPA_QMI_H_ */
