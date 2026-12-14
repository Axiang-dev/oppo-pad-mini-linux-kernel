// SPDX-License-Identifier: GPL-2.0-only
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/iommu.h>
#include <linux/module.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/soc/qcom/apr.h>
#include <linux/unaligned.h>
#include <dt-bindings/soc/qcom,gpr.h>

#define AMDB_REGISTER 0x0100101e
#define AMDB_DEREGISTER 0x0100101f
#define AMDB_LOAD 0x01001020
#define AMDB_UNLOAD 0x01001022
#define AMDB_LOAD_RESPONSE 0x02001008
#define AMDB_PORT 3
#define APM_PORT 1
#define APM_GRAPH_OPEN 0x01001000
#define APM_GRAPH_PREPARE 0x01001001
#define APM_GRAPH_START 0x01001002
#define APM_GRAPH_STOP 0x01001003
#define APM_GRAPH_CLOSE 0x01001004
#define APM_SET_CFG 0x01001006
#define APM_MAP 0x0100100c
#define APM_UNMAP 0x0100100d
#define APM_MAP_RESPONSE 0x02001001
#define APM_MAP_UNCACHED 2
#define PCM_READ 0x0400100b
#define PCM_READ_DONE 0x05001005
#define PCM_WRITE 0x0400100a
#define PCM_WRITE_DONE 0x05001004
#define FEEDBACK_CAPTURE_PORT 0x4547
#define PLAYBACK_INPUT_PORT 0x6001
#define NXP_RX 0x1700b911
#define NXP_TX 0x1700b912
#define STOCK_VI_PROCESSOR 0x10012d19

#if __has_include("stock-speaker-graph.h")
#include "stock-speaker-graph.h"
static bool test_graph;
module_param(test_graph, bool, 0400);
static bool test_profile_zero;
module_param(test_profile_zero, bool, 0400);
static bool test_prepare_graph;
module_param(test_prepare_graph, bool, 0400);
static bool test_feedback_graph;
module_param(test_feedback_graph, bool, 0400);
static bool test_feedback_capture;
module_param(test_feedback_capture, bool, 0400);
static bool test_playback_silence;
module_param(test_playback_silence, bool, 0400);
static bool test_direct_clock;
module_param(test_direct_clock, bool, 0400);
extern int opd2515_speaker_direct_clock(bool enable);
extern int opd2515_speaker_direct_check(void);
extern int opd2515_speaker_direct_pulse(bool enable);
static int quiet_slot = -1;
module_param(quiet_slot, int, 0400);
static unsigned int quiet_peak = 60;
module_param(quiet_peak, uint, 0400);
MODULE_PARM_DESC(quiet_peak, "16-bit diagnostic peak, capped at 240");
static unsigned int quiet_lead_blocks = 2;
module_param(quiet_lead_blocks, uint, 0400);
MODULE_PARM_DESC(quiet_lead_blocks, "Number of silent diagnostic blocks before the tone");
static bool test_direct_receiver;
module_param(test_direct_receiver, bool, 0400);
#endif

struct registration_entry {
	u16 interface;
	u16 version;
	u32 type;
	u32 id;
	u16 filename_len;
	u16 tag_len;
	u32 status;
	char strings[36];
};

/* The two matching records from the OPD2515 ColorOS 16.0.10.500 MODM table. */
static const struct {
	u32 domain;
	u32 count;
	u32 version;
	struct registration_entry entries[2];
} registration = {
	GPR_DOMAIN_ID_ADSP, 2, 1, {
		{ 2, 3, 2, NXP_RX, 21, 14, 0, "libtfadsp_sb7_0_rx.socapi_tfadsp_rx" },
		{ 2, 3, 2, NXP_TX, 21, 14, 0, "libtfadsp_sb7_0_tx.socapi_tfadsp_tx" },
	},
};
static const u32 deregister[] = { GPR_DOMAIN_ID_ADSP, 2, NXP_RX, NXP_TX };
static bool hold_registration;
module_param(hold_registration, bool, 0400);

struct load_data {
	u32 domain;
	u32 status;
	u32 count;
	struct { u32 id, low, high; } module[2];
};

struct reply {
	struct completion done;
	u32 token;
	u32 command;
	u32 status;
	u32 map_handle;
	u32 captured[9];
	bool loaded;
	struct load_data data;
};

static struct device *held_apm;
static gpr_port_t *held_port;
static struct reply session_replies[2] = { {}, { .token = BIT(31) } };

#define CAPTURE_TOKEN_BIT BIT(31)

static int receive_reply(const struct gpr_resp_pkt *packet, void *priv, int unused)
{
	struct reply *replies = priv;
	struct reply *reply = &replies[!!(packet->hdr.token & CAPTURE_TOKEN_BIT)];
	struct gpr_ibasic_rsp_result_t result;

	if (packet->hdr.token != reply->token || packet->hdr.src_domain != GPR_DOMAIN_ID_ADSP)
		return 0;
	if (packet->hdr.opcode == GPR_BASIC_RSP_RESULT && packet->payload_size >= sizeof(result)) {
		memcpy(&result, packet->payload, sizeof(result));
		if (result.opcode != reply->command ||
		    ((reply->command == AMDB_LOAD || reply->command == APM_MAP ||
		      reply->command == PCM_READ || reply->command == PCM_WRITE) && !result.status))
			return 0;
		reply->status = result.status;
	} else if (packet->hdr.opcode == AMDB_LOAD_RESPONSE && reply->command == AMDB_LOAD &&
		   packet->payload_size >= offsetof(struct load_data, module)) {
		size_t header_size = offsetof(struct load_data, module);
		size_t payload_size;

		memcpy(&reply->data, packet->payload, header_size);
		if (reply->data.count > ARRAY_SIZE(reply->data.module))
			return 0;
		payload_size = reply->data.count * sizeof(reply->data.module[0]);
		if (packet->payload_size < header_size + payload_size)
			return 0;
		memcpy(reply->data.module, packet->payload + header_size, payload_size);
		reply->status = reply->data.status;
		reply->loaded = true;
	} else if (packet->hdr.opcode == APM_MAP_RESPONSE && reply->command == APM_MAP &&
		   packet->payload_size >= sizeof(u32)) {
		reply->map_handle = get_unaligned_le32(packet->payload);
		reply->status = reply->map_handle ? 0 : 1;
	} else if (packet->hdr.opcode == PCM_READ_DONE && reply->command == PCM_READ &&
		   packet->hdr.src_port == FEEDBACK_CAPTURE_PORT &&
		   packet->payload_size >= sizeof(reply->captured)) {
		memcpy(reply->captured, packet->payload, sizeof(reply->captured));
		reply->status = reply->captured[0];
	} else if (packet->hdr.opcode == PCM_WRITE_DONE && reply->command == PCM_WRITE &&
		   packet->hdr.src_port == PLAYBACK_INPUT_PORT && packet->payload_size >= 4 * sizeof(u32)) {
		memcpy(reply->captured, packet->payload, 4 * sizeof(u32));
		reply->status = reply->captured[3];
	} else {
		return 0;
	}
	complete(&reply->done);
	return 0;
}

static int send_request(gpr_port_t *port, struct reply *reply, u32 destination, u32 opcode,
			bool envelope, const void *body, size_t size)
{
	struct gpr_pkt *packet;
	size_t header_words = envelope ? 4 : 0;
	size_t length = sizeof(*packet) + header_words * sizeof(u32) + size;
	int ret;

	packet = kzalloc(length, GFP_KERNEL);
	if (!packet)
		return -ENOMEM;
	reinit_completion(&reply->done);
	reply->command = opcode;
	reply->loaded = false;
	packet->hdr.version = GPR_PKT_VER;
	packet->hdr.hdr_size = GPR_PKT_HEADER_WORD_SIZE;
	packet->hdr.pkt_size = length;
	packet->hdr.src_domain = GPR_DOMAIN_ID_APPS;
	packet->hdr.dest_domain = GPR_DOMAIN_ID_ADSP;
	packet->hdr.src_port = port->id;
	packet->hdr.dest_port = destination;
	packet->hdr.token = ++reply->token;
	packet->hdr.opcode = opcode;
	if (envelope)
		packet->payload[3] = size;
	memcpy(&packet->payload[header_words], body, size);
	ret = gpr_send_port_pkt(port, packet);
	kfree(packet);
	return ret < 0 ? ret : 0;
}

static int wait_reply(struct reply *reply, u32 opcode)
{
	if (!wait_for_completion_timeout(&reply->done, msecs_to_jiffies(1500)))
		return -ETIMEDOUT;
	pr_info("opd-amdb: opcode=%#x dsp_status=%#x\n", opcode, reply->status);
	return reply->status ? -EREMOTEIO : 0;
}

static int request_to(gpr_port_t *port, struct reply *reply, u32 destination, u32 opcode,
		      bool envelope, const void *body, size_t size)
{
	int ret = send_request(port, reply, destination, opcode, envelope, body, size);

	if (!ret)
		ret = wait_reply(reply, opcode);
	if (ret)
		pr_info("opd-amdb: opcode=%#x rc=%d\n", opcode, ret);
	return ret;
}

static int request(gpr_port_t *port, struct reply *reply, u32 opcode,
		   const void *body, size_t size)
{
	u32 destination = opcode >= APM_GRAPH_OPEN && opcode <= APM_SET_CFG ? APM_PORT : AMDB_PORT;

	return request_to(port, reply, destination, opcode, true, body, size);
}

#if __has_include("stock-speaker-graph.h")
static int start_feedback(gpr_port_t *port, struct reply *reply)
{
	int ret;

	ret = request(port, reply, APM_GRAPH_START, speaker_feedback_graph, sizeof(speaker_feedback_graph));
	if (ret)
		return ret;
	msleep(500);
	return request(port, reply, APM_GRAPH_STOP, speaker_feedback_graph, sizeof(speaker_feedback_graph));
}

static int collect_feedback(struct device *apm, gpr_port_t *port, struct reply *reply)
{
	const size_t buffer_size = 4096;
	const size_t guard_size = 4096;
	const size_t write_offset = buffer_size + guard_size;
	const size_t allocation_size = write_offset + (test_playback_silence ? buffer_size : 0);
	const u8 *graphs = test_playback_silence ? speaker_graph_close : speaker_feedback_graph;
	size_t graphs_size = test_playback_silence ? sizeof(speaker_graph_close) :
						     sizeof(speaker_feedback_graph);
	u32 map[] = { 3 | (1 << 16), APM_MAP_UNCACHED, 0, 0, allocation_size };
	u32 read[] = { 0, 0, 0, buffer_size, 0, 0, 0, 0 };
	u32 write[] = { 0, 0, 0, 3840, 0, 0, 0, 0, 0, 0, 0 };
	struct of_phandle_args spec;
	struct device_node *node;
	struct platform_device *dai;
	dma_addr_t address;
	u64 remote;
	void *buffer;
	u32 handle;
	int ret, stop, release;
	int (*pulse)(bool enable) = NULL;
	bool pulse_started = false;
	unsigned int step = 0;
	unsigned int iterations = quiet_slot < 0 ? 1 : quiet_lead_blocks + 7;
	bool mapped = false;
	struct reply *capture = test_playback_silence ? reply + 1 : reply;

	node = of_get_child_by_name(apm->of_node, "dais");
	if (!node)
		return -ENODEV;
	ret = of_parse_phandle_with_args(node, "iommus", "#iommu-cells", 0, &spec);
	dai = ret ? NULL : of_find_device_by_node(node);
	if (!ret)
		of_node_put(spec.np);
	of_node_put(node);
	if (!dai)
		return -ENODEV;
	ret = -ENODEV;
	if (!device_iommu_mapped(&dai->dev))
		goto put_dai;
	buffer = dma_alloc_coherent(&dai->dev, allocation_size, &address, GFP_KERNEL);
	ret = -ENOMEM;
	if (!buffer)
		goto put_dai;
	ret = -ERANGE;
	if (upper_32_bits(address))
		goto free_buffer;
	remote = address | ((u64)(spec.args[0] & 0xf) << 32);
	map[2] = lower_32_bits(remote);
	map[3] = upper_32_bits(remote);
	ret = request_to(port, reply, APM_PORT, APM_MAP, false, map, sizeof(map));
	if (ret) {
		mapped = ret == -ETIMEDOUT;
		goto free_buffer;
	}
	handle = reply->map_handle;
	mapped = true;
	ret = request(port, reply, APM_GRAPH_START, graphs, graphs_size);
	if (ret)
		goto unmap;
	if (test_direct_clock && test_direct_receiver && test_playback_silence) {
		int (*check)(void) = symbol_get(opd2515_speaker_direct_check);

		ret = check ? check() : -ENODEV;
		if (check)
			symbol_put(opd2515_speaker_direct_check);
		pr_info("opd-amdb: amplifier receivers rc=%d\n", ret);
		if (ret)
			goto stop_graph;
	}
	if (quiet_slot >= 0 && !SPEAKER_RX_TAP) {
		pulse = symbol_get(opd2515_speaker_direct_pulse);
		ret = pulse ? pulse(true) : -ENODEV;
		if (ret)
			goto stop_graph;
		pulse_started = true;
		msleep(55);
	}
sample:
	read[0] = map[2];
	read[1] = map[3];
	read[2] = handle;
	memset(buffer, 0xa5, write_offset);
	dma_wmb();
	if (test_playback_silence) {
		ret = send_request(port, capture, FEEDBACK_CAPTURE_PORT, PCM_READ, false,
				   read, sizeof(read));
		if (ret)
			goto stop_graph;
	}
	if (test_playback_silence) {
		write[0] = lower_32_bits(remote + write_offset);
		write[1] = upper_32_bits(remote + write_offset);
		write[2] = handle;
		memset(buffer + write_offset, 0, buffer_size);
		if (quiet_slot >= 0 && step >= quiet_lead_blocks && step < quiet_lead_blocks + 4) {
			__le16 *samples = buffer + write_offset;
			unsigned int i;

			for (i = 0; i < write[3] / 4; i++) {
				int phase = i % 48;
				int ramp = (phase < 24 ? phase : 48 - phase) - 12;
				int value = ramp * (int)quiet_peak / 12;

				samples[2 * i + quiet_slot] = cpu_to_le16(value);
			}
		}
		dma_wmb();
		ret = request_to(port, reply, PLAYBACK_INPUT_PORT, PCM_WRITE, false, write, sizeof(write));
		if (ret)
			goto stop_graph;
		if (reply->captured[0] != write[0] || reply->captured[1] != write[1] ||
		    reply->captured[2] != handle) {
			ret = -EBADMSG;
			goto stop_graph;
		}
		pr_info("opd-amdb: playback block %u acknowledged bytes=%u\n", step, write[3]);
	}
	if (test_playback_silence)
		ret = wait_reply(capture, PCM_READ);
	else
		ret = request_to(port, capture, FEEDBACK_CAPTURE_PORT, PCM_READ, false,
				 read, sizeof(read));
	if (!ret) {
		u32 bytes = capture->captured[4];

		if (capture->captured[1] != read[0] || capture->captured[2] != read[1] ||
		    capture->captured[3] != handle || bytes > buffer_size) {
			ret = -EBADMSG;
		} else {
			unsigned int i, peak[4] = {}, untouched = 0;

			dma_rmb();
			for (i = 0; i + 1 < bytes; i += 2) {
				unsigned int lane = (i / 2) % ARRAY_SIZE(peak);
				u16 sample = get_unaligned_le16(buffer + i);

				if (sample == 0xa5a5) {
					untouched++;
					continue;
				}
				peak[lane] = max(peak[lane], (unsigned int)abs((int)(s16)sample));
			}
			pr_info("opd-amdb: feedback block=%u slot=%d halfword_peak=%u,%u,%u,%u sentinel=%u\n",
				step, quiet_slot, peak[0], peak[1], peak[2], peak[3], untouched);
			pr_info("opd-amdb: feedback capture bytes=%u frames=%u changed=%d nonzero=%d pad_zero=%d guard_intact=%d\n",
				bytes, capture->captured[8], !!memchr_inv(buffer, 0xa5, bytes),
				!!memchr_inv(buffer, 0, bytes),
				!memchr_inv(buffer + bytes, 0, buffer_size - bytes),
				!memchr_inv(buffer + buffer_size, 0xa5, guard_size));
			if (memchr_inv(buffer + buffer_size, 0xa5, guard_size))
				ret = -EOVERFLOW;
		}
	}
	if (!ret && ++step < iterations)
		goto sample;
stop_graph:
	if (pulse_started)
		pulse(false);
	if (pulse)
		symbol_put(opd2515_speaker_direct_pulse);
	stop = request(port, reply, APM_GRAPH_STOP, graphs, graphs_size);
	if (!ret)
		ret = stop;
unmap:
	release = request_to(port, reply, APM_PORT, APM_UNMAP, false, &handle, sizeof(handle));
	mapped = release != 0;
	if (!ret)
		ret = release;
free_buffer:
	if (!mapped)
		dma_free_coherent(&dai->dev, allocation_size, buffer, address);
	else
		pr_warn("opd-amdb: retaining DMA buffer because DSP unmap is unverified\n");
put_dai:
	put_device(&dai->dev);
	return ret;
}

static int test_silent_graph(struct device *apm, gpr_port_t *port, struct reply *reply)
{
	const u8 *record = test_profile_zero ? speaker_nxp_profile_zero : speaker_nxp_config;
	const u8 *end = record + (test_profile_zero ? sizeof(speaker_nxp_profile_zero) :
						     sizeof(speaker_nxp_config));
	int (*clock)(bool enable) = NULL;
	int ret, close_ret;
	bool clock_enabled = false;

	if (!quiet_peak || quiet_peak > 240 || quiet_lead_blocks > 50 ||
	    quiet_slot < -1 || quiet_slot > 1 || (quiet_slot >= 0 &&
	    !(test_direct_clock && test_direct_receiver && test_playback_silence &&
	      test_profile_zero && test_prepare_graph && test_feedback_graph && test_feedback_capture)))
		return -EINVAL;

	ret = request(port, reply, APM_GRAPH_OPEN, speaker_graph_open, sizeof(speaker_graph_open));
	if (ret)
		return ret;
	ret = request(port, reply, APM_SET_CFG, speaker_vi_config, sizeof(speaker_vi_config));
	if (ret)
		goto close;
	while (record < end) {
		size_t length = 16 + ALIGN(get_unaligned_le32(record + 8), 8);
		int status;

		if (length > end - record) {
			ret = -EINVAL;
			break;
		}
		status = request(port, reply, APM_SET_CFG, record, length);
		pr_info("opd-amdb: NXP config iid=%#x pid=%#x rc=%d\n",
			get_unaligned_le32(record), get_unaligned_le32(record + 4), status);
		if (!ret)
			ret = status;
		record += length;
	}
	if (!ret && test_profile_zero && test_prepare_graph) {
		ret = request(port, reply, APM_SET_CFG, speaker_endpoint_config,
			      sizeof(speaker_endpoint_config));
		if (!ret && test_feedback_capture)
			ret = request(port, reply, APM_SET_CFG, speaker_feedback_capture,
				      sizeof(speaker_feedback_capture));
		if (!ret && test_playback_silence)
			ret = request_to(port, reply, PLAYBACK_INPUT_PORT, APM_SET_CFG, true,
					 speaker_playback_format, sizeof(speaker_playback_format));
		if (!ret)
			ret = request(port, reply, APM_GRAPH_PREPARE, speaker_graph_close,
				      sizeof(speaker_graph_close));
		if (!ret && test_feedback_graph) {
			if (test_direct_clock) {
				clock = symbol_get(opd2515_speaker_direct_clock);
				ret = clock ? clock(true) : -ENODEV;
				pr_info("opd-amdb: secondary MI2S clock start rc=%d\n", ret);
				if (ret)
					goto close;
				clock_enabled = true;
			}
			if (test_feedback_capture) {
				ret = collect_feedback(apm, port, reply);
			} else {
				ret = start_feedback(port, reply);
			}
		}
	}
close:
	close_ret = request(port, reply, APM_GRAPH_CLOSE, speaker_graph_close, sizeof(speaker_graph_close));
	if (clock_enabled)
		pr_info("opd-amdb: secondary MI2S clock stop rc=%d\n", clock(false));
	if (clock)
		symbol_put(opd2515_speaker_direct_clock);
	return ret ?: close_ret;
}
#endif

static int match_adsp_apm(struct device *dev, const void *unused)
{
	gpr_device_t *gdev = to_apr_device(dev);

	return strstarts(dev_name(dev), "gprsvc:") && gdev->domain_id == GPR_DOMAIN_ID_ADSP &&
	       gdev->svc_id == 1;
}

static int __init opd_amdb_probe(void)
{
	struct load_data load = { GPR_DOMAIN_ID_ADSP, 0, 2, { { NXP_RX }, { NXP_TX } } };
	struct load_data vi = { GPR_DOMAIN_ID_ADSP, 0, 1, { { STOCK_VI_PROCESSOR } } };
	size_t vi_size = offsetof(struct load_data, module) + sizeof(vi.module[0]);
	struct device *dev;
	struct reply *reply = &session_replies[0];
	gpr_port_t *port;
	int ret;

	dev = bus_find_device(&aprbus, NULL, NULL, match_adsp_apm);
	if (!dev)
		return -ENODEV;
	init_completion(&session_replies[0].done);
	init_completion(&session_replies[1].done);
	port = gpr_alloc_port(to_apr_device(dev), dev, receive_reply, session_replies);
	if (IS_ERR(port)) {
		ret = PTR_ERR(port);
		goto put_dev;
	}
	ret = request(port, reply, AMDB_REGISTER, &registration, sizeof(registration));
	if (ret)
		goto free_port;
	ret = request(port, reply, AMDB_LOAD, &load, sizeof(load));
	if (reply->loaded && reply->data.count == 2) {
		load = reply->data;
		pr_info("opd-amdb: RX=%d TX=%d\n",
			!!(load.module[0].low | load.module[0].high),
			!!(load.module[1].low | load.module[1].high));
		if (load.module[0].low || load.module[0].high || load.module[1].low || load.module[1].high) {
			int unload = request(port, reply, AMDB_UNLOAD, &load, sizeof(load));

			if (hold_registration && unload)
				ret = unload;
		}
	}
	if (hold_registration && !ret && (load.module[0].low || load.module[0].high)) {
		held_apm = dev;
		held_port = port;
		return 0;
	}
	if (hold_registration && !ret)
		ret = -ENODEV;
#if __has_include("stock-speaker-graph.h")
	if (!ret && test_graph)
		ret = test_silent_graph(dev, port, reply);
#endif
	request(port, reply, AMDB_DEREGISTER, deregister, sizeof(deregister));
	if (!ret && !request(port, reply, AMDB_LOAD, &vi, vi_size) && reply->loaded &&
	    reply->data.count == 1 && reply->data.module[0].id == STOCK_VI_PROCESSOR) {
		vi = reply->data;
		pr_info("opd-amdb: stock VI processor %#x available=%d\n", STOCK_VI_PROCESSOR,
			!!(vi.module[0].low | vi.module[0].high));
		if (vi.module[0].low || vi.module[0].high)
			request(port, reply, AMDB_UNLOAD, &vi, vi_size);
	}
free_port:
	gpr_free_port(port);
put_dev:
	put_device(dev);
	return ret;
}

static void __exit opd_amdb_exit(void)
{
	if (held_port) {
		request(held_port, &session_replies[0], AMDB_DEREGISTER, deregister, sizeof(deregister));
		gpr_free_port(held_port);
		put_device(held_apm);
	}
}

module_init(opd_amdb_probe);
module_exit(opd_amdb_exit);
MODULE_DESCRIPTION("OPD2515 NXP speaker protection AMDB load diagnostic");
MODULE_LICENSE("GPL");
