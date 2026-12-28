/* Diagnostic grafts. Included by the isolated q6apm build. */
#include <linux/unaligned.h>
#include "opd-alsa-rx-graft.h"
#include "stock-speaker-graph.h"

static int opd_alsa_send(struct q6apm *apm, const struct gpr_pkt *original,
			 u32 opcode, const u8 *data, size_t length)
{
	const size_t offset = GPR_HDR_SIZE + APM_CMD_HDR_SIZE;
	struct gpr_pkt *packet;
	int ret;

	packet = audioreach_alloc_apm_cmd_pkt(length, opcode,
					     opcode == APM_CMD_GRAPH_OPEN ? original->hdr.token : 0);
	if (IS_ERR(packet))
		return PTR_ERR(packet);
	memcpy((u8 *)packet + offset, data, length);
	packet->hdr.dest_domain = original->hdr.dest_domain;
	ret = audioreach_send_cmd_sync(&apm->gdev->dev, apm->gdev, &apm->result, &apm->lock,
				      NULL, &apm->wait, packet, 0);
	kfree(packet);
	return ret;
}

static int opd_alsa_configure(struct q6apm *apm, const struct gpr_pkt *original,
			      const u8 *record, size_t size, u32 iid)
{
	const u8 *end = record + size;
	while (record < end) {
		size_t length;

		if (end - record < 16)
			return -EINVAL;
		length = 16 + ALIGN((size_t)get_unaligned_le32(record + 8), 8);

		if (length > end - record)
			return -EINVAL;
		if (get_unaligned_le32(record) == iid) {
			int ret = opd_alsa_send(apm, original, APM_CMD_SET_CFG, record, length);

			pr_debug("opd-alsa-nxp iid=%#x param=%#x rc=%d\n",
				iid, get_unaligned_le32(record + 4), ret);
			if (ret)
				return ret;
		}
		record += length;
	}
	return 0;
}

static bool opd_alsa_matches(const struct gpr_pkt *pkt, const u8 *expected, size_t length)
{
	const size_t offset = GPR_HDR_SIZE + APM_CMD_HDR_SIZE;

	return pkt->hdr.pkt_size == offset + length &&
	       !memcmp((const u8 *)pkt + offset, expected, length);
}

static int opd_alsa_open_rx(struct q6apm *apm, const struct gpr_pkt *original)
{
	int ret = opd_alsa_send(apm, original, APM_CMD_GRAPH_OPEN,
			      opd_alsa_rx_graft, sizeof(opd_alsa_rx_graft));

	pr_info("opd-alsa-nxp RX graph open rc=%d\n", ret);
	if (ret)
		return ret;
	return opd_alsa_configure(apm, original, speaker_nxp_profile_zero,
				  sizeof(speaker_nxp_profile_zero), 0x40cc);
}

#if OPD_ALSA_HAS_TX
static int opd_alsa_open_tx(struct q6apm *apm, const struct gpr_pkt *original)
{
	int ret = opd_alsa_send(apm, original, APM_CMD_GRAPH_OPEN,
			      opd_alsa_tx_graft, sizeof(opd_alsa_tx_graft));

	pr_info("opd-alsa-nxp TX graph open rc=%d\n", ret);
	if (!ret)
		ret = opd_alsa_configure(apm, original, speaker_vi_config, sizeof(speaker_vi_config),
					 0x40ee);
	if (!ret)
		ret = opd_alsa_configure(apm, original, speaker_nxp_profile_zero,
					 sizeof(speaker_nxp_profile_zero), 0x4032);
	return ret;
}
#endif
