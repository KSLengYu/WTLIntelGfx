// Copyright (c) 2026 KSLengYu
// SPDX-License-Identifier: MIT
/*
 * XeGfx Display 14 (MTL/ARL) external DisplayPort kernel bridge.
 *
 * Wraps the pure-C Display 14 TC/C20/TBT/Pipe B state machine in xg_extdp_core.h
 * using i915 BAR0 MMIO, PCODE mailbox, and drm_mm-managed GGTT allocation so
 * Pipe B scanout never overlaps bootfb, GuC top, or i915 GEM objects.
 */
#include <linux/pci.h>
#include <linux/delay.h>
#include <linux/string.h>

#include "i915_drv.h"
#include "gt/intel_gt.h"
#include "gt/intel_gtt.h"

#include "xg_extdp.h"

#define XGD_PAT2_PTE_FLAGS	(1ULL | (1ULL << 53))	/* present + PAT index 2 (UC scanout) */
#define XGD_GFX_FLSH_CNTL	0x101008u
#define XGD_GUC_TLB_INV		0xCEE8u

struct xg_extdp_mmio_ctx {
	volatile u8 *mmio;
};

static struct xg_extdp_ctx g_ext_ctx;
static struct drm_mm_node g_ext_ggtt_node;
static u32 g_ext_ggtt_pages;
static u32 g_ext_ggtt_base;
static u64 g_ext_scratch_pte;
static struct drm_mm_node g_xeflip_nodes[XG_XEFLIP_SLOT_COUNT];
static u32 g_xeflip_bases[XG_XEFLIP_SLOT_COUNT];
static u64 g_xeflip_orig_pte[XG_XEFLIP_SLOT_COUNT];
static u32 g_xeflip_slot_pages;
static u32 g_xeflip_count;
static struct xg_extdp_td_trace g_ext_td_trace;
static struct xg_extdp_opts g_ext_opts = { 0u, -1, -1, -1, 0, 0, 0, 1, 8, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };

void
xg_i915_extdp_set_opts(const struct xg_extdp_opts *opt)
{
	if (opt)
		g_ext_opts = *opt;
}

static struct drm_i915_private *
xg_ext_find_i915(struct pci_dev **pdevp)
{
	struct pci_dev *pdev = NULL;

	while ((pdev = lkpi_pci_get_device(PCI_VENDOR_ID_INTEL, PCI_ANY_ID, pdev)) != NULL) {
		if (pdev_to_i915(pdev) != NULL) {
			*pdevp = pdev;
			return pdev_to_i915(pdev);
		}
	}
	return NULL;
}

static xg_u32 ext_mmio_rd(void *v, xg_u32 off)
{
	struct xg_extdp_mmio_ctx *mc = (struct xg_extdp_mmio_ctx *)v;
	return *(volatile u32 *)(mc->mmio + off);
}

static void ext_mmio_wr(void *v, xg_u32 off, xg_u32 val)
{
	struct xg_extdp_mmio_ctx *mc = (struct xg_extdp_mmio_ctx *)v;
	*(volatile u32 *)(mc->mmio + off) = val;
}

static int ext_pcode(void *v, xg_u32 mbox, xg_u32 *data0, xg_u32 *data1)
{
	struct xg_extdp_mmio_ctx *mc = (struct xg_extdp_mmio_ctx *)v;
	int i;

	for (i = 0; i < 500; i++) {
		if (!(ext_mmio_rd(mc, XGD_PCODE_MAILBOX) & (1u << 31)))
			break;
		udelay(10);
	}
	if (ext_mmio_rd(mc, XGD_PCODE_MAILBOX) & (1u << 31))
		return -ETIMEDOUT;
	ext_mmio_wr(mc, XGD_PCODE_DATA0, data0 ? *data0 : 0u);
	ext_mmio_wr(mc, XGD_PCODE_DATA1, data1 ? *data1 : 0u);
	ext_mmio_wr(mc, XGD_PCODE_MAILBOX, (1u << 31) | (mbox & 0xFFu));
	for (i = 0; i < 500; i++) {
		if (!(ext_mmio_rd(mc, XGD_PCODE_MAILBOX) & (1u << 31)))
			break;
		udelay(10);
	}
	if (ext_mmio_rd(mc, XGD_PCODE_MAILBOX) & (1u << 31))
		return -ETIMEDOUT;
	if (ext_mmio_rd(mc, XGD_PCODE_MAILBOX) & 0xFFu)
		return -EIO;
	if (data0)
		*data0 = ext_mmio_rd(mc, XGD_PCODE_DATA0);
	if (data1)
		*data1 = ext_mmio_rd(mc, XGD_PCODE_DATA1);
	return 0;
}

static void ext_udelay(void *v, xg_u32 us)
{
	(void)v;
	if (us)
		udelay(us);
}

static void ext_msleep(void *v, xg_u32 ms)
{
	(void)v;
	if (ms)
		msleep(ms);
}

static void ext_log(void *v, const char *msg)
{
	(void)v;
	if (msg)
		printf("xegfx-extdp: %s\n", msg);
}

static void
ext_make_ops(struct xg_extdp_ops *ops, struct xg_extdp_mmio_ctx *mc, volatile u8 *mmio)
{
	mc->mmio = mmio;
	ops->ctx = mc;
	ops->rd = ext_mmio_rd;
	ops->wr = ext_mmio_wr;
	ops->pcode = ext_pcode;
	ops->delay_us = ext_udelay;
	ops->sleep_ms = ext_msleep;
	ops->log = ext_log;
}

int
xg_i915_extdp_probe(const xg_u8 *vbt, xg_u32 vbt_len, struct xg_extdp_probe_report *rep)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	volatile u8 *mmio;
	struct xg_extdp_mmio_ctx mc;
	struct xg_extdp_ops ops;

	if (!rep)
		return -EINVAL;
	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return -ENODEV;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (!mmio) {
		pci_dev_put(pdev);
		return -ENODEV;
	}
	ext_make_ops(&ops, &mc, mmio);
	/* Strictly zero MMIO writes and zero PCODE writes */
	xgd_probe_ro(&ops, vbt, vbt_len, rep);
	pci_dev_put(pdev);
	return 0;
}

int
xg_i915_extdp_map_ggtt(const xg_u64 *phys_pages, xg_u32 npages, xg_u32 *ggtt_out)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	struct i915_ggtt *ggtt;
	volatile u8 *mmio;
	volatile u64 *gtt;
	u64 size;
	u32 first, i;
	int err;

	if (!phys_pages || !npages || !ggtt_out)
		return -EINVAL;
	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return -ENODEV;
	ggtt = to_gt(i915)->ggtt;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (!ggtt || !ggtt->gsm || !mmio) {
		pci_dev_put(pdev);
		return -ENODEV;
	}
	if (drm_mm_node_allocated(&g_ext_ggtt_node)) {
		*ggtt_out = g_ext_ggtt_base;
		pci_dev_put(pdev);
		return 0;
	}
	size = (u64)npages * I915_GTT_PAGE_SIZE;
	mutex_lock(&ggtt->vm.mutex);
	err = i915_gem_gtt_insert(&ggtt->vm, NULL, &g_ext_ggtt_node, size,
				  I915_GTT_PAGE_SIZE, I915_COLOR_UNEVICTABLE,
				  0x08000000ULL, 0xF0000000ULL, PIN_NOEVICT);
	mutex_unlock(&ggtt->vm.mutex);
	if (err) {
		printf("xegfx-extdp: i915_gem_gtt_insert(%u pages) failed: %d\n", npages, err);
		pci_dev_put(pdev);
		return err;
	}
	g_ext_ggtt_base = (u32)g_ext_ggtt_node.start;
	g_ext_ggtt_pages = npages;
	first = g_ext_ggtt_base >> 12;
	gtt = (volatile u64 *)ggtt->gsm;
	g_ext_scratch_pte = gtt[first];
	for (i = 0; i < npages; i++)
		gtt[first + i] = (phys_pages[i] & 0x00003FFFFFFFF000ULL) | XGD_PAT2_PTE_FLAGS;
	(void)gtt[first + npages - 1u];
	*(volatile u32 *)(mmio + XGD_GFX_FLSH_CNTL) = 1u;
	*(volatile u32 *)(mmio + XGD_GUC_TLB_INV) = 1u;
	*ggtt_out = g_ext_ggtt_base;
	printf("xegfx-extdp: mapped %u scanout pages at GGTT 0x%08x\n", npages, g_ext_ggtt_base);
	pci_dev_put(pdev);
	return 0;
}

int
xg_i915_extdp_restore_ggtt(const xg_u64 *phys_pages, xg_u32 npages)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	struct i915_ggtt *ggtt;
	volatile u8 *mmio;
	volatile u64 *gtt;
	u32 first, i;

	if (!phys_pages || !npages)
		return -EINVAL;
	if (!drm_mm_node_allocated(&g_ext_ggtt_node) || npages != g_ext_ggtt_pages)
		return -ENOENT;
	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return -ENODEV;
	ggtt = to_gt(i915)->ggtt;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (!ggtt || !ggtt->gsm || !mmio) {
		pci_dev_put(pdev);
		return -ENODEV;
	}
	first = g_ext_ggtt_base >> 12;
	gtt = (volatile u64 *)ggtt->gsm;
	for (i = 0; i < npages; i++)
		gtt[first + i] = (phys_pages[i] & 0x00003FFFFFFFF000ULL) | XGD_PAT2_PTE_FLAGS;
	(void)gtt[first + npages - 1u];
	*(volatile u32 *)(mmio + XGD_GFX_FLSH_CNTL) = 1u;
	*(volatile u32 *)(mmio + XGD_GUC_TLB_INV) = 1u;
	printf("xegfx-extdp: restored %u scanout PTEs at GGTT 0x%08x\n", npages, g_ext_ggtt_base);
	pci_dev_put(pdev);
	return 0;
}

void
xg_i915_extdp_unmap_ggtt(void)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	struct i915_ggtt *ggtt;
	volatile u8 *mmio;
	u32 i, first;

	if (!drm_mm_node_allocated(&g_ext_ggtt_node))
		return;
	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return;
	ggtt = to_gt(i915)->ggtt;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (ggtt && ggtt->gsm && g_ext_ggtt_pages) {
		volatile u64 *gtt = (volatile u64 *)ggtt->gsm;
		first = g_ext_ggtt_base >> 12;
		for (i = 0; i < g_ext_ggtt_pages; i++)
			gtt[first + i] = g_ext_scratch_pte;
		(void)gtt[first + g_ext_ggtt_pages - 1u];
		if (mmio) {
			*(volatile u32 *)(mmio + XGD_GFX_FLSH_CNTL) = 1u;
			*(volatile u32 *)(mmio + XGD_GUC_TLB_INV) = 1u;
		}
	}
	if (ggtt) {
		mutex_lock(&ggtt->vm.mutex);
		drm_mm_remove_node(&g_ext_ggtt_node);
		mutex_unlock(&ggtt->vm.mutex);
	}
	g_ext_ggtt_pages = 0u;
	g_ext_ggtt_base = 0u;
	pci_dev_put(pdev);
}

int
xg_i915_xeflip_reserve_ggtt(xg_u32 slot_bytes, xg_u32 count, xg_u32 *bases_out)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	struct i915_ggtt *ggtt;
	volatile u8 *mmio;
	volatile u64 *gtt;
	u32 pages, k, j;
	int err = 0;

	if (!bases_out || !slot_bytes || (slot_bytes & 0xfffu) ||
	    count == 0u || count > XG_XEFLIP_SLOT_COUNT)
		return -EINVAL;
	pages = slot_bytes >> 12;
	if (g_xeflip_count == count && g_xeflip_slot_pages == pages) {
		memcpy(bases_out, g_xeflip_bases, count * sizeof(xg_u32));
		return 0;
	}
	if (g_xeflip_count)
		return -EBUSY;
	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return -ENODEV;
	ggtt = to_gt(i915)->ggtt;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (!ggtt || !ggtt->gsm || !mmio) {
		pci_dev_put(pdev);
		return -ENODEV;
	}
	for (k = 0; k < count; k++) {
		mutex_lock(&ggtt->vm.mutex);
		err = i915_gem_gtt_insert(&ggtt->vm, NULL, &g_xeflip_nodes[k],
					  (u64)slot_bytes, 0x100000ULL,
					  I915_COLOR_UNEVICTABLE,
					  0x08000000ULL, 0xF0000000ULL, PIN_NOEVICT);
		mutex_unlock(&ggtt->vm.mutex);
		if (err) {
			u32 r;
			printf("xegfx-xeflip: i915_gem_gtt_insert slot %u (%u MiB) failed: %d\n",
			       k, slot_bytes >> 20, err);
			mutex_lock(&ggtt->vm.mutex);
			for (r = 0; r < k; r++) {
				if (drm_mm_node_allocated(&g_xeflip_nodes[r]))
					drm_mm_remove_node(&g_xeflip_nodes[r]);
			}
			mutex_unlock(&ggtt->vm.mutex);
			pci_dev_put(pdev);
			return err;
		}
	}
	gtt = (volatile u64 *)ggtt->gsm;
	for (k = 0; k < count; k++) {
		u32 first;
		g_xeflip_bases[k] = (u32)g_xeflip_nodes[k].start;
		first = g_xeflip_bases[k] >> 12;
		g_xeflip_orig_pte[k] = gtt[first];
		for (j = 0; j < pages; j++)
			gtt[first + j] = 0ULL;
		(void)gtt[first + pages - 1u];
	}
	*(volatile u32 *)(mmio + XGD_GFX_FLSH_CNTL) = 1u;
	(void)*(volatile u32 *)(mmio + XGD_GFX_FLSH_CNTL);
	*(volatile u32 *)(mmio + XGD_GUC_TLB_INV) = 1u;
	g_xeflip_slot_pages = pages;
	g_xeflip_count = count;
	memcpy(bases_out, g_xeflip_bases, count * sizeof(xg_u32));
	printf("xegfx-xeflip: reserved %u x %u MiB GGTT slots: %08x %08x %08x %08x | %08x %08x %08x %08x\n",
	       count, slot_bytes >> 20,
	       count > 0 ? g_xeflip_bases[0] : 0u, count > 1 ? g_xeflip_bases[1] : 0u,
	       count > 2 ? g_xeflip_bases[2] : 0u, count > 3 ? g_xeflip_bases[3] : 0u,
	       count > 4 ? g_xeflip_bases[4] : 0u, count > 5 ? g_xeflip_bases[5] : 0u,
	       count > 6 ? g_xeflip_bases[6] : 0u, count > 7 ? g_xeflip_bases[7] : 0u);
	pci_dev_put(pdev);
	return 0;
}

void
xg_i915_xeflip_restore_ggtt(void)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	struct i915_ggtt *ggtt;
	volatile u8 *mmio;
	volatile u64 *gtt;
	u32 k, j;

	if (!g_xeflip_count || !g_xeflip_slot_pages)
		return;
	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return;
	ggtt = to_gt(i915)->ggtt;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (ggtt && ggtt->gsm && mmio) {
		gtt = (volatile u64 *)ggtt->gsm;
		for (k = 0; k < g_xeflip_count; k++) {
			u32 first;
			if (!drm_mm_node_allocated(&g_xeflip_nodes[k]))
				continue;
			first = g_xeflip_bases[k] >> 12;
			for (j = 0; j < g_xeflip_slot_pages; j++)
				gtt[first + j] = 0ULL;
			(void)gtt[first + g_xeflip_slot_pages - 1u];
		}
		*(volatile u32 *)(mmio + XGD_GFX_FLSH_CNTL) = 1u;
		(void)*(volatile u32 *)(mmio + XGD_GFX_FLSH_CNTL);
		*(volatile u32 *)(mmio + XGD_GUC_TLB_INV) = 1u;
		printf("xegfx-xeflip: restored %u cleared GGTT slots after S3 resume\n", g_xeflip_count);
	}
	pci_dev_put(pdev);
}

void
xg_i915_xeflip_free_ggtt(void)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	struct i915_ggtt *ggtt;
	volatile u8 *mmio;
	u32 k, j;

	if (!g_xeflip_count)
		return;
	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return;
	ggtt = to_gt(i915)->ggtt;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (ggtt && ggtt->gsm && g_xeflip_slot_pages) {
		volatile u64 *gtt = (volatile u64 *)ggtt->gsm;
		for (k = 0; k < g_xeflip_count; k++) {
			u32 first;
			if (!drm_mm_node_allocated(&g_xeflip_nodes[k]))
				continue;
			first = g_xeflip_bases[k] >> 12;
			for (j = 0; j < g_xeflip_slot_pages; j++)
				gtt[first + j] = g_xeflip_orig_pte[k];
			(void)gtt[first + g_xeflip_slot_pages - 1u];
		}
		if (mmio) {
			*(volatile u32 *)(mmio + XGD_GFX_FLSH_CNTL) = 1u;
			(void)*(volatile u32 *)(mmio + XGD_GFX_FLSH_CNTL);
			*(volatile u32 *)(mmio + XGD_GUC_TLB_INV) = 1u;
		}
	}
	if (ggtt) {
		mutex_lock(&ggtt->vm.mutex);
		for (k = 0; k < g_xeflip_count; k++) {
			if (drm_mm_node_allocated(&g_xeflip_nodes[k]))
				drm_mm_remove_node(&g_xeflip_nodes[k]);
		}
		mutex_unlock(&ggtt->vm.mutex);
	}
	memset(g_xeflip_bases, 0, sizeof(g_xeflip_bases));
	memset(g_xeflip_orig_pte, 0, sizeof(g_xeflip_orig_pte));
	g_xeflip_slot_pages = 0u;
	g_xeflip_count = 0u;
	pci_dev_put(pdev);
}

int
xg_i915_extdp_enable(int tc_override, xg_u32 surf_ggtt, xg_u32 capacity, int opt_mode_idx)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	volatile u8 *mmio;
	struct xg_extdp_mmio_ctx mc;
	struct xg_extdp_ops ops;
	int rc;

	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return -ENODEV;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (!mmio) {
		pci_dev_put(pdev);
		return -ENODEV;
	}
	ext_make_ops(&ops, &mc, mmio);
	rc = xgd_enable_ex(&ops, &g_ext_ctx, tc_override, surf_ggtt, capacity, opt_mode_idx,
			   &g_ext_opts);
	printf("xegfx-extdp: enable(tc=%d mode=%d rev_ovr=%d lttpr_ovr=%d eqp_ovr=%d ssc=%d vb=%d clat=%d sync=%d bpc=%d rate=%d pa=%d) -> %d (port=TC%u type=%u %ux%u@%u.%03uHz rate=%u lanes=%u rev=%u lttpr=%u(nt=%u) eq=%u ext=%u bpc=%u sync=%u clat=%u pa=%u ltr=%02x/%02x/%02x/%02x frm=%u->%u)\n",
	       tc_override, opt_mode_idx, g_ext_opts.rev_override, g_ext_opts.lttpr_override,
	       g_ext_opts.eqp_override, g_ext_opts.ssc_enable, g_ext_opts.vblank_vactive,
	       g_ext_opts.ctx_lat, g_ext_opts.msa_sync, g_ext_opts.bpc,
	       g_ext_opts.rate_khz, g_ext_opts.pa_parity, rc,
	       (unsigned)(g_ext_ctx.tc + 1u), (unsigned)g_ext_ctx.tc_mode,
	       (unsigned)g_ext_ctx.active_mode.hactive,
	       (unsigned)g_ext_ctx.active_mode.vactive,
	       (unsigned)(g_ext_ctx.active_mode.refresh_mhz / 1000u),
	       (unsigned)(g_ext_ctx.active_mode.refresh_mhz % 1000u),
	       (unsigned)g_ext_ctx.link_rate_khz, (unsigned)g_ext_ctx.lanes,
	       (unsigned)g_ext_ctx.lane_reversal,
	       (unsigned)g_ext_ctx.lttpr_count, (unsigned)g_ext_ctx.lttpr_nt,
	       (unsigned)g_ext_ctx.eq_pat_used, (unsigned)g_ext_ctx.dpcd_ext_present,
	       (unsigned)g_ext_ctx.bpc_used, (unsigned)g_ext_ctx.msa_sync_used,
	       (unsigned)g_ext_ctx.ctx_lat_used, (unsigned)g_ext_ctx.pa_parity_used,
	       (unsigned)g_ext_ctx.lttpr_train_byte[0], (unsigned)g_ext_ctx.lttpr_train_byte[1],
	       (unsigned)g_ext_ctx.lttpr_train_byte[2], (unsigned)g_ext_ctx.lttpr_train_byte[3],
	       (unsigned)g_ext_ctx.frm_start, (unsigned)g_ext_ctx.frm_after);
	pci_dev_put(pdev);
	return rc;
}

void
xg_i915_extdp_disable(void)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	volatile u8 *mmio;
	struct xg_extdp_mmio_ctx mc;
	struct xg_extdp_ops ops;

	if (!g_ext_ctx.active && !g_ext_ctx.done)
		return;
	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (mmio) {
		char pchar = (g_ext_ctx.pipe_idx == 2u) ? 'C' : 'B';
		ext_make_ops(&ops, &mc, mmio);
		xgd_teardown_traced(&ops, &g_ext_ctx, &g_ext_td_trace);
		printf("xegfx-extdp: Pipe %c disabled\n", pchar);
	}
	pci_dev_put(pdev);
}

int
xg_i915_extdp_set_mode(int mode_idx)
{
	int tc = (int)g_ext_ctx.tc;
	u32 surf = g_ext_ctx.surf_ggtt;
	u32 cap = g_ext_ctx.buf_capacity;

	if (!surf || !cap)
		return -EINVAL;
	if (g_ext_ctx.active || g_ext_ctx.done)
		xg_i915_extdp_disable();
	return xg_i915_extdp_enable(tc, surf, cap, mode_idx);
}

int
xg_i915_extdp_poll_hpd(void)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	volatile u8 *mmio;
	struct xg_extdp_mmio_ctx mc;
	struct xg_extdp_ops ops;
	struct xg_extdp_probe_report rep;
	int mask = 0;
	u32 tc;

	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return 0;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (mmio) {
		ext_make_ops(&ops, &mc, mmio);
		xgd_probe_ro(&ops, NULL, 0, &rep);
		for (tc = 0; tc < XGD_MAX_TC_PORTS; tc++)
			if (rep.tc[tc].mode != XGD_MODE_NONE)
				mask |= (1 << tc);
	}
	pci_dev_put(pdev);
	return mask;
}

int
xg_i915_extdp_read_diag(struct xg_extdp_diag *out, int read_dpcd)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	volatile u8 *mmio;
	struct xg_extdp_mmio_ctx mc;
	struct xg_extdp_ops ops;

	if (!out)
		return -EINVAL;
	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return -ENODEV;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (!mmio) {
		pci_dev_put(pdev);
		return -ENODEV;
	}
	ext_make_ops(&ops, &mc, mmio);
	xgd_read_diag_pipe(&ops, g_ext_ctx.tc, g_ext_ctx.tc_mode == XGD_MODE_TBT_ALT,
			   read_dpcd && g_ext_ctx.active,
			   g_ext_ctx.pipe_idx ? g_ext_ctx.pipe_idx : (g_ext_opts.use_pipe_c ? 2u : 1u), out);
	pci_dev_put(pdev);
	return 0;
}

int
xg_i915_extdp_sink_crc(int enable, xg_u16 rgb[3], xg_u8 *misc)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	volatile u8 *mmio;
	struct xg_extdp_mmio_ctx mc;
	struct xg_extdp_ops ops;
	int tbt, rc = 0;

	if (!g_ext_ctx.active)
		return -ENODEV;
	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return -ENODEV;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (!mmio) {
		pci_dev_put(pdev);
		return -ENODEV;
	}
	ext_make_ops(&ops, &mc, mmio);
	tbt = (g_ext_ctx.tc_mode == XGD_MODE_TBT_ALT);
	if (enable >= 0 && xgd_sink_crc_ctrl(&ops, g_ext_ctx.tc, tbt, enable) != 0)
		rc = -EIO;
	if (rc == 0 && rgb && misc &&
	    xgd_sink_crc_read(&ops, g_ext_ctx.tc, tbt, rgb, misc) != 0)
		rc = -EIO;
	pci_dev_put(pdev);
	return rc;
}

int
xg_i915_extdp_pipe_crc_ex(xg_u32 *crc_out, xg_u32 *ctl_rb_out)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	volatile u8 *mmio;
	struct xg_extdp_mmio_ctx mc;
	struct xg_extdp_ops ops;
	int rc;

	if (!crc_out)
		return -EINVAL;
	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return -ENODEV;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (!mmio) {
		pci_dev_put(pdev);
		return -ENODEV;
	}
	ext_make_ops(&ops, &mc, mmio);
	rc = xgd_read_pipe_crc_pipe(&ops, g_ext_ctx.pipe_idx ? g_ext_ctx.pipe_idx : (g_ext_opts.use_pipe_c ? 2u : 1u),
				    crc_out, ctl_rb_out);
	pci_dev_put(pdev);
	return rc == 0 ? 0 : -EIO;
}

int
xg_i915_extdp_pipe_crc(xg_u32 *crc_out)
{
	return xg_i915_extdp_pipe_crc_ex(crc_out, NULL);
}

int
xg_i915_extdp_i2c(struct xg_extdp_i2c_req *req)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	volatile u8 *mmio;
	struct xg_extdp_mmio_ctx mc;
	struct xg_extdp_ops ops;
	xg_u32 sd = 0u, rd = 0u;
	int rc;

	if (!req)
		return -EINVAL;
	if (!g_ext_ctx.active)
		return -ENODEV;
	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return -ENODEV;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (!mmio) {
		pci_dev_put(pdev);
		return -ENODEV;
	}
	ext_make_ops(&ops, &mc, mmio);
	rc = xgd_i2c_aux_xfer(&ops, g_ext_ctx.tc,
			      g_ext_ctx.tc_mode == XGD_MODE_TBT_ALT,
			      req->send_tx_type, req->send_addr,
			      req->send_sub, req->has_sub != 0u,
			      req->send_buf, req->send_len,
			      req->reply_tx_type, req->reply_addr,
			      req->reply_buf, req->reply_len,
			      req->min_delay_us, &sd, &rd);
	req->send_len = sd;
	req->reply_len = rd;
	pci_dev_put(pdev);
	return rc == 0 ? 0 : (rc == -2 ? -ENXIO : -EIO);
}

int
xg_i915_extdp_ddc_vcp_get(xg_u8 vcp, xg_u16 *cur_out, xg_u16 *max_out)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	volatile u8 *mmio;
	struct xg_extdp_mmio_ctx mc;
	struct xg_extdp_ops ops;
	int rc;

	if (!g_ext_ctx.active)
		return -ENODEV;
	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return -ENODEV;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (!mmio) {
		pci_dev_put(pdev);
		return -ENODEV;
	}
	ext_make_ops(&ops, &mc, mmio);
	rc = xgd_ddc_get_vcp(&ops, g_ext_ctx.tc,
			     g_ext_ctx.tc_mode == XGD_MODE_TBT_ALT,
			     vcp, cur_out, max_out);
	pci_dev_put(pdev);
	return rc == 0 ? 0 : (rc == -2 ? -ENXIO : -EIO);
}

int
xg_i915_extdp_audio_wake(int enable)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	volatile u8 *mmio;
	struct xg_extdp_mmio_ctx mc;
	struct xg_extdp_ops ops;
	xg_u32 pbuf, chk;

	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return -ENODEV;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (!mmio) {
		pci_dev_put(pdev);
		return -ENODEV;
	}
	ext_make_ops(&ops, &mc, mmio);
	xgd_audio_wake_override(&ops, enable);
	pbuf = xgd_rd(&ops, XGD_AUD_PIN_BUF_CTL);
	chk = xgd_rd(&ops, XGD_HSW_AUD_CHICKENBIT);
	printf("xegfx-extdp: audio_wake(%d) pbuf=%08x chk=%08x\n", enable, pbuf, chk);
	pci_dev_put(pdev);
	return 0;
}

void
xg_i915_extdp_get_ptes(xg_u64 *pa_pte0, xg_u64 *pb_pte0)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev = NULL;
	struct i915_ggtt *ggtt;
	volatile u8 *mmio;

	if (pa_pte0) *pa_pte0 = 0ULL;
	if (pb_pte0) *pb_pte0 = 0ULL;
	i915 = xg_ext_find_i915(&pdev);
	if (!i915)
		return;
	ggtt = to_gt(i915)->ggtt;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (ggtt && ggtt->gsm && mmio) {
		volatile u64 *gtt = (volatile u64 *)ggtt->gsm;
		u32 surf_a = *(volatile u32 *)(mmio + XGD_PLANE_SURF_1_A) & ~0xFFFu;
		if (pa_pte0 && (surf_a >> 12) < 0x100000u)
			*pa_pte0 = gtt[surf_a >> 12];
		if (pb_pte0 && g_ext_ggtt_base && (g_ext_ggtt_base >> 12) < 0x100000u)
			*pb_pte0 = gtt[g_ext_ggtt_base >> 12];
	}
	pci_dev_put(pdev);
}

void
xg_i915_extdp_get_td_trace(struct xg_extdp_td_trace *out)
{
	if (out)
		*out = g_ext_td_trace;
}

void
xg_i915_extdp_get_ctx(struct xg_extdp_ctx *out)
{
	if (out)
		*out = g_ext_ctx;
}

void
xg_i915_extdp_suspend(void)
{
	/* Cleanly tear down Pipe B before S3 suspend so Pipe A S3 resume stays isolated */
	xg_i915_extdp_disable();
}
