// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2020, The Linux Foundation. All rights reserved.
 * Copyright (c) 2024 Qualcomm Innovation Center, Inc. All rights reserved.
 */

#include <linux/bitfield.h>
#include <linux/clk.h>
#include <linux/interconnect.h>
#include <linux/interconnect-provider.h>
#include <linux/module.h>
#include <linux/opd2515_icc_trace.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/slab.h>

#include "bcm-voter.h"
#include "icc-common.h"
#include "icc-rpmh.h"

#ifdef CONFIG_OPD2515_VISUAL_ENTRY
extern void opd2515_visual_log(const char *fmt, ...);
#define OPD_ICC_LOG(...) opd2515_visual_log(__VA_ARGS__)
#define OPD_ICC_NODE_LOG(device, qn, ...) do { \
	if ((!strcmp(dev_name(device), "31100000.interconnect") && \
	     !strcmp((qn)->name, "alm_gpu_tcu")) || \
	    (!strcmp(dev_name(device), "1500000.interconnect") && \
	     !strcmp((qn)->name, "qnm_gemnoc_cnoc"))) \
		OPD_ICC_LOG(__VA_ARGS__); \
} while (0)
#else
#define OPD_ICC_LOG(...) do { } while (0)
#define OPD_ICC_NODE_LOG(device, qn, ...) do { (void)(qn); } while (0)
#endif

/* QNOC QoS */
#define QOSGEN_MAINCTL_LO(p, qp)	(0x8 + (p->port_offsets[qp]))
#define QOS_SLV_URG_MSG_EN_MASK		GENMASK(3, 3)
#define QOS_DFLT_PRIO_MASK		GENMASK(6, 4)
#define QOS_DISABLE_MASK		GENMASK(24, 24)

/**
 * qcom_icc_set_qos - initialize static QoS configurations
 * @qp: qcom icc provider to which @node belongs
 * @node: qcom icc node to operate on
 */
static void qcom_icc_set_qos(struct qcom_icc_provider *qp,
			     struct qcom_icc_node *node)
{
	const struct qcom_icc_qosbox *qos = node->qosbox;
	int port;

	for (port = 0; port < qos->num_ports; port++) {
		regmap_update_bits(qp->regmap, QOSGEN_MAINCTL_LO(qos, port),
				   QOS_DISABLE_MASK,
				   FIELD_PREP(QOS_DISABLE_MASK, qos->prio_fwd_disable));

		regmap_update_bits(qp->regmap, QOSGEN_MAINCTL_LO(qos, port),
				   QOS_DFLT_PRIO_MASK,
				   FIELD_PREP(QOS_DFLT_PRIO_MASK, qos->prio));

		regmap_update_bits(qp->regmap, QOSGEN_MAINCTL_LO(qos, port),
				   QOS_SLV_URG_MSG_EN_MASK,
				   FIELD_PREP(QOS_SLV_URG_MSG_EN_MASK, qos->urg_fwd));
	}
}

/**
 * qcom_icc_pre_aggregate - cleans up stale values from prior icc_set
 * @node: icc node to operate on
 */
void qcom_icc_pre_aggregate(struct icc_node *node)
{
	size_t i;
	struct qcom_icc_node *qn;
	struct qcom_icc_provider *qp;

	qn = node->data;
	qp = to_qcom_provider(node->provider);
	OPD_ICC_NODE_LOG(qp->dev, qn, "ICC PREAGG %s", qn->name);

	for (i = 0; i < QCOM_ICC_NUM_BUCKETS; i++) {
		qn->sum_avg[i] = 0;
		qn->max_peak[i] = 0;
	}

	for (i = 0; i < qn->num_bcms; i++)
		qcom_icc_bcm_voter_add(qp->voter, qn->bcms[i]);
}
EXPORT_SYMBOL_GPL(qcom_icc_pre_aggregate);

/**
 * qcom_icc_aggregate - aggregate bw for buckets indicated by tag
 * @node: node to aggregate
 * @tag: tag to indicate which buckets to aggregate
 * @avg_bw: new bw to sum aggregate
 * @peak_bw: new bw to max aggregate
 * @agg_avg: existing aggregate avg bw val
 * @agg_peak: existing aggregate peak bw val
 */
int qcom_icc_aggregate(struct icc_node *node, u32 tag, u32 avg_bw,
		       u32 peak_bw, u32 *agg_avg, u32 *agg_peak)
{
	size_t i;
	struct qcom_icc_node *qn;

	qn = node->data;
	OPD_ICC_NODE_LOG(node->provider->dev, qn, "ICC AGG %s", qn->name);

	if (!tag)
		tag = QCOM_ICC_TAG_ALWAYS;

	for (i = 0; i < QCOM_ICC_NUM_BUCKETS; i++) {
		if (tag & BIT(i)) {
			qn->sum_avg[i] += avg_bw;
			qn->max_peak[i] = max_t(u32, qn->max_peak[i], peak_bw);
		}

		if (node->init_avg || node->init_peak) {
			qn->sum_avg[i] = max_t(u64, qn->sum_avg[i], node->init_avg);
			qn->max_peak[i] = max_t(u64, qn->max_peak[i], node->init_peak);
		}
	}

	*agg_avg += avg_bw;
	*agg_peak = max_t(u32, *agg_peak, peak_bw);

	return 0;
}
EXPORT_SYMBOL_GPL(qcom_icc_aggregate);

/**
 * qcom_icc_set - set the constraints based on path
 * @src: source node for the path to set constraints on
 * @dst: destination node for the path to set constraints on
 *
 * Return: 0 on success, or an error code otherwise
 */
#ifdef CONFIG_OPD2515_VISUAL_ENTRY
/* Only the scoped boot probe task accesses this result. */
static int opd2515_boot_vote_error;
#endif

int qcom_icc_set(struct icc_node *src, struct icc_node *dst)
{
	struct qcom_icc_provider *qp;
	struct icc_node *node;
	struct qcom_icc_node *qn;
	int ret;

	if (!src)
		node = dst;
	else
		node = src;

	qp = to_qcom_provider(node->provider);

	qn = node->data;
	OPD_ICC_NODE_LOG(qp->dev, qn, "ICC SET %s", qn->name);
	ret = qcom_icc_bcm_voter_commit(qp->voter);
#ifdef CONFIG_OPD2515_VISUAL_ENTRY
	if (READ_ONCE(opd2515_icc_trace_task) == current) {
		OPD_COMMIT_LOG("BOOT VOTE %s RET %d", qn->name, ret);
		opd2515_boot_vote_error = ret;
	}
#endif
	(void)ret;
	OPD_ICC_NODE_LOG(qp->dev, qn, "ICC SET DONE %s", qn->name);

	return 0;
}
EXPORT_SYMBOL_GPL(qcom_icc_set);

static int qcom_icc_get_bw(struct icc_node *node, u32 *avg, u32 *peak)
{
	struct qcom_icc_node *qn = node->data;
	u32 avg_max = 0;
	u32 peak_max = 0;
	u64 x, y;
	int i;

	if (!qn->num_bcms) {
		*avg = INT_MAX;
		*peak = INT_MAX;

		return 0;
	}

	for (i = 0; i < qn->num_bcms; ++i) {
		struct qcom_icc_bcm *bcm = qn->bcms[i];

		/* Use AMC vote for boot-up */
		x = bcm->vote_x[QCOM_ICC_BUCKET_AMC];
		y = bcm->vote_y[QCOM_ICC_BUCKET_AMC];

		/* Consider enable mask and convert to INT_MAX */
		if (bcm->enable_mask) {
			if (x & bcm->enable_mask)
				avg_max = INT_MAX;
			if (y & bcm->enable_mask)
				peak_max = INT_MAX;
		} else {
			if (x) {
				x *= le32_to_cpu(bcm->aux_data.unit);
				do_div(x, bcm->vote_scale);
				x *= qn->buswidth * qn->channels;
				do_div(x, le16_to_cpu(bcm->aux_data.width));

				avg_max = max(avg_max, x);
			}

			if (y) {
				y *= le32_to_cpu(bcm->aux_data.unit);
				do_div(y, bcm->vote_scale);
				y *= qn->buswidth;
				do_div(y, le16_to_cpu(bcm->aux_data.width));

				peak_max = max(peak_max, y);
			}
		}
	}

	*avg = avg_max;
	*peak = peak_max;

	return 0;
}

/**
 * qcom_icc_bcm_init - populates bcm aux data and connect qnodes
 * @bcm: bcm to be initialized
 * @dev: associated provider device
 *
 * Return: 0 on success, or an error code otherwise
 */
int qcom_icc_bcm_init(struct qcom_icc_bcm *bcm, struct device *dev)
{
	struct qcom_icc_node *qn;
	const struct bcm_db *data;
	size_t data_count;
	int i;

	/* BCM is already initialised*/
	if (bcm->addr)
		return 0;

	bcm->addr = cmd_db_read_addr(bcm->name);
	if (!bcm->addr) {
		dev_err(dev, "%s could not find RPMh address\n",
			bcm->name);
		return -EINVAL;
	}

	data = cmd_db_read_aux_data(bcm->name, &data_count);
	if (IS_ERR(data)) {
		dev_err(dev, "%s command db read error (%ld)\n",
			bcm->name, PTR_ERR(data));
		return PTR_ERR(data);
	}
	if (!data_count) {
		dev_err(dev, "%s command db missing or partial aux data\n",
			bcm->name);
		return -EINVAL;
	}

	bcm->aux_data = *data;
	INIT_LIST_HEAD(&bcm->list);
	INIT_LIST_HEAD(&bcm->ws_list);

	if (!bcm->vote_scale)
		bcm->vote_scale = 1000;

	/* Link Qnodes to their respective BCMs */
	for (i = 0; i < bcm->num_nodes; i++) {
		qn = bcm->nodes[i];
		qn->bcms[qn->num_bcms] = bcm;
		qn->num_bcms++;
	}

	return 0;
}
EXPORT_SYMBOL_GPL(qcom_icc_bcm_init);

/**
 * qcom_icc_rpmh_configure_qos - configure QoS parameters
 * @qp: qcom icc provider associated with QoS endpoint nodes
 *
 * Return: 0 on success, or an error code otherwise
 */
static int qcom_icc_rpmh_configure_qos(struct qcom_icc_provider *qp)
{
	struct qcom_icc_node *qnode;
	size_t i;
	int ret;

	ret = clk_bulk_prepare_enable(qp->num_clks, qp->clks);
	if (ret)
		return ret;

	for (i = 0; i < qp->num_nodes; i++) {
		qnode = qp->nodes[i];
		if (!qnode)
			continue;

		if (qnode->qosbox)
			qcom_icc_set_qos(qp, qnode);
	}

	clk_bulk_disable_unprepare(qp->num_clks, qp->clks);

	return ret;
}

static bool opd2515_skip_hlos_boot_reads(struct device *dev)
{
	struct device_node *voter, *hlos;
	bool skip;

	if (!IS_ENABLED(CONFIG_OPD2515_VISUAL_ENTRY) ||
	    !of_machine_is_compatible("oppo,opd2515"))
		return false;

	voter = of_parse_phandle(dev->of_node, "qcom,bcm-voters", 0);
	hlos = of_find_node_by_path("/soc@0/rsc@18900000/bcm-voter");
	skip = voter && voter == hlos;
	of_node_put(hlos);
	of_node_put(voter);
	return skip;
}

int qcom_icc_rpmh_probe(struct platform_device *pdev)
{
	const struct qcom_icc_desc *desc;
	struct device *dev = &pdev->dev;
	struct icc_onecell_data *data;
	struct icc_provider *provider;
	struct qcom_icc_node * const *qnodes, *qn;
	struct qcom_icc_provider *qp;
	struct icc_node *node;
	size_t num_nodes, i, j;
	bool skip_boot_reads;
	bool skip_hlos_boot_reads;
	bool trace_cnoc_boot_votes;
	bool trace_boot_votes __maybe_unused;
	int ret;

	OPD_ICC_LOG("ICC PROBE %s", dev_name(dev));
	desc = of_device_get_match_data(dev);
	if (!desc) {
		OPD_ICC_LOG("ICC NO DESC");
		return -EINVAL;
	}

	qnodes = desc->nodes;
	num_nodes = desc->num_nodes;
	OPD_ICC_LOG("ICC DESC NODES %u BCM %u", (unsigned int)num_nodes,
		    (unsigned int)desc->num_bcms);

	qp = devm_kzalloc(dev, sizeof(*qp), GFP_KERNEL);
	if (!qp)
		return -ENOMEM;

	data = devm_kzalloc(dev, struct_size(data, nodes, num_nodes), GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	data->num_nodes = num_nodes;

	provider = &qp->provider;
	provider->dev = dev;
	provider->set = qcom_icc_set;
	/*
	 * Programming the QoS registers below requires the NoC to be clocked,
	 * which during probe is only guaranteed by the INT_MAX initial votes
	 * the interconnect core applies when get_bw() is absent.
	 */
	if (!desc->config)
		provider->get_bw = qcom_icc_get_bw;
	provider->pre_aggregate = qcom_icc_pre_aggregate;
	provider->aggregate = qcom_icc_aggregate;
	provider->xlate_extended = qcom_icc_xlate_extended;
	provider->data = data;

	icc_provider_init(provider);

	qp->dev = dev;
	qp->bcms = desc->bcms;
	qp->nodes = desc->nodes;
	qp->num_bcms = desc->num_bcms;
	qp->num_nodes = desc->num_nodes;

	OPD_ICC_LOG("ICC VOTER GET");
	qp->voter = of_bcm_voter_get(qp->dev, NULL);
	if (IS_ERR(qp->voter)) {
		OPD_ICC_LOG("ICC VOTER ERR %ld", PTR_ERR(qp->voter));
		return PTR_ERR(qp->voter);
	}
	OPD_ICC_LOG("ICC VOTER OK");

	/*
	 * OPD2515 GEM NoC boot reads time out without reclaiming their
	 * active TCS slots. Preserve the existing initial write path so
	 * this diagnostic can check it with no reads queued here.
	 */
	skip_boot_reads = IS_ENABLED(CONFIG_OPD2515_VISUAL_ENTRY) &&
			  of_machine_is_compatible("oppo,opd2515") &&
			  of_device_is_compatible(dev->of_node, "qcom,kaanapali-gem-noc");
	/*
	 * All diagnostic HLOS providers share three active TCS slots.
	 * Avoid probe-time reads on this voter while preserving normal votes.
	 */
	skip_hlos_boot_reads = opd2515_skip_hlos_boot_reads(dev);
	trace_cnoc_boot_votes = skip_hlos_boot_reads &&
				of_device_is_compatible(dev->of_node, "qcom,kaanapali-cnoc-main");
	trace_boot_votes = skip_boot_reads || trace_cnoc_boot_votes;

	for (i = 0; i < qp->num_bcms; i++) {
		OPD_ICC_LOG("BCM INIT %u/%u %s", (unsigned int)(i + 1),
			    (unsigned int)qp->num_bcms, qp->bcms[i]->name);
		ret = qcom_icc_bcm_init(qp->bcms[i], dev);
		if (skip_hlos_boot_reads) {
			OPD_ICC_LOG("HLOS READ SKIP %s %s INIT %d",
				    dev_name(dev), qp->bcms[i]->name, ret);
			continue;
		}
		OPD_ICC_LOG("BCM READY %u/%u %s", (unsigned int)(i + 1),
			    (unsigned int)qp->num_bcms, qp->bcms[i]->name);
		OPD_ICC_LOG("BCM BW %u/%u %s", (unsigned int)(i + 1),
			    (unsigned int)qp->num_bcms, qp->bcms[i]->name);
		qcom_icc_bcm_get_bw(qp->voter, qp->bcms[i]);
	}

	OPD_ICC_LOG("ICC NODES START");
	for (i = 0; i < num_nodes; i++) {
		qn = qnodes[i];
		if (!(i & 15))
			OPD_ICC_LOG("ICC NODE %u/%u %s", (unsigned int)i,
				    (unsigned int)num_nodes, qn ? qn->name : "null");
		if (!qn)
			continue;

		OPD_ICC_NODE_LOG(dev, qn, "NODE %zu/%zu %s ENTER",
				 i, num_nodes, qn->name);
		if (!qn->node) {
			OPD_ICC_NODE_LOG(dev, qn, "NODE CREATE %s", qn->name);
			qn->node = icc_node_create_dyn();
			OPD_ICC_NODE_LOG(dev, qn, "NODE CREATED %s %d",
					 qn->name, PTR_ERR_OR_ZERO(qn->node));
		} else {
			OPD_ICC_NODE_LOG(dev, qn, "NODE REUSE %s", qn->name);
		}

		node = qn->node;
		if (IS_ERR(node)) {
			ret = PTR_ERR(node);
			goto err_remove_nodes;
		}

		OPD_ICC_NODE_LOG(dev, qn, "NODE NAME %s", qn->name);
		ret = icc_node_set_name(node, provider, qn->name);
		OPD_ICC_NODE_LOG(dev, qn, "NODE NAMED %s %d", qn->name, ret);
		if (ret) {
			icc_node_destroy(node->id);
			goto err_remove_nodes;
		}

		node->data = qn;
		OPD_ICC_NODE_LOG(dev, qn, "NODE ADD %s", qn->name);
#ifdef CONFIG_OPD2515_VISUAL_ENTRY
		if (trace_boot_votes) {
			opd2515_boot_vote_error = 0;
			WRITE_ONCE(opd2515_icc_trace_task, current);
		}
#endif
		icc_node_add(node, provider);
#ifdef CONFIG_OPD2515_VISUAL_ENTRY
		if (trace_boot_votes) {
			WRITE_ONCE(opd2515_icc_trace_task, NULL);
			ret = opd2515_boot_vote_error;
			if (ret) {
				OPD_ICC_LOG("ICC PROBE ABORT %s RET %d",
					    qn->name, ret);
				/* Drop pointers to nodes the cleanup will destroy. */
				list_for_each_entry(node, &provider->nodes, node_list)
					((struct qcom_icc_node *)node->data)->node = NULL;
				goto err_remove_nodes;
			}
		}
#endif
		OPD_ICC_NODE_LOG(dev, qn, "NODE ADD OK %s", qn->name);

		for (j = 0; j < qn->num_links; j++) {
			int link_ret __maybe_unused;

			OPD_ICC_NODE_LOG(dev, qn, "NODE LINK %zu/%u %s",
					 j, (unsigned int)qn->num_links, qn->link_nodes[j]->name);
			link_ret = icc_link_nodes(node, &qn->link_nodes[j]->node);
			OPD_ICC_NODE_LOG(dev, qn, "NODE LINK %s %zu RET %d",
					 link_ret ? "ERR" : "OK", j, link_ret);
		}

		data->nodes[i] = node;
		OPD_ICC_NODE_LOG(dev, qn, "NODE READY %zu/%zu %s",
				 i, num_nodes, qn->name);
	}
	OPD_ICC_LOG("ICC NODES DONE");

	if (desc->config) {
		struct resource *res;
		void __iomem *base;

		/* Try parent's regmap first */
		OPD_ICC_LOG("ICC REGMAP LOOKUP");
		qp->regmap = dev_get_regmap(dev->parent, NULL);
		if (!qp->regmap) {
			OPD_ICC_LOG("ICC REGMAP IOREMAP");
			base = devm_platform_get_and_ioremap_resource(pdev, 0, &res);
			if (IS_ERR(base))
				goto skip_qos_config;

			qp->regmap = devm_regmap_init_mmio(dev, base, desc->config);
			if (IS_ERR(qp->regmap)) {
				dev_info(dev, "Skipping QoS, regmap failed; %ld\n",
					 PTR_ERR(qp->regmap));
				goto skip_qos_config;
			}
		}
		OPD_ICC_LOG("ICC REGMAP OK");

		OPD_ICC_LOG("ICC CLOCKS GET");
		qp->num_clks = devm_clk_bulk_get_all(qp->dev, &qp->clks);
		if (qp->num_clks == -EPROBE_DEFER)
			return dev_err_probe(dev, qp->num_clks, "Failed to get QoS clocks\n");

		OPD_ICC_LOG("ICC CLOCKS OK %d", qp->num_clks);
		if (qp->num_clks < 0 || (!qp->num_clks && desc->qos_requires_clocks)) {
			dev_info(dev, "Skipping QoS, failed to get clk: %d\n", qp->num_clks);
			goto skip_qos_config;
		}

		/*
		 * Alor and Kaanapali QoS tables differ in both offsets and
		 * configuration. Bypass register writes for this diagnostic.
		 */
		if (IS_ENABLED(CONFIG_OPD2515_VISUAL_ENTRY) &&
		    of_machine_is_compatible("oppo,opd2515")) {
			OPD_ICC_LOG("ICC QOS SKIP OPD2515 ALL %s", dev_name(dev));
			goto skip_qos_config;
		}

		OPD_ICC_LOG("ICC QOS START");
		ret = qcom_icc_rpmh_configure_qos(qp);
		OPD_ICC_LOG("ICC QOS DONE %d", ret);
		if (ret)
			dev_info(dev, "Failed to program QoS: %d\n", ret);
	}

skip_qos_config:
	OPD_ICC_LOG("ICC REGISTER");
	ret = icc_provider_register(provider);
	if (ret) {
		OPD_ICC_LOG("ICC REGISTER ERR %d", ret);
		goto err_remove_nodes;
	}
	OPD_ICC_LOG("ICC REGISTER OK");

	platform_set_drvdata(pdev, qp);

	/* Populate child NoC devices if any */
	if (of_get_child_count(dev->of_node) > 0) {
		ret = of_platform_populate(dev->of_node, NULL, NULL, dev);
		if (ret)
			goto err_deregister_provider;
	}

	OPD_ICC_LOG("ICC PROBE DONE");
	return 0;

err_deregister_provider:
	icc_provider_deregister(provider);
err_remove_nodes:
	icc_nodes_remove(provider);

	return ret;
}
EXPORT_SYMBOL_GPL(qcom_icc_rpmh_probe);

void qcom_icc_rpmh_remove(struct platform_device *pdev)
{
	struct qcom_icc_provider *qp = platform_get_drvdata(pdev);

	icc_provider_deregister(&qp->provider);
	icc_nodes_remove(&qp->provider);
}
EXPORT_SYMBOL_GPL(qcom_icc_rpmh_remove);

MODULE_DESCRIPTION("Qualcomm RPMh interconnect driver");
MODULE_LICENSE("GPL v2");
