// SPDX-License-Identifier: GPL-2.0

/* Copyright (c) 2013-2018, The Linux Foundation. All rights reserved.
 * Copyright (C) 2018-2024 Linaro Ltd.
 */

#include <linux/qrtr.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/types.h>

#include "ipa.h"
#include "ipa_mem.h"
#include "ipa_modem.h"
#include "ipa_qmi_msg.h"
#include "ipa_table.h"

/**
 * DOC: AP/Modem QMI Handshake
 *
 * The AP and modem perform a "handshake" at initialization time to ensure
 * both sides know when everything is ready to begin operating.  The AP
 * driver (this code) uses two QMI handles (endpoints) for this; a client
 * using a service on the modem, and server to service modem requests (and
 * to supply an indication message from the AP).  Once the handshake is
 * complete, the AP and modem may begin IPA operation.  This occurs
 * only when the AP IPA driver, modem IPA driver, and IPA microcontroller
 * are ready.
 *
 * The QMI service on the modem expects to receive an INIT_DRIVER request from
 * the AP, which contains parameters used by the modem during initialization.
 * The AP sends this request as soon as it is knows the modem side service
 * is available.  The modem responds to this request, and if this response
 * contains a success result, the AP knows the modem IPA driver is ready.
 *
 * The modem is responsible for loading firmware on the IPA microcontroller.
 * This occurs only during the initial modem boot.  The modem sends a
 * separate DRIVER_INIT_COMPLETE request to the AP to report that the
 * microcontroller is ready.  The AP may assume the microcontroller is
 * ready and remain so (even if the modem reboots) once it has received
 * and responded to this request.
 *
 * There is one final exchange involved in the handshake.  It is required
 * on the initial modem boot, but optional (but in practice does occur) on
 * subsequent boots.  The modem expects to receive a final INIT_COMPLETE
 * indication message from the AP when it is about to begin its normal
 * operation.  The AP will only send this message after it has received
 * and responded to an INDICATION_REGISTER request from the modem.
 *
 * So in summary:
 * - Whenever the AP learns the modem has booted and its IPA QMI service
 *   is available, it sends an INIT_DRIVER request to the modem.  The
 *   modem supplies a success response when it is ready to operate.
 * - On the initial boot, the modem sets up the IPA microcontroller, and
 *   sends a DRIVER_INIT_COMPLETE request to the AP when this is done.
 * - When the modem is ready to receive an INIT_COMPLETE indication from
 *   the AP, it sends an INDICATION_REGISTER request to the AP.
 * - On the initial modem boot, everything is ready when:
 *	- AP has received a success response from its INIT_DRIVER request
 *	- AP has responded to a DRIVER_INIT_COMPLETE request
 *	- AP has responded to an INDICATION_REGISTER request from the modem
 *	- AP has sent an INIT_COMPLETE indication to the modem
 * - On subsequent modem boots, everything is ready when:
 *	- AP has received a success response from its INIT_DRIVER request
 *	- AP has responded to a DRIVER_INIT_COMPLETE request
 * - The INDICATION_REGISTER request and INIT_COMPLETE indication are
 *   optional for non-initial modem boots, and have no bearing on the
 *   determination of when things are "ready"
 */

#define IPA_HOST_SERVICE_SVC_ID		0x31
#define IPA_HOST_SVC_VERS		1
#define IPA_HOST_SERVICE_INS_ID		1

#define IPA_MODEM_SERVICE_SVC_ID	0x31
#define IPA_MODEM_SERVICE_INS_ID	2
#define IPA_MODEM_SVC_VERS		1

#define QMI_INIT_DRIVER_TIMEOUT		60000	/* A minute in milliseconds */

/* Take a consistent copy of the modem's socket address.  The address is
 * written when the modem's service is announced and cleared when it goes
 * away, from workqueues other than the ones sending to it; qmi_send_*()
 * uses the address for the duration of the call, so senders must not
 * read it directly.
 *
 * Return false if the modem's service is not currently available, or if
 * the recorded address names the local node.  The latter can only happen
 * if a local socket announced the service (QRTR does not authenticate
 * announcements), and sending to such an address is never right.
 */
static bool ipa_qmi_modem_sq_get(struct ipa_qmi *ipa_qmi,
				 struct sockaddr_qrtr *sq)
{
	u32 local_node;

	mutex_lock(&ipa_qmi->modem_sq_lock);
	*sq = ipa_qmi->modem_sq;
	mutex_unlock(&ipa_qmi->modem_sq_lock);

	/* The framework updates the client handle's bound address under
	 * sock_lock (e.g. on ENETRESET), so read sq_node under that lock.
	 */
	mutex_lock(&ipa_qmi->client_handle.sock_lock);
	local_node = ipa_qmi->client_handle.sq.sq_node;
	mutex_unlock(&ipa_qmi->client_handle.sock_lock);

	return sq->sq_family == AF_QIPCRTR && sq->sq_port &&
	       sq->sq_node != local_node;
}

/* Send an INIT_COMPLETE indication message to the modem */
static void ipa_server_init_complete(struct ipa_qmi *ipa_qmi)
{
	struct ipa *ipa = container_of(ipa_qmi, struct ipa, qmi);
	struct qmi_handle *qmi = &ipa_qmi->server_handle;
	struct sockaddr_qrtr sq;
	struct ipa_init_complete_ind ind = { };
	int ret;

	ind.status.result = QMI_RESULT_SUCCESS_V01;
	ind.status.error = QMI_ERR_NONE_V01;

	if (!ipa_qmi_modem_sq_get(ipa_qmi, &sq)) {
		dev_warn(ipa->dev,
			 "init complete indication: modem service unavailable\n");
		return;
	}

	ret = qmi_send_indication(qmi, &sq, IPA_QMI_INIT_COMPLETE,
				  IPA_QMI_INIT_COMPLETE_IND_SZ,
				  ipa_init_complete_ind_ei, &ind);
	if (ret)
		dev_err(ipa->dev,
			"error %d sending init complete indication\n", ret);
	else
		ipa_qmi->indication_sent = true;
}

/* If requested (and not already sent) send the INIT_COMPLETE indication.
 * handshake_lock must be held by the caller.
 */
static void ipa_qmi_indication(struct ipa_qmi *ipa_qmi)
{
	if (!ipa_qmi->indication_requested || ipa_qmi->indication_sent)
		return;

	ipa_server_init_complete(ipa_qmi);
}

/* Determine whether everything is ready to start normal operation.
 * We know everything (else) is ready when we know the IPA driver on
 * the modem is ready, and the microcontroller is ready.
 *
 * When the modem boots (or reboots), the handshake sequence starts
 * with the AP sending the modem an INIT_DRIVER request.  Within
 * that request, the uc_loaded flag will be zero (false) for an
 * initial boot, non-zero (true) for a subsequent (SSR) boot.
 *
 * Concurrency: handshake_lock serializes the flag checks, the
 * indication transition, and ipa_server_bye()'s resets.  All
 * callers are sleepable (QMI workqueues, init_driver_work, and
 * the threaded UC IRQ handler), so a mutex is safe here; it is
 * released before ipa_modem_start() (which does not invoke QMI).
 */
/* Return true if the handshake is complete and the modem may start.
 * handshake_lock must be held by the caller. */
static bool ipa_qmi_ready_locked(struct ipa_qmi *ipa_qmi)
{
	/* We aren't ready until the modem and microcontroller are */
	if (!ipa_qmi->modem_ready || !ipa_qmi->uc_ready)
		return false;

	/* Send the indication message if it was requested */
	ipa_qmi_indication(ipa_qmi);

	/* The initial boot requires us to send the indication. */
	if (ipa_qmi->initial_boot && !ipa_qmi->indication_sent)
		return false;

	/* The initial modem boot completed successfully */
	ipa_qmi->initial_boot = false;

	return true;
}

static void ipa_qmi_ready(struct ipa_qmi *ipa_qmi)
{
	struct ipa *ipa;
	int ret;
	bool ready;

	mutex_lock(&ipa_qmi->handshake_lock);
	ready = ipa_qmi_ready_locked(ipa_qmi);
	mutex_unlock(&ipa_qmi->handshake_lock);

	if (!ready)
		return;

	/* We're ready.  Start up normal operation */
	ipa = container_of(ipa_qmi, struct ipa, qmi);
	ret = ipa_modem_start(ipa);
	if (ret)
		dev_err(ipa->dev, "error %d starting modem\n", ret);
}

/* A QMI client from a remote node is gone (modem shut down or
 * crashed, or an unrelated node such as WiFi or the audio DSP).
 */
static void ipa_server_bye(struct qmi_handle *qmi, unsigned int node)
{
	struct ipa_qmi *ipa_qmi;

	ipa_qmi = container_of(qmi, struct ipa_qmi, server_handle);

	/* Take handshake_lock first (same order as the indication
	 * path) so a reset cannot interleave with an in-flight
	 * indication send and be overwritten by indication_sent.
	 */
	mutex_lock(&ipa_qmi->handshake_lock);
	mutex_lock(&ipa_qmi->modem_sq_lock);
	/* QRTR broadcasts BYE when any remote node goes away; only the
	 * modem's own BYE may touch this state.  A cleared address is
	 * recognised by sq_family/sq_port being zero, not by sq_node
	 * == 0: the modem commonly uses QRTR node 0, and treating
	 * node 0 as "cleared" would let any unrelated node's BYE wipe
	 * the live modem's state.
	 */
	if (ipa_qmi->modem_sq.sq_family != AF_QIPCRTR ||
	    !ipa_qmi->modem_sq.sq_port ||
	    ipa_qmi->modem_sq.sq_node == node) {
		/* The modem client and server go away at the same time */
		memset(&ipa_qmi->modem_sq, 0, sizeof(ipa_qmi->modem_sq));

		/* initial_boot doesn't change when modem reboots */
		/* uc_ready doesn't change when modem reboots */
		ipa_qmi->modem_ready = false;
		ipa_qmi->indication_requested = false;
		ipa_qmi->indication_sent = false;
	}
	mutex_unlock(&ipa_qmi->modem_sq_lock);
	mutex_unlock(&ipa_qmi->handshake_lock);
}

static const struct qmi_ops ipa_server_ops = {
	.bye		= ipa_server_bye,
};

/* Forget the modem's QMI socket address because the modem is going
 * away (SSR or a clean shutdown).  Called before the table reset so
 * that in-flight or delayed filter-rule requests from the dying modem
 * are rejected; the next boot's service announcement repopulates it.
 */
void ipa_qmi_modem_clear(struct ipa *ipa)
{
	struct ipa_qmi *ipa_qmi = &ipa->qmi;

	mutex_lock(&ipa_qmi->modem_sq_lock);
	memset(&ipa_qmi->modem_sq, 0, sizeof(ipa_qmi->modem_sq));
	mutex_unlock(&ipa_qmi->modem_sq_lock);
}

bool ipa_qmi_modem_valid(struct ipa *ipa)
{
	struct sockaddr_qrtr sq;

	return ipa_qmi_modem_sq_get(&ipa->qmi, &sq);
}

/* Callback function to handle an INDICATION_REGISTER request message from the
 * modem.  This informs the AP that the modem is now ready to receive the
 * INIT_COMPLETE indication message.
 */
static void ipa_server_indication_register(struct qmi_handle *qmi,
					   struct sockaddr_qrtr *sq,
					   struct qmi_txn *txn,
					   const void *decoded)
{
	struct ipa_indication_register_rsp rsp = { };
	struct ipa_qmi *ipa_qmi;
	struct ipa *ipa;
	int ret;

	ipa_qmi = container_of(qmi, struct ipa_qmi, server_handle);
	ipa = container_of(ipa_qmi, struct ipa, qmi);

	rsp.rsp.result = QMI_RESULT_SUCCESS_V01;
	rsp.rsp.error = QMI_ERR_NONE_V01;

	ret = qmi_send_response(qmi, sq, txn, IPA_QMI_INDICATION_REGISTER,
				IPA_QMI_INDICATION_REGISTER_RSP_SZ,
				ipa_indication_register_rsp_ei, &rsp);
	if (!ret) {
		mutex_lock(&ipa_qmi->handshake_lock);
		ipa_qmi->indication_requested = true;
		mutex_unlock(&ipa_qmi->handshake_lock);
		ipa_qmi_ready(ipa_qmi);		/* We might be ready now */
	} else {
		dev_err(ipa->dev,
			"error %d sending register indication response\n", ret);
	}
}

/* Respond to a DRIVER_INIT_COMPLETE request message from the modem. */
static void ipa_server_driver_init_complete(struct qmi_handle *qmi,
					    struct sockaddr_qrtr *sq,
					    struct qmi_txn *txn,
					    const void *decoded)
{
	struct ipa_driver_init_complete_rsp rsp = { };
	struct ipa_qmi *ipa_qmi;
	struct ipa *ipa;
	int ret;

	ipa_qmi = container_of(qmi, struct ipa_qmi, server_handle);
	ipa = container_of(ipa_qmi, struct ipa, qmi);

	rsp.rsp.result = QMI_RESULT_SUCCESS_V01;
	rsp.rsp.error = QMI_ERR_NONE_V01;

	ret = qmi_send_response(qmi, sq, txn, IPA_QMI_DRIVER_INIT_COMPLETE,
				IPA_QMI_DRIVER_INIT_COMPLETE_RSP_SZ,
				ipa_driver_init_complete_rsp_ei, &rsp);
	if (!ret) {
		mutex_lock(&ipa_qmi->handshake_lock);
		ipa_qmi->uc_ready = true;
		mutex_unlock(&ipa_qmi->handshake_lock);
		ipa_qmi_ready(ipa_qmi);		/* We might be ready now */
	} else {
		dev_err(ipa->dev,
			"error %d sending init complete response\n", ret);
	}
}

/* Generic success response for requests we acknowledge but do not parse */
struct ipa_generic_rsp {
	struct qmi_response_type_v01 rsp;
};

static const struct qmi_elem_info ipa_generic_rsp_ei[] = {
	{
		.data_type	= QMI_STRUCT,
		.elem_len	= 1,
		.elem_size	= sizeof(struct qmi_response_type_v01),
		.tlv_type	= 0x02,
		.offset		= 0,
		.ei_array	= qmi_response_type_v01_ei,
	},
	{ }
};

/* Element info that decodes no TLVs; the handler just acknowledges */
static const struct qmi_elem_info ipa_ignore_ei[] = {
	{ .data_type = QMI_EOTI },
};

static void ipa_server_ack(struct qmi_handle *qmi, struct sockaddr_qrtr *sq,
			   struct qmi_txn *txn, u16 msg_id)
{
	struct ipa_qmi *ipa_qmi = container_of(qmi, struct ipa_qmi, server_handle);
	struct ipa *ipa = container_of(ipa_qmi, struct ipa, qmi);
	struct ipa_generic_rsp rsp = { };
	int ret;

	rsp.rsp.result = QMI_RESULT_SUCCESS_V01;
	rsp.rsp.error = QMI_ERR_NONE_V01;

	ret = qmi_send_response(qmi, sq, txn, msg_id, 64,
				ipa_generic_rsp_ei, &rsp);
	if (ret)
		dev_err(ipa->dev, "error %d sending QMI 0x%02x response\n",
			ret, msg_id);
}

/* Tell the modem which pipe the rules were installed on, as downstream
 * does after handling the Q6 UL filter request.
 */
static void ipa_server_filter_notif(struct ipa *ipa, u32 source_pipe,
				    const struct ipa_install_fltr_rule_req *req,
				    u64 installed)
{
	struct ipa_qmi *ipa_qmi = &ipa->qmi;
	struct ipa_fltr_installed_notif_req notif = { };
	struct sockaddr_qrtr modem_sq;
	struct qmi_response_type_v01 rsp = { };
	struct qmi_txn txn;
	u32 count;
	u32 ndone;
	u32 h = 0;
	u32 i;
	int ret;

	if (!req->filter_spec_list_valid)
		return;

	ndone = hweight64(installed);
	if (!ndone)
		return;		/* nothing installed: nothing to report */

	count = min_t(u32, req->filter_spec_list_len, IPA_QMI_MAX_FILTERS);
	notif.source_pipe_index = source_pipe;
	notif.install_status = QMI_RESULT_SUCCESS_V01;
	notif.filter_index_list_len = ndone;
	/* Hardware packs IPv4 and IPv6 rules separately starting at
	 * index 0, skipping rejected specs, so report the per-family
	 * hardware index, not the flat request index.
	 */
	{
		u32 hw_idx[2] = { };

		for (i = 0; i < count; i++) {
			u32 idx;

			if (!(installed & BIT_ULL(i)))
				continue;
			if (req->filter_spec_list[i].ip_type ==
			    IPA_QMI_IP_TYPE_V6)
				idx = hw_idx[1]++;
			else
				idx = hw_idx[0]++;
			notif.filter_index_list[h].filter_handle = h + 1;
			notif.filter_index_list[h].filter_index = idx;
			h++;
		}
	}

	if (!ipa_qmi_modem_sq_get(ipa_qmi, &modem_sq)) {
		dev_warn(ipa->dev,
			 "filter notification: modem service unavailable\n");
		return;
	}

	ret = qmi_txn_init(&ipa_qmi->client_handle, &txn,
			   ipa_fltr_installed_notif_rsp_ei, &rsp);
	if (ret < 0) {
		dev_warn(ipa->dev, "no QMI transaction for filter notif\n");
		return;
	}
	ret = qmi_send_request(&ipa_qmi->client_handle, &modem_sq,
			       &txn, IPA_QMI_FILTER_INSTALLED_NOTIF,
			       IPA_QMI_FILTER_INSTALLED_NOTIF_REQ_SZ,
			       ipa_fltr_installed_notif_req_ei, &notif);
	if (ret) {
		qmi_txn_cancel(&txn);
		dev_warn(ipa->dev, "error %d sending filter notification\n",
			 ret);
		return;
	}
	/* On success qmi_txn_wait() returns the number of decoded bytes */
	ret = qmi_txn_wait(&txn, msecs_to_jiffies(1000));
	if (ret < 0)
		dev_warn(ipa->dev, "filter notification not acknowledged: %d\n",
			 ret);
	else if (rsp.result != QMI_RESULT_SUCCESS_V01)
		dev_warn(ipa->dev,
			 "modem rejected filter notification: result %u error %u\n",
			 rsp.result, rsp.error);
}

static void ipa_server_install_filter_rule(struct qmi_handle *qmi,
					   struct sockaddr_qrtr *sq,
					   struct qmi_txn *txn,
					   const void *decoded)
{
	struct ipa_qmi *ipa_qmi = container_of(qmi, struct ipa_qmi, server_handle);
	struct ipa *ipa = container_of(ipa_qmi, struct ipa, qmi);
	const struct ipa_install_fltr_rule_req *req = decoded;
	struct sockaddr_qrtr modem_sq;
	struct ipa_install_fltr_rule_rsp rsp = { };
	u64 installed;
	u32 ndone;
	u32 h = 0;
	u32 count;
	u32 i;
	int ret;

	if (ipa->version > IPA_VERSION_2_6L)
		return;

	/* Only the modem may install filter rules.  Local sockets can
	 * reach AF_QIPCRTR services without privilege, and the
	 * nameserver does not authenticate service announcements, so
	 * require a valid modem address matching the source node.
	 */
	if (!ipa_qmi_modem_sq_get(ipa_qmi, &modem_sq) ||
	    sq->sq_node != modem_sq.sq_node) {
		dev_warn_ratelimited(ipa->dev,
				     "rejecting filter rule request from node %u\n",
				     sq->sq_node);
		return;
	}

	dev_dbg(ipa->dev,
		"received install filter rule request (%u specs)\n",
		req->filter_spec_list_valid ? req->filter_spec_list_len : 0);

	ret = ipa_table_install_filter_rules(ipa, req, &installed);
	if (ret) {
		dev_err(ipa->dev, "error %d installing filter rules\n", ret);
		rsp.rsp.result = QMI_RESULT_FAILURE_V01;
		rsp.rsp.error = QMI_ERR_INTERNAL_V01;
	} else {
		count = req->filter_spec_list_valid ?
			req->filter_spec_list_len : 0;
		count = min_t(u32, count, IPA_QMI_MAX_FILTERS);
		ndone = hweight64(installed);
		if (count && !ndone) {
			/* The modem asked for rules, but none could be installed
			 * (bad mux ID or route table index).
			 */
			rsp.rsp.result = QMI_RESULT_FAILURE_V01;
			rsp.rsp.error = QMI_ERR_INVALID_ID_V01;
		} else {
			rsp.rsp.result = QMI_RESULT_SUCCESS_V01;
			rsp.rsp.error = QMI_ERR_NONE_V01;
			if (ndone) {
				rsp.filter_handle_list_valid = 1;
				rsp.filter_handle_list_len = ndone;
				for (i = 0; i < count; i++) {
					if (!(installed & BIT_ULL(i)))
						continue;
					rsp.filter_handle_list[h].filter_spec_identifier =
						req->filter_spec_list[i].filter_spec_identifier;
					/* Handles are only meaningful to this driver */
					rsp.filter_handle_list[h].filter_handle = h + 1;
					h++;
				}
			}
		}
	}

	ret = qmi_send_response(qmi, sq, txn, IPA_QMI_INSTALL_FILTER_RULE,
				IPA_QMI_INSTALL_FILTER_RULE_RSP_SZ,
				ipa_install_fltr_rule_rsp_ei, &rsp);
	if (ret) {
		dev_err(ipa->dev,
			"error %d sending filter rule response\n", ret);
		return;
	}

	if (rsp.rsp.result != QMI_RESULT_SUCCESS_V01)
		return;

	/* Now tell the modem the rules are in place.  This is a separate
	 * request in the other direction and must follow the response.
	 */
	if (ipa->name_map[IPA_ENDPOINT_AP_MODEM_TX]) {
		u32 pipe;

		pipe = ipa->name_map[IPA_ENDPOINT_AP_MODEM_TX]->endpoint_id;
		ipa_server_filter_notif(ipa, pipe, req, installed);
	}
}

static void ipa_server_filter_installed(struct qmi_handle *qmi,
					struct sockaddr_qrtr *sq,
					struct qmi_txn *txn,
					const void *decoded)
{
	struct ipa_qmi *ipa_qmi = container_of(qmi, struct ipa_qmi, server_handle);
	struct ipa *ipa = container_of(ipa_qmi, struct ipa, qmi);

	if (ipa->version > IPA_VERSION_2_6L)
		return;

	dev_dbg(ipa->dev, "received filter installed notification\n");
	ipa_server_ack(qmi, sq, txn, IPA_QMI_FILTER_INSTALLED_NOTIF);
}

static void ipa_server_config(struct qmi_handle *qmi, struct sockaddr_qrtr *sq,
			      struct qmi_txn *txn, const void *decoded)
{
	struct ipa_qmi *ipa_qmi = container_of(qmi, struct ipa_qmi, server_handle);
	struct ipa *ipa = container_of(ipa_qmi, struct ipa, qmi);

	if (ipa->version > IPA_VERSION_2_6L)
		return;

	dev_dbg(ipa->dev, "received IPA config request\n");
	ipa_server_ack(qmi, sq, txn, IPA_QMI_CONFIG);
}

/* The server handles request message types sent by the modem on all
 * IPA versions.
 */
static const struct qmi_msg_handler ipa_server_msg_handlers[] = {
	{
		.type		= QMI_REQUEST,
		.msg_id		= IPA_QMI_INDICATION_REGISTER,
		.ei		= ipa_indication_register_req_ei,
		.decoded_size	= IPA_QMI_INDICATION_REGISTER_REQ_SZ,
		.fn		= ipa_server_indication_register,
	},
	{
		.type		= QMI_REQUEST,
		.msg_id		= IPA_QMI_DRIVER_INIT_COMPLETE,
		.ei		= ipa_driver_init_complete_req_ei,
		.decoded_size	= IPA_QMI_DRIVER_INIT_COMPLETE_REQ_SZ,
		.fn		= ipa_server_driver_init_complete,
	},
	{ },
};

/* IPA v2.x modems send filter-rule and configuration requests over the
 * IPA QMI service.  These handlers are kept out of the base table:
 * the QMI framework allocates decoded_size and decodes the message
 * before invoking the handler, so registering the large v2.x request
 * formats unconditionally would expose that allocation/decode path on
 * every IPA version.
 */
static const struct qmi_msg_handler ipa_server_msg_handlers_v2[] = {
	{
		.type		= QMI_REQUEST,
		.msg_id		= IPA_QMI_INDICATION_REGISTER,
		.ei		= ipa_indication_register_req_ei,
		.decoded_size	= IPA_QMI_INDICATION_REGISTER_REQ_SZ,
		.fn		= ipa_server_indication_register,
	},
	{
		.type		= QMI_REQUEST,
		.msg_id		= IPA_QMI_DRIVER_INIT_COMPLETE,
		.ei		= ipa_driver_init_complete_req_ei,
		.decoded_size	= IPA_QMI_DRIVER_INIT_COMPLETE_REQ_SZ,
		.fn		= ipa_server_driver_init_complete,
	},
	{
		.type		= QMI_REQUEST,
		.msg_id		= IPA_QMI_INSTALL_FILTER_RULE,
		.ei		= ipa_install_fltr_rule_req_ei,
		.decoded_size	= sizeof(struct ipa_install_fltr_rule_req),
		.fn		= ipa_server_install_filter_rule,
	},
	{
		.type		= QMI_REQUEST,
		.msg_id		= IPA_QMI_FILTER_INSTALLED_NOTIF,
		.ei		= ipa_fltr_installed_notif_req_ei,
		.decoded_size	= sizeof(struct ipa_fltr_installed_notif_req),
		.fn		= ipa_server_filter_installed,
	},
	{
		.type		= QMI_REQUEST,
		.msg_id		= IPA_QMI_CONFIG,
		.ei		= ipa_ignore_ei,
		.decoded_size	= 1,
		.fn		= ipa_server_config,
	},
	{ },
};

/* Handle an INIT_DRIVER response message from the modem. */
static void ipa_client_init_driver(struct qmi_handle *qmi,
				   struct sockaddr_qrtr *sq,
				   struct qmi_txn *txn, const void *decoded)
{
	txn->result = 0;	/* IPA_QMI_INIT_DRIVER request was successful */
	complete(&txn->completion);
}

/* The client handles one response message type sent by the modem. */
static const struct qmi_msg_handler ipa_client_msg_handlers[] = {
	{
		.type		= QMI_RESPONSE,
		.msg_id		= IPA_QMI_INIT_DRIVER,
		.ei		= ipa_init_modem_driver_rsp_ei,
		.decoded_size	= IPA_QMI_INIT_DRIVER_RSP_SZ,
		.fn		= ipa_client_init_driver,
	},
	{ },
};

/* Return a pointer to an init modem driver request structure, which contains
 * configuration parameters for the modem.  The modem may be started multiple
 * times, but generally these parameters don't change so we can reuse the
 * request structure once it's initialized.  The only exception is the
 * skip_uc_load field, which will be set only after the microcontroller has
 * reported it has completed its initialization.
 */
static const struct ipa_init_modem_driver_req *
init_modem_driver_req(struct ipa_qmi *ipa_qmi)
{
	struct ipa *ipa = container_of(ipa_qmi, struct ipa, qmi);
	u32 modem_route_count = ipa->modem_route_count;
	static struct ipa_init_modem_driver_req req;
	const struct ipa_mem *mem;

	/* The microcontroller is initialized on the first boot */
	req.skip_uc_load_valid = 1;
	req.skip_uc_load = ipa->uc_loaded ? 1 : 0;

	/* We only have to initialize most of it once */
	if (req.platform_type_valid)
		return &req;

	req.platform_type_valid = 1;
	req.platform_type = IPA_QMI_PLATFORM_TYPE_MSM_ANDROID;

	mem = ipa_mem_find(ipa, IPA_MEM_MODEM_HEADER);
	if (mem && mem->size) {
		req.hdr_tbl_info_valid = 1;
		req.hdr_tbl_info.start = ipa->mem_offset + mem->offset;
		req.hdr_tbl_info.end = req.hdr_tbl_info.start + mem->size - 1;
	}

	mem = ipa_mem_find(ipa, IPA_MEM_V4_ROUTE);
	if (mem) {
		req.v4_route_tbl_info_valid = 1;
		req.v4_route_tbl_info.start = ipa->mem_offset + mem->offset;
		req.v4_route_tbl_info.end = modem_route_count - 1;
	}

	mem = ipa_mem_find(ipa, IPA_MEM_V6_ROUTE);
	if (mem) {
		req.v6_route_tbl_info_valid = 1;
		req.v6_route_tbl_info.start = ipa->mem_offset + mem->offset;
		req.v6_route_tbl_info.end = modem_route_count - 1;
	}

	mem = ipa_mem_find(ipa, IPA_MEM_V4_FILTER);
	if (mem) {
		req.v4_filter_tbl_start_valid = 1;
		req.v4_filter_tbl_start = ipa->mem_offset + mem->offset;
	}

	mem = ipa_mem_find(ipa, IPA_MEM_V6_FILTER);
	if (mem) {
		req.v6_filter_tbl_start_valid = 1;
		req.v6_filter_tbl_start = ipa->mem_offset + mem->offset;
	}

	mem = ipa_mem_find(ipa, IPA_MEM_MODEM);
	if (mem && mem->size) {
		req.modem_mem_info_valid = 1;
		req.modem_mem_info.start = ipa->mem_offset + mem->offset;
		req.modem_mem_info.size = mem->size;
	}

	req.ctrl_comm_dest_end_pt_valid = 1;
	req.ctrl_comm_dest_end_pt =
		ipa->name_map[IPA_ENDPOINT_AP_MODEM_RX]->endpoint_id;

	/* skip_uc_load_valid and skip_uc_load are set above */

	mem = ipa_mem_find(ipa, IPA_MEM_MODEM_PROC_CTX);
	if (mem && mem->size) {
		req.hdr_proc_ctx_tbl_info_valid = 1;
		req.hdr_proc_ctx_tbl_info.start =
			ipa->mem_offset + mem->offset;
		req.hdr_proc_ctx_tbl_info.end =
			req.hdr_proc_ctx_tbl_info.start + mem->size - 1;
	}

	mem = ipa_mem_find(ipa, IPA_MEM_ZIP);
	if (mem && mem->size) {
		req.zip_tbl_info_valid = 1;
		req.zip_tbl_info.start = ipa->mem_offset + mem->offset;
		req.zip_tbl_info.end = req.zip_tbl_info.start + mem->size - 1;
	}

	mem = ipa_mem_find(ipa, IPA_MEM_V4_ROUTE_HASHED);
	if (mem && mem->size) {
		req.v4_hash_route_tbl_info_valid = 1;
		req.v4_hash_route_tbl_info.start =
				ipa->mem_offset + mem->offset;
		req.v4_hash_route_tbl_info.end = modem_route_count - 1;
	}

	mem = ipa_mem_find(ipa, IPA_MEM_V6_ROUTE_HASHED);
	if (mem && mem->size) {
		req.v6_hash_route_tbl_info_valid = 1;
		req.v6_hash_route_tbl_info.start =
			ipa->mem_offset + mem->offset;
		req.v6_hash_route_tbl_info.end = modem_route_count - 1;
	}

	mem = ipa_mem_find(ipa, IPA_MEM_V4_FILTER_HASHED);
	if (mem && mem->size) {
		req.v4_hash_filter_tbl_start_valid = 1;
		req.v4_hash_filter_tbl_start = ipa->mem_offset + mem->offset;
	}

	mem = ipa_mem_find(ipa, IPA_MEM_V6_FILTER_HASHED);
	if (mem && mem->size) {
		req.v6_hash_filter_tbl_start_valid = 1;
		req.v6_hash_filter_tbl_start = ipa->mem_offset + mem->offset;
	}

	/* The stats fields are only valid for IPA v4.0+ */
	if (ipa->version >= IPA_VERSION_4_0) {
		mem = ipa_mem_find(ipa, IPA_MEM_STATS_QUOTA_MODEM);
		if (mem->size) {
			req.hw_stats_quota_base_addr_valid = 1;
			req.hw_stats_quota_base_addr =
				ipa->mem_offset + mem->offset;
			req.hw_stats_quota_size_valid = 1;
			req.hw_stats_quota_size = ipa->mem_offset + mem->size;
		}

		/* If the DROP stats region is defined, include it */
		mem = ipa_mem_find(ipa, IPA_MEM_STATS_DROP);
		if (mem && mem->size) {
			req.hw_stats_drop_base_addr_valid = 1;
			req.hw_stats_drop_base_addr =
				ipa->mem_offset + mem->offset;
			req.hw_stats_drop_size_valid = 1;
			req.hw_stats_drop_size = ipa->mem_offset + mem->size;
		}
	}

	return &req;
}

/* Send an INIT_DRIVER request to the modem, and wait for it to complete. */
static void ipa_client_init_driver_work(struct work_struct *work)
{
	unsigned long timeout = msecs_to_jiffies(QMI_INIT_DRIVER_TIMEOUT);
	const struct ipa_init_modem_driver_req *req;
	struct sockaddr_qrtr modem_sq;
	struct ipa_qmi *ipa_qmi;
	struct qmi_handle *qmi;
	struct qmi_txn txn;
	struct device *dev;
	struct ipa *ipa;
	int ret;

	ipa_qmi = container_of(work, struct ipa_qmi, init_driver_work);
	qmi = &ipa_qmi->client_handle;

	ipa = container_of(ipa_qmi, struct ipa, qmi);
	dev = ipa->dev;

	if (!ipa_qmi_modem_sq_get(ipa_qmi, &modem_sq)) {
		dev_warn(dev,
			 "modem service unavailable; skipping init driver\n");
		return;
	}

	ret = qmi_txn_init(qmi, &txn, NULL, NULL);
	if (ret < 0) {
		dev_err(dev, "error %d preparing init driver request\n", ret);
		return;
	}

	/* Send the request, and if successful wait for its response */
	req = init_modem_driver_req(ipa_qmi);
	ret = qmi_send_request(qmi, &modem_sq, &txn,
			       IPA_QMI_INIT_DRIVER, IPA_QMI_INIT_DRIVER_REQ_SZ,
			       ipa_init_modem_driver_req_ei, req);
	if (ret)
		dev_err(dev, "error %d sending init driver request\n", ret);
	else if ((ret = qmi_txn_wait(&txn, timeout)))
		dev_err(dev, "error %d awaiting init driver response\n", ret);

	if (!ret) {
		mutex_lock(&ipa_qmi->handshake_lock);
		ipa_qmi->modem_ready = true;
		mutex_unlock(&ipa_qmi->handshake_lock);
		ipa_qmi_ready(ipa_qmi);		/* We might be ready now */
	} else {
		/* If any error occurs we need to cancel the transaction */
		qmi_txn_cancel(&txn);
	}
}

/* The modem server is now available.  We will send an INIT_DRIVER request
 * to the modem, but can't wait for it to complete in this callback thread.
 * Schedule a worker on the global workqueue to do that for us.
 */
static int
ipa_client_new_server(struct qmi_handle *qmi, struct qmi_service *svc)
{
	struct ipa_qmi *ipa_qmi;

	ipa_qmi = container_of(qmi, struct ipa_qmi, client_handle);

	mutex_lock(&ipa_qmi->modem_sq_lock);

	/* The modem is a remote processor: the nameserver does not
	 * authenticate service announcements (any local socket can
	 * announce any service, and the announcement is rewritten to
	 * the sender's node), so an announcement from the local node
	 * is never the modem - reject it rather than let it redirect
	 * our modem-bound requests.  Also reject once teardown has
	 * started: the worker would use the client handle, which
	 * teardown releases.
	 */
	if (svc->node == qmi->sq.sq_node || ipa_qmi->teardown_started) {
		mutex_unlock(&ipa_qmi->modem_sq_lock);
		return -EINVAL;
	}

	ipa_qmi->modem_sq.sq_family = AF_QIPCRTR;
	ipa_qmi->modem_sq.sq_node = svc->node;
	ipa_qmi->modem_sq.sq_port = svc->port;

	/* Schedule under the lock: checking the flag and scheduling must
	 * be atomic with respect to ipa_qmi_teardown().
	 */
	schedule_work(&ipa_qmi->init_driver_work);

	mutex_unlock(&ipa_qmi->modem_sq_lock);

	return 0;
}

static const struct qmi_ops ipa_client_ops = {
	.new_server	= ipa_client_new_server,
};

/* Set up for QMI message exchange */
int ipa_qmi_setup(struct ipa *ipa)
{
	struct ipa_qmi *ipa_qmi = &ipa->qmi;
	const struct qmi_msg_handler *server_handlers =
			     ipa_server_msg_handlers;
	size_t max_recv = IPA_QMI_SERVER_MAX_RCV_SZ;
	size_t max_client_recv = IPA_QMI_CLIENT_MAX_RCV_SZ;
	int ret;

	ipa_qmi->initial_boot = true;
	mutex_init(&ipa_qmi->modem_sq_lock);
	mutex_init(&ipa_qmi->handshake_lock);

	/* IPA v2.x modems send filter-rule and configuration requests over
	 * the IPA QMI service; those messages are far larger than the
	 * initialization messages the server handle was sized for.  The
	 * client handle also has to receive the modem's responses to the
	 * filter-rule requests sent in this direction.
	 */
	if (ipa->version <= IPA_VERSION_2_6L) {
		/* qmi_handle_init() adds sizeof(struct qmi_header) to the
		 * requested size; subtract it so the allocation lands in a
		 * power-of-two slab instead of the next order up.
		 */
		max_recv = IPA_QMI_V2_SERVER_MAX_RCV_SZ - sizeof(struct qmi_header);
		max_client_recv = IPA_QMI_V2_CLIENT_MAX_RCV_SZ - sizeof(struct qmi_header);
		server_handlers = ipa_server_msg_handlers_v2;
	}

	/* Set up the client handle first: the server handle publishes the
	 * IPA QMI service, and its request handlers use the client handle
	 * (e.g. to send filter-rule notifications), so the client handle
	 * must be fully initialized before any request can arrive.
	 */
	ret = qmi_handle_init(&ipa_qmi->client_handle,
			      max_client_recv, &ipa_client_ops,
			      ipa_client_msg_handlers);
	if (ret)
		return ret;

	/* We need these ready before the service lookup is added */
	INIT_WORK(&ipa_qmi->init_driver_work, ipa_client_init_driver_work);

	/* The server handle is used to handle the DRIVER_INIT_COMPLETE
	 * request on the first modem boot.  It also receives the
	 * INDICATION_REGISTER request on the first boot and (optionally)
	 * subsequent boots.  The INIT_COMPLETE indication message is
	 * sent over the server handle if requested.
	 */
	ret = qmi_handle_init(&ipa_qmi->server_handle,
			      max_recv, &ipa_server_ops,
			      server_handlers);
	if (ret)
		goto err_client_handle_release;

	ret = qmi_add_server(&ipa_qmi->server_handle, IPA_HOST_SERVICE_SVC_ID,
			     IPA_HOST_SVC_VERS, IPA_HOST_SERVICE_INS_ID);
	if (ret)
		goto err_server_handle_release;

	/* Add the modem service lookup last: NEW_SERVER notifications
	 * schedule init_driver_work, and deferring the lookup until the
	 * server handle is fully set up keeps that work from being
	 * queued - and the error unwinds above from racing it - while
	 * setup is still in progress.
	 */
	ret = qmi_add_lookup(&ipa_qmi->client_handle, IPA_MODEM_SERVICE_SVC_ID,
			     IPA_MODEM_SVC_VERS, IPA_MODEM_SERVICE_INS_ID);
	if (ret)
		goto err_server_handle_release;

	return 0;

err_server_handle_release:
	/* Releasing the handle also removes registered services */
	qmi_handle_release(&ipa_qmi->server_handle);
	memset(&ipa_qmi->server_handle, 0, sizeof(ipa_qmi->server_handle));
err_client_handle_release:
	/* Releasing the handle also removes registered lookups */
	qmi_handle_release(&ipa_qmi->client_handle);
	memset(&ipa_qmi->client_handle, 0, sizeof(ipa_qmi->client_handle));

	return ret;
}

/* With IPA v2.x the modem is not required to send a DRIVER_INIT_COMPLETE
 * request to the AP.  We start operation as soon as the
 * IPA_UC_RESPONSE_INIT_COMPLETED interrupt is triggered.
 */
void ipa_qmi_signal_uc_loaded(struct ipa *ipa)
{
	struct ipa_qmi *ipa_qmi = &ipa->qmi;

	/* This is needed only on IPA v2.x */
	if (ipa->version > IPA_VERSION_2_6L)
		return;

	mutex_lock(&ipa_qmi->handshake_lock);
	ipa_qmi->uc_ready = true;
	mutex_unlock(&ipa_qmi->handshake_lock);
	ipa_qmi_ready(ipa_qmi);
}

/* Tear down IPA QMI handles */
void ipa_qmi_teardown(struct ipa *ipa)
{
	/* Stop NEW_SERVER notifications from scheduling init_driver_work:
	 * the worker uses the client handle, which is released below, so
	 * no new work may be queued from this point on.
	 */
	mutex_lock(&ipa->qmi.modem_sq_lock);
	ipa->qmi.teardown_started = true;
	mutex_unlock(&ipa->qmi.modem_sq_lock);

	cancel_work_sync(&ipa->qmi.init_driver_work);

	/* Release the server handle first: releasing it drains its
	 * workqueue, so no server callback can still be running - and
	 * using the client handle - when the client handle goes away.
	 */
	qmi_handle_release(&ipa->qmi.server_handle);
	memset(&ipa->qmi.server_handle, 0, sizeof(ipa->qmi.server_handle));

	qmi_handle_release(&ipa->qmi.client_handle);
	memset(&ipa->qmi.client_handle, 0, sizeof(ipa->qmi.client_handle));
}
