// SPDX-License-Identifier: GPL-2.0-only

#include <linux/ktime.h>
#include <linux/sched/clock.h>

#include "nvmev.h"
#include "conv_ftl.h"
#include "ssd_config.h"

/*
 * ISP metadata-return layout. Rebuild nvmev.ko after selecting the other
 * mode below.
 *
 * Packed: metadata records share codewords (18-bit layout: 23 B/vector for
 * SIFT/SpaceV and 45 B/vector for Deep).
 * Unpacked: one full vector codeword per metadata vector.  The calibrated
 * average vectors/probed-cluster are SIFT=60, Deep=40, SpaceV=40.
 */
enum isp_metadata_layout {
	ISP_METADATA_PACKED,
	ISP_METADATA_UNPACKED,
};

static const enum isp_metadata_layout isp_metadata_layout =
	ISP_METADATA_UNPACKED;
/* static const enum isp_metadata_layout isp_metadata_layout =
	ISP_METADATA_UNPACKED; */

/*
 * IFP metadata-return models. Guarded is the original calibrated model.
 * ThreeState adds a uniform 30% UNKNOWN-fallback overhead. NativeTLC uses
 * the selectivity-specific codeword multipliers measured for native TLC.
 */
enum ifp_metadata_tlc_mode {
	IFP_METADATA_TLC_GUARDED,
	IFP_METADATA_TLC_GUARDED_PLUS_ONE_CW,
	IFP_METADATA_TLC_THREE_STATE,
	IFP_METADATA_TLC_NATIVE,
	IFP_METADATA_TLC_NATIVE_PLUS_ONE_CW,
	IFP_METADATA_TLC_SYNDROME_FALLBACK,
};

/* Select one metadata-return mode per kernel-module build. */
static const enum ifp_metadata_tlc_mode ifp_metadata_tlc_mode =
	IFP_METADATA_TLC_SYNDROME_FALLBACK;

enum ifp_syndrome_rber {
	IFP_SYNDROME_RBER_001,
	IFP_SYNDROME_RBER_002,
	IFP_SYNDROME_RBER_003,
};

/* Experiment configuration: metadata syndrome fallback at RBER = 0.002. */
static const enum ifp_syndrome_rber ifp_syndrome_rber =
	IFP_SYNDROME_RBER_002;

static inline bool last_pg_in_wordline(struct conv_ftl *conv_ftl, struct ppa *ppa)
{
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	return (ppa->g.pg % spp->pgs_per_oneshotpg) == (spp->pgs_per_oneshotpg - 1);
}

static bool should_gc(struct conv_ftl *conv_ftl)
{
	return (conv_ftl->lm.free_line_cnt <= conv_ftl->cp.gc_thres_lines);
}

static inline bool should_gc_high(struct conv_ftl *conv_ftl)
{
	return conv_ftl->lm.free_line_cnt <= conv_ftl->cp.gc_thres_lines_high;
}

static inline struct ppa get_maptbl_ent(struct conv_ftl *conv_ftl, uint64_t lpn)
{
	return conv_ftl->maptbl[lpn];
}

static inline void set_maptbl_ent(struct conv_ftl *conv_ftl, uint64_t lpn, struct ppa *ppa)
{
	NVMEV_ASSERT(lpn < conv_ftl->ssd->sp.tt_pgs);
	conv_ftl->maptbl[lpn] = *ppa;
}

static uint64_t ppa2pgidx(struct conv_ftl *conv_ftl, struct ppa *ppa)
{
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	uint64_t pgidx;

	NVMEV_DEBUG_VERBOSE("%s: ch:%d, lun:%d, pl:%d, blk:%d, pg:%d\n", __func__,
			ppa->g.ch, ppa->g.lun, ppa->g.pl, ppa->g.blk, ppa->g.pg);

	pgidx = ppa->g.ch * spp->pgs_per_ch + ppa->g.lun * spp->pgs_per_lun +
		ppa->g.pl * spp->pgs_per_pl + ppa->g.blk * spp->pgs_per_blk + ppa->g.pg;

	NVMEV_ASSERT(pgidx < spp->tt_pgs);

	return pgidx;
}

static inline uint64_t get_rmap_ent(struct conv_ftl *conv_ftl, struct ppa *ppa)
{
	uint64_t pgidx = ppa2pgidx(conv_ftl, ppa);

	return conv_ftl->rmap[pgidx];
}

/* set rmap[page_no(ppa)] -> lpn */
static inline void set_rmap_ent(struct conv_ftl *conv_ftl, uint64_t lpn, struct ppa *ppa)
{
	uint64_t pgidx = ppa2pgidx(conv_ftl, ppa);

	conv_ftl->rmap[pgidx] = lpn;
}

static inline int victim_line_cmp_pri(pqueue_pri_t next, pqueue_pri_t curr)
{
	return (next > curr);
}

static inline pqueue_pri_t victim_line_get_pri(void *a)
{
	return ((struct line *)a)->vpc;
}

static inline void victim_line_set_pri(void *a, pqueue_pri_t pri)
{
	((struct line *)a)->vpc = pri;
}

static inline size_t victim_line_get_pos(void *a)
{
	return ((struct line *)a)->pos;
}

static inline void victim_line_set_pos(void *a, size_t pos)
{
	((struct line *)a)->pos = pos;
}

static inline void consume_write_credit(struct conv_ftl *conv_ftl)
{
	conv_ftl->wfc.write_credits--;
}

static void foreground_gc(struct conv_ftl *conv_ftl);

static inline void check_and_refill_write_credit(struct conv_ftl *conv_ftl)
{
	struct write_flow_control *wfc = &(conv_ftl->wfc);
	if (wfc->write_credits <= 0) {
		foreground_gc(conv_ftl);

		wfc->write_credits += wfc->credits_to_refill;
	}
}

static void init_lines(struct conv_ftl *conv_ftl)
{
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	struct line_mgmt *lm = &conv_ftl->lm;
	struct line *line;
	int i;

	lm->tt_lines = spp->blks_per_pl;
	NVMEV_ASSERT(lm->tt_lines == spp->tt_lines);
	lm->lines = vmalloc(sizeof(struct line) * lm->tt_lines);

	INIT_LIST_HEAD(&lm->free_line_list);
	INIT_LIST_HEAD(&lm->full_line_list);

	lm->victim_line_pq = pqueue_init(spp->tt_lines, victim_line_cmp_pri, victim_line_get_pri,
					 victim_line_set_pri, victim_line_get_pos,
					 victim_line_set_pos);

	lm->free_line_cnt = 0;
	for (i = 0; i < lm->tt_lines; i++) {
		lm->lines[i] = (struct line){
			.id = i,
			.ipc = 0,
			.vpc = 0,
			.pos = 0,
			.entry = LIST_HEAD_INIT(lm->lines[i].entry),
		};

		/* initialize all the lines as free lines */
		list_add_tail(&lm->lines[i].entry, &lm->free_line_list);
		lm->free_line_cnt++;
	}

	NVMEV_ASSERT(lm->free_line_cnt == lm->tt_lines);
	lm->victim_line_cnt = 0;
	lm->full_line_cnt = 0;
}

static void remove_lines(struct conv_ftl *conv_ftl)
{
	pqueue_free(conv_ftl->lm.victim_line_pq);
	vfree(conv_ftl->lm.lines);
}

static void init_write_flow_control(struct conv_ftl *conv_ftl)
{
	struct write_flow_control *wfc = &(conv_ftl->wfc);
	struct ssdparams *spp = &conv_ftl->ssd->sp;

	wfc->write_credits = spp->pgs_per_line;
	wfc->credits_to_refill = spp->pgs_per_line;
}

static inline void check_addr(int a, int max)
{
	NVMEV_ASSERT(a >= 0 && a < max);
}

static struct line *get_next_free_line(struct conv_ftl *conv_ftl)
{
	struct line_mgmt *lm = &conv_ftl->lm;
	struct line *curline = list_first_entry_or_null(&lm->free_line_list, struct line, entry);

	if (!curline) {
		NVMEV_ERROR("No free line left in VIRT !!!!\n");
		return NULL;
	}

	list_del_init(&curline->entry);
	lm->free_line_cnt--;
	NVMEV_DEBUG("%s: free_line_cnt %d\n", __func__, lm->free_line_cnt);
	return curline;
}

static struct write_pointer *__get_wp(struct conv_ftl *ftl, uint32_t io_type)
{
	if (io_type == USER_IO) {
		return &ftl->wp;
	} else if (io_type == GC_IO) {
		return &ftl->gc_wp;
	}

	NVMEV_ASSERT(0);
	return NULL;
}

static void prepare_write_pointer(struct conv_ftl *conv_ftl, uint32_t io_type)
{
	struct write_pointer *wp = __get_wp(conv_ftl, io_type);
	struct line *curline = get_next_free_line(conv_ftl);

	NVMEV_ASSERT(wp);
	NVMEV_ASSERT(curline);

	/* wp->curline is always our next-to-write super-block */
	*wp = (struct write_pointer){
		.curline = curline,
		.ch = 0,
		.lun = 0,
		.pg = 0,
		.blk = curline->id,
		.pl = 0,
	};
}

static void advance_write_pointer(struct conv_ftl *conv_ftl, uint32_t io_type)
{
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	struct line_mgmt *lm = &conv_ftl->lm;
	struct write_pointer *wpp = __get_wp(conv_ftl, io_type);

	NVMEV_DEBUG_VERBOSE("current wpp: ch:%d, lun:%d, pl:%d, blk:%d, pg:%d\n",
			wpp->ch, wpp->lun, wpp->pl, wpp->blk, wpp->pg);

	check_addr(wpp->pg, spp->pgs_per_blk);
	wpp->pg++;
	if ((wpp->pg % spp->pgs_per_oneshotpg) != 0)
		goto out;

	wpp->pg -= spp->pgs_per_oneshotpg;
	check_addr(wpp->ch, spp->nchs);
	wpp->ch++;
	if (wpp->ch != spp->nchs)
		goto out;

	wpp->ch = 0;
	check_addr(wpp->lun, spp->luns_per_ch);
	wpp->lun++;
	/* in this case, we should go to next lun */
	if (wpp->lun != spp->luns_per_ch)
		goto out;

	wpp->lun = 0;
	/* go to next wordline in the block */
	wpp->pg += spp->pgs_per_oneshotpg;
	if (wpp->pg != spp->pgs_per_blk)
		goto out;

	wpp->pg = 0;
	/* move current line to {victim,full} line list */
	if (wpp->curline->vpc == spp->pgs_per_line) {
		/* all pgs are still valid, move to full line list */
		NVMEV_ASSERT(wpp->curline->ipc == 0);
		list_add_tail(&wpp->curline->entry, &lm->full_line_list);
		lm->full_line_cnt++;
		NVMEV_DEBUG_VERBOSE("wpp: move line to full_line_list\n");
	} else {
		NVMEV_DEBUG_VERBOSE("wpp: line is moved to victim list\n");
		NVMEV_ASSERT(wpp->curline->vpc >= 0 && wpp->curline->vpc < spp->pgs_per_line);
		/* there must be some invalid pages in this line */
		NVMEV_ASSERT(wpp->curline->ipc > 0);
		pqueue_insert(lm->victim_line_pq, wpp->curline);
		lm->victim_line_cnt++;
	}
	/* current line is used up, pick another empty line */
	check_addr(wpp->blk, spp->blks_per_pl);
	wpp->curline = get_next_free_line(conv_ftl);
	NVMEV_DEBUG_VERBOSE("wpp: got new clean line %d\n", wpp->curline->id);

	wpp->blk = wpp->curline->id;
	check_addr(wpp->blk, spp->blks_per_pl);

	/* make sure we are starting from page 0 in the super block */
	NVMEV_ASSERT(wpp->pg == 0);
	NVMEV_ASSERT(wpp->lun == 0);
	NVMEV_ASSERT(wpp->ch == 0);
	/* TODO: assume # of pl_per_lun is 1, fix later */
	NVMEV_ASSERT(wpp->pl == 0);
out:
	NVMEV_DEBUG_VERBOSE("advanced wpp: ch:%d, lun:%d, pl:%d, blk:%d, pg:%d (curline %d)\n",
			wpp->ch, wpp->lun, wpp->pl, wpp->blk, wpp->pg, wpp->curline->id);
}

static struct ppa get_new_page(struct conv_ftl *conv_ftl, uint32_t io_type)
{
	struct ppa ppa;
	struct write_pointer *wp = __get_wp(conv_ftl, io_type);

	ppa.ppa = 0;
	ppa.g.ch = wp->ch;
	ppa.g.lun = wp->lun;
	ppa.g.pg = wp->pg;
	ppa.g.blk = wp->blk;
	ppa.g.pl = wp->pl;

	NVMEV_ASSERT(ppa.g.pl == 0);

	return ppa;
}

static void init_maptbl(struct conv_ftl *conv_ftl)
{
	int i;
	struct ssdparams *spp = &conv_ftl->ssd->sp;

	conv_ftl->maptbl = vmalloc(sizeof(struct ppa) * spp->tt_pgs);
	for (i = 0; i < spp->tt_pgs; i++) {
		conv_ftl->maptbl[i].ppa = UNMAPPED_PPA;
	}
}

static void remove_maptbl(struct conv_ftl *conv_ftl)
{
	vfree(conv_ftl->maptbl);
}

static void init_rmap(struct conv_ftl *conv_ftl)
{
	int i;
	struct ssdparams *spp = &conv_ftl->ssd->sp;

	conv_ftl->rmap = vmalloc(sizeof(uint64_t) * spp->tt_pgs);
	for (i = 0; i < spp->tt_pgs; i++) {
		conv_ftl->rmap[i] = INVALID_LPN;
	}
}

static void remove_rmap(struct conv_ftl *conv_ftl)
{
	vfree(conv_ftl->rmap);
}

static void conv_init_ftl(struct conv_ftl *conv_ftl, struct convparams *cpp, struct ssd *ssd)
{
	/*copy convparams*/
	conv_ftl->cp = *cpp;

	conv_ftl->ssd = ssd;

	/* initialize maptbl */
	init_maptbl(conv_ftl); // mapping table

	/* initialize rmap */
	init_rmap(conv_ftl); // reverse mapping table (?)

	/* initialize all the lines */
	init_lines(conv_ftl);

	/* initialize write pointer, this is how we allocate new pages for writes */
	prepare_write_pointer(conv_ftl, USER_IO);
	prepare_write_pointer(conv_ftl, GC_IO);

	init_write_flow_control(conv_ftl);

	NVMEV_INFO("Init FTL instance with %d channels (%ld pages)\n", conv_ftl->ssd->sp.nchs,
		   conv_ftl->ssd->sp.tt_pgs);

	return;
}

static void conv_remove_ftl(struct conv_ftl *conv_ftl)
{
	remove_lines(conv_ftl);
	remove_rmap(conv_ftl);
	remove_maptbl(conv_ftl);
}

static void conv_init_params(struct convparams *cpp)
{
	cpp->op_area_pcent = OP_AREA_PERCENT;
	cpp->gc_thres_lines = 2; /* Need only two lines.(host write, gc)*/
	cpp->gc_thres_lines_high = 2; /* Need only two lines.(host write, gc)*/
	cpp->enable_gc_delay = 1;
	cpp->pba_pcent = (int)((1 + cpp->op_area_pcent) * 100);
}

void conv_init_namespace(struct nvmev_ns *ns, uint32_t id, uint64_t size, void *mapped_addr,
			 uint32_t cpu_nr_dispatcher)
{
	struct ssdparams spp;
	struct convparams cpp;
	struct conv_ftl *conv_ftls;
	struct ssd *ssd;
	uint32_t i;
	const uint32_t nr_parts = SSD_PARTITIONS;

	ssd_init_params(&spp, size, nr_parts);
	conv_init_params(&cpp);

	conv_ftls = kmalloc(sizeof(struct conv_ftl) * nr_parts, GFP_KERNEL);

	for (i = 0; i < nr_parts; i++) {
		ssd = kmalloc(sizeof(struct ssd), GFP_KERNEL);
		ssd_init(ssd, &spp, cpu_nr_dispatcher);
		conv_init_ftl(&conv_ftls[i], &cpp, ssd);
	}

	/* PCIe, Write buffer are shared by all instances*/
	for (i = 1; i < nr_parts; i++) {
		kfree(conv_ftls[i].ssd->pcie->perf_model);
		kfree(conv_ftls[i].ssd->pcie);
		kfree(conv_ftls[i].ssd->write_buffer);

		conv_ftls[i].ssd->pcie = conv_ftls[0].ssd->pcie;
		conv_ftls[i].ssd->write_buffer = conv_ftls[0].ssd->write_buffer;
	}

	ns->id = id;
	ns->csi = NVME_CSI_NVM;
	ns->nr_parts = nr_parts;
	ns->ftls = (void *)conv_ftls;
	ns->size = (uint64_t)((size * 100) / cpp.pba_pcent);
	ns->mapped = mapped_addr;
	/*register io command handler*/
	ns->proc_io_cmd = conv_proc_nvme_io_cmd;

	NVMEV_INFO("FTL physical space: %lld, logical space: %lld (physical/logical * 100 = %d)\n",
		   size, ns->size, cpp.pba_pcent);

	return;
}

void conv_remove_namespace(struct nvmev_ns *ns)
{
	struct conv_ftl *conv_ftls = (struct conv_ftl *)ns->ftls;
	const uint32_t nr_parts = SSD_PARTITIONS;
	uint32_t i;

	/* PCIe, Write buffer are shared by all instances*/
	for (i = 1; i < nr_parts; i++) {
		/*
		 * These were freed from conv_init_namespace() already.
		 * Mark these NULL so that ssd_remove() skips it.
		 */
		conv_ftls[i].ssd->pcie = NULL;
		conv_ftls[i].ssd->write_buffer = NULL;
	}

	for (i = 0; i < nr_parts; i++) {
		conv_remove_ftl(&conv_ftls[i]);
		ssd_remove(conv_ftls[i].ssd);
		kfree(conv_ftls[i].ssd);
	}

	kfree(conv_ftls);
	ns->ftls = NULL;
}

static inline bool valid_ppa(struct conv_ftl *conv_ftl, struct ppa *ppa)
{
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	int ch = ppa->g.ch;
	int lun = ppa->g.lun;
	int pl = ppa->g.pl;
	int blk = ppa->g.blk;
	int pg = ppa->g.pg;
	//int sec = ppa->g.sec;

	if (ch < 0 || ch >= spp->nchs)
		return false;
	if (lun < 0 || lun >= spp->luns_per_ch)
		return false;
	if (pl < 0 || pl >= spp->pls_per_lun)
		return false;
	if (blk < 0 || blk >= spp->blks_per_pl)
		return false;
	if (pg < 0 || pg >= spp->pgs_per_blk)
		return false;

	return true;
}

static inline bool valid_lpn(struct conv_ftl *conv_ftl, uint64_t lpn)
{
	return (lpn < conv_ftl->ssd->sp.tt_pgs);
}

static inline bool mapped_ppa(struct ppa *ppa)
{
	return !(ppa->ppa == UNMAPPED_PPA);
}

static inline struct line *get_line(struct conv_ftl *conv_ftl, struct ppa *ppa)
{
	return &(conv_ftl->lm.lines[ppa->g.blk]);
}

/* update SSD status about one page from PG_VALID -> PG_VALID */
static void mark_page_invalid(struct conv_ftl *conv_ftl, struct ppa *ppa)
{
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	struct line_mgmt *lm = &conv_ftl->lm;
	struct nand_block *blk = NULL;
	struct nand_page *pg = NULL;
	bool was_full_line = false;
	struct line *line;

	/* update corresponding page status */
	pg = get_pg(conv_ftl->ssd, ppa);
	NVMEV_ASSERT(pg->status == PG_VALID);
	pg->status = PG_INVALID;

	/* update corresponding block status */
	blk = get_blk(conv_ftl->ssd, ppa);
	NVMEV_ASSERT(blk->ipc >= 0 && blk->ipc < spp->pgs_per_blk);
	blk->ipc++;
	NVMEV_ASSERT(blk->vpc > 0 && blk->vpc <= spp->pgs_per_blk);
	blk->vpc--;

	/* update corresponding line status */
	line = get_line(conv_ftl, ppa);
	NVMEV_ASSERT(line->ipc >= 0 && line->ipc < spp->pgs_per_line);
	if (line->vpc == spp->pgs_per_line) {
		NVMEV_ASSERT(line->ipc == 0);
		was_full_line = true;
	}
	line->ipc++;
	NVMEV_ASSERT(line->vpc > 0 && line->vpc <= spp->pgs_per_line);
	/* Adjust the position of the victime line in the pq under over-writes */
	if (line->pos) {
		/* Note that line->vpc will be updated by this call */
		pqueue_change_priority(lm->victim_line_pq, line->vpc - 1, line);
	} else {
		line->vpc--;
	}

	if (was_full_line) {
		/* move line: "full" -> "victim" */
		list_del_init(&line->entry);
		lm->full_line_cnt--;
		pqueue_insert(lm->victim_line_pq, line);
		lm->victim_line_cnt++;
	}
}

static void mark_page_valid(struct conv_ftl *conv_ftl, struct ppa *ppa)
{
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	struct nand_block *blk = NULL;
	struct nand_page *pg = NULL;
	struct line *line;

	/* update page status */
	pg = get_pg(conv_ftl->ssd, ppa);
	NVMEV_ASSERT(pg->status == PG_FREE);
	pg->status = PG_VALID;

	/* update corresponding block status */
	blk = get_blk(conv_ftl->ssd, ppa);
	NVMEV_ASSERT(blk->vpc >= 0 && blk->vpc < spp->pgs_per_blk);
	blk->vpc++;

	/* update corresponding line status */
	line = get_line(conv_ftl, ppa);
	NVMEV_ASSERT(line->vpc >= 0 && line->vpc < spp->pgs_per_line);
	line->vpc++;
}

static void mark_block_free(struct conv_ftl *conv_ftl, struct ppa *ppa)
{
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	struct nand_block *blk = get_blk(conv_ftl->ssd, ppa);
	struct nand_page *pg = NULL;
	int i;

	for (i = 0; i < spp->pgs_per_blk; i++) {
		/* reset page status */
		pg = &blk->pg[i];
		NVMEV_ASSERT(pg->nsecs == spp->secs_per_pg);
		pg->status = PG_FREE;
	}

	/* reset block status */
	NVMEV_ASSERT(blk->npgs == spp->pgs_per_blk);
	blk->ipc = 0;
	blk->vpc = 0;
	blk->erase_cnt++;
}

static void gc_read_page(struct conv_ftl *conv_ftl, struct ppa *ppa)
{
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	struct convparams *cpp = &conv_ftl->cp;
	/* advance conv_ftl status, we don't care about how long it takes */
	if (cpp->enable_gc_delay) {
		struct nand_cmd gcr = {
			.type = GC_IO,
			.cmd = NAND_READ,
			.stime = 0,
			.xfer_size = spp->pgsz,
			.interleave_pci_dma = false,
			.ppa = ppa,
		};
		ssd_advance_nand(conv_ftl->ssd, &gcr);
	}
}

/* move valid page data (already in DRAM) from victim line to a new page */
static uint64_t gc_write_page(struct conv_ftl *conv_ftl, struct ppa *old_ppa)
{
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	struct convparams *cpp = &conv_ftl->cp;
	struct ppa new_ppa;
	uint64_t lpn = get_rmap_ent(conv_ftl, old_ppa);

	NVMEV_ASSERT(valid_lpn(conv_ftl, lpn));
	new_ppa = get_new_page(conv_ftl, GC_IO);
	/* update maptbl */
	set_maptbl_ent(conv_ftl, lpn, &new_ppa);
	/* update rmap */
	set_rmap_ent(conv_ftl, lpn, &new_ppa);

	mark_page_valid(conv_ftl, &new_ppa);

	/* need to advance the write pointer here */
	advance_write_pointer(conv_ftl, GC_IO);

	if (cpp->enable_gc_delay) {
		struct nand_cmd gcw = {
			.type = GC_IO,
			.cmd = NAND_NOP,
			.stime = 0,
			.interleave_pci_dma = false,
			.ppa = &new_ppa,
		};
		if (last_pg_in_wordline(conv_ftl, &new_ppa)) {
			gcw.cmd = NAND_WRITE;
			gcw.xfer_size = spp->pgsz * spp->pgs_per_oneshotpg;
		}

		ssd_advance_nand(conv_ftl->ssd, &gcw);
	}

	/* advance per-ch gc_endtime as well */
#if 0
	new_ch = get_ch(conv_ftl, &new_ppa);
	new_ch->gc_endtime = new_ch->next_ch_avail_time;

	new_lun = get_lun(conv_ftl, &new_ppa);
	new_lun->gc_endtime = new_lun->next_lun_avail_time;
#endif

	return 0;
}

static struct line *select_victim_line(struct conv_ftl *conv_ftl, bool force)
{
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	struct line_mgmt *lm = &conv_ftl->lm;
	struct line *victim_line = NULL;

	victim_line = pqueue_peek(lm->victim_line_pq);
	if (!victim_line) {
		return NULL;
	}

	if (!force && (victim_line->vpc > (spp->pgs_per_line / 8))) {
		return NULL;
	}

	pqueue_pop(lm->victim_line_pq);
	victim_line->pos = 0;
	lm->victim_line_cnt--;

	/* victim_line is a danggling node now */
	return victim_line;
}

/* here ppa identifies the block we want to clean */
static void clean_one_block(struct conv_ftl *conv_ftl, struct ppa *ppa)
{
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	struct nand_page *pg_iter = NULL;
	int cnt = 0;
	int pg;

	for (pg = 0; pg < spp->pgs_per_blk; pg++) {
		ppa->g.pg = pg;
		pg_iter = get_pg(conv_ftl->ssd, ppa);
		/* there shouldn't be any free page in victim blocks */
		NVMEV_ASSERT(pg_iter->status != PG_FREE);
		if (pg_iter->status == PG_VALID) {
			gc_read_page(conv_ftl, ppa);
			/* delay the maptbl update until "write" happens */
			gc_write_page(conv_ftl, ppa);
			cnt++;
		}
	}

	NVMEV_ASSERT(get_blk(conv_ftl->ssd, ppa)->vpc == cnt);
}

/* here ppa identifies the block we want to clean */
static void clean_one_flashpg(struct conv_ftl *conv_ftl, struct ppa *ppa)
{
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	struct convparams *cpp = &conv_ftl->cp;
	struct nand_page *pg_iter = NULL;
	int cnt = 0, i = 0;
	uint64_t completed_time = 0;
	struct ppa ppa_copy = *ppa;

	for (i = 0; i < spp->pgs_per_flashpg; i++) {
		pg_iter = get_pg(conv_ftl->ssd, &ppa_copy);
		/* there shouldn't be any free page in victim blocks */
		NVMEV_ASSERT(pg_iter->status != PG_FREE);
		if (pg_iter->status == PG_VALID)
			cnt++;

		ppa_copy.g.pg++;
	}

	ppa_copy = *ppa;

	if (cnt <= 0)
		return;

	if (cpp->enable_gc_delay) {
		struct nand_cmd gcr = {
			.type = GC_IO,
			.cmd = NAND_READ,
			.stime = 0,
			.xfer_size = spp->pgsz * cnt,
			.interleave_pci_dma = false,
			.ppa = &ppa_copy,
		};
		completed_time = ssd_advance_nand(conv_ftl->ssd, &gcr);
	}

	for (i = 0; i < spp->pgs_per_flashpg; i++) {
		pg_iter = get_pg(conv_ftl->ssd, &ppa_copy);

		/* there shouldn't be any free page in victim blocks */
		if (pg_iter->status == PG_VALID) {
			/* delay the maptbl update until "write" happens */
			gc_write_page(conv_ftl, &ppa_copy);
		}

		ppa_copy.g.pg++;
	}
}

static void mark_line_free(struct conv_ftl *conv_ftl, struct ppa *ppa)
{
	struct line_mgmt *lm = &conv_ftl->lm;
	struct line *line = get_line(conv_ftl, ppa);
	line->ipc = 0;
	line->vpc = 0;
	/* move this line to free line list */
	list_add_tail(&line->entry, &lm->free_line_list);
	lm->free_line_cnt++;
}

static int do_gc(struct conv_ftl *conv_ftl, bool force)
{
	struct line *victim_line = NULL;
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	struct ppa ppa;
	int flashpg;

	victim_line = select_victim_line(conv_ftl, force);
	if (!victim_line) {
		return -1;
	}

	ppa.g.blk = victim_line->id;
	NVMEV_DEBUG_VERBOSE("GC-ing line:%d,ipc=%d(%d),victim=%d,full=%d,free=%d\n", ppa.g.blk,
		    victim_line->ipc, victim_line->vpc, conv_ftl->lm.victim_line_cnt,
		    conv_ftl->lm.full_line_cnt, conv_ftl->lm.free_line_cnt);

	conv_ftl->wfc.credits_to_refill = victim_line->ipc;

	/* copy back valid data */
	for (flashpg = 0; flashpg < spp->flashpgs_per_blk; flashpg++) {
		int ch, lun;

		ppa.g.pg = flashpg * spp->pgs_per_flashpg;
		for (ch = 0; ch < spp->nchs; ch++) {
			for (lun = 0; lun < spp->luns_per_ch; lun++) {
				struct nand_lun *lunp;

				ppa.g.ch = ch;
				ppa.g.lun = lun;
				ppa.g.pl = 0;
				lunp = get_lun(conv_ftl->ssd, &ppa);
				clean_one_flashpg(conv_ftl, &ppa);

				if (flashpg == (spp->flashpgs_per_blk - 1)) {
					struct convparams *cpp = &conv_ftl->cp;

					mark_block_free(conv_ftl, &ppa);

					if (cpp->enable_gc_delay) {
						struct nand_cmd gce = {
							.type = GC_IO,
							.cmd = NAND_ERASE,
							.stime = 0,
							.interleave_pci_dma = false,
							.ppa = &ppa,
						};
						ssd_advance_nand(conv_ftl->ssd, &gce);
					}

					lunp->gc_endtime = lunp->next_lun_avail_time;
				}
			}
		}
	}

	/* update line status */
	mark_line_free(conv_ftl, &ppa);

	return 0;
}

static void foreground_gc(struct conv_ftl *conv_ftl)
{
	if (should_gc_high(conv_ftl)) {
		NVMEV_DEBUG_VERBOSE("should_gc_high passed");
		/* perform GC here until !should_gc(conv_ftl) */
		do_gc(conv_ftl, true);
	}
}

static bool is_same_flash_page(struct conv_ftl *conv_ftl, struct ppa ppa1, struct ppa ppa2)
{
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	uint32_t ppa1_page = ppa1.g.pg / spp->pgs_per_flashpg;
	uint32_t ppa2_page = ppa2.g.pg / spp->pgs_per_flashpg;

	return (ppa1.h.blk_in_ssd == ppa2.h.blk_in_ssd) && (ppa1_page == ppa2_page);
}

static bool conv_read(struct nvmev_ns *ns, struct nvmev_request *req, struct nvmev_result *ret)
{
	struct conv_ftl *conv_ftls = (struct conv_ftl *)ns->ftls;
	struct conv_ftl *conv_ftl = &conv_ftls[0];
	/* spp are shared by all instances*/
	struct ssdparams *spp = &conv_ftl->ssd->sp;

	struct nvme_command *cmd = req->cmd;
	uint64_t lba = cmd->rw.slba;
	uint64_t nr_lba = (cmd->rw.length + 1);
	uint64_t start_lpn = lba / spp->secs_per_pg;
	uint64_t end_lpn = (lba + nr_lba - 1) / spp->secs_per_pg;
	uint64_t lpn;
	uint64_t nsecs_start = req->nsecs_start;
	uint64_t nsecs_completed, nsecs_latest = nsecs_start;
	uint32_t xfer_size, i;
	uint32_t nr_parts = ns->nr_parts;

	struct ppa prev_ppa;
	struct nand_cmd srd = {
		.type = USER_IO,
		.cmd = NAND_READ,
		.stime = nsecs_start,
		.interleave_pci_dma = true,
	};

	NVMEV_ASSERT(conv_ftls);
	NVMEV_DEBUG_VERBOSE("%s: start_lpn=%lld, len=%lld, end_lpn=%lld", __func__, start_lpn, nr_lba, end_lpn);
	if ((end_lpn / nr_parts) >= spp->tt_pgs) {
		NVMEV_ERROR("%s: lpn passed FTL range (start_lpn=%lld > tt_pgs=%ld)\n", __func__,
			    start_lpn, spp->tt_pgs);
		return false;
	}

	if (LBA_TO_BYTE(nr_lba) <= (KB(4) * nr_parts)) {
		srd.stime += spp->fw_4kb_rd_lat;
	} else {
		srd.stime += spp->fw_rd_lat;
	}

	for (i = 0; (i < nr_parts) && (start_lpn <= end_lpn); i++, start_lpn++) {
		conv_ftl = &conv_ftls[start_lpn % nr_parts];
		xfer_size = 0;
		prev_ppa = get_maptbl_ent(conv_ftl, start_lpn / nr_parts);

		/* normal IO read path */
		for (lpn = start_lpn; lpn <= end_lpn; lpn += nr_parts) {
			uint64_t local_lpn;
			struct ppa cur_ppa;

			local_lpn = lpn / nr_parts;
			cur_ppa = get_maptbl_ent(conv_ftl, local_lpn);
			if (!mapped_ppa(&cur_ppa) || !valid_ppa(conv_ftl, &cur_ppa)) {
				NVMEV_DEBUG_VERBOSE("lpn 0x%llx not mapped to valid ppa\n", local_lpn);
				NVMEV_DEBUG_VERBOSE("Invalid ppa,ch:%d,lun:%d,blk:%d,pl:%d,pg:%d\n",
					    cur_ppa.g.ch, cur_ppa.g.lun, cur_ppa.g.blk,
					    cur_ppa.g.pl, cur_ppa.g.pg);
				continue;
			}

			// aggregate read io in same flash page
			if (mapped_ppa(&prev_ppa) &&
			    is_same_flash_page(conv_ftl, cur_ppa, prev_ppa)) {
				xfer_size += spp->pgsz;
				continue;
			}

			if (xfer_size > 0) {
				srd.xfer_size = xfer_size;
				srd.ppa = &prev_ppa;
				nsecs_completed = ssd_advance_nand(conv_ftl->ssd, &srd);
				nsecs_latest = max(nsecs_completed, nsecs_latest);
			}

			xfer_size = spp->pgsz;
			prev_ppa = cur_ppa;
		}

		// issue remaining io
		if (xfer_size > 0) {
			srd.xfer_size = xfer_size;
			srd.ppa = &prev_ppa;
			nsecs_completed = ssd_advance_nand(conv_ftl->ssd, &srd);
			nsecs_latest = max(nsecs_completed, nsecs_latest);
		}
	}

	ret->nsecs_target = nsecs_latest;
	ret->status = NVME_SC_SUCCESS;
	return true;
}

static bool conv_write(struct nvmev_ns *ns, struct nvmev_request *req, struct nvmev_result *ret)
{
	struct conv_ftl *conv_ftls = (struct conv_ftl *)ns->ftls;
	struct conv_ftl *conv_ftl = &conv_ftls[0];

	/* wbuf and spp are shared by all instances */
	struct ssdparams *spp = &conv_ftl->ssd->sp;
	struct buffer *wbuf = conv_ftl->ssd->write_buffer;

	struct nvme_command *cmd = req->cmd;
	uint64_t lba = cmd->rw.slba;
	uint64_t nr_lba = (cmd->rw.length + 1);
	uint64_t start_lpn = lba / spp->secs_per_pg;
	uint64_t end_lpn = (lba + nr_lba - 1) / spp->secs_per_pg;

	uint64_t lpn;
	uint32_t nr_parts = ns->nr_parts;

	uint64_t nsecs_latest;
	uint64_t nsecs_xfer_completed;
	uint32_t allocated_buf_size;

	struct nand_cmd swr = {
		.type = USER_IO,
		.cmd = NAND_WRITE,
		.interleave_pci_dma = false,
		.xfer_size = spp->pgsz * spp->pgs_per_oneshotpg,
	};

	NVMEV_DEBUG_VERBOSE("%s: start_lpn=%lld, len=%lld, end_lpn=%lld", __func__, start_lpn, nr_lba, end_lpn);
	if ((end_lpn / nr_parts) >= spp->tt_pgs) {
		NVMEV_ERROR("%s: lpn passed FTL range (start_lpn=%lld > tt_pgs=%ld)\n",
				__func__, start_lpn, spp->tt_pgs);
		return false;
	}

	allocated_buf_size = buffer_allocate(wbuf, LBA_TO_BYTE(nr_lba));
	if (allocated_buf_size < LBA_TO_BYTE(nr_lba))
		return false;

	nsecs_latest =
		ssd_advance_write_buffer(conv_ftl->ssd, req->nsecs_start, LBA_TO_BYTE(nr_lba));
	nsecs_xfer_completed = nsecs_latest;

	swr.stime = nsecs_latest;

	for (lpn = start_lpn; lpn <= end_lpn; lpn++) {
		uint64_t local_lpn;
		uint64_t nsecs_completed = 0;
		struct ppa ppa;

		conv_ftl = &conv_ftls[lpn % nr_parts];
		local_lpn = lpn / nr_parts;
		ppa = get_maptbl_ent(
			conv_ftl, local_lpn); // Check whether the given LPN has been written before
		if (mapped_ppa(&ppa)) {
			/* update old page information first */
			mark_page_invalid(conv_ftl, &ppa);
			set_rmap_ent(conv_ftl, INVALID_LPN, &ppa);
			NVMEV_DEBUG("%s: %lld is invalid, ", __func__, ppa2pgidx(conv_ftl, &ppa));
		}

		/* new write */
		ppa = get_new_page(conv_ftl, USER_IO);
		/* update maptbl */
		set_maptbl_ent(conv_ftl, local_lpn, &ppa);
		NVMEV_DEBUG("%s: got new ppa %lld, ", __func__, ppa2pgidx(conv_ftl, &ppa));
		/* update rmap */
		set_rmap_ent(conv_ftl, local_lpn, &ppa);

		mark_page_valid(conv_ftl, &ppa);

		/* need to advance the write pointer here */
		advance_write_pointer(conv_ftl, USER_IO);

		/* Aggregate write io in flash page */
		if (last_pg_in_wordline(conv_ftl, &ppa)) {
			swr.ppa = &ppa;

			nsecs_completed = ssd_advance_nand(conv_ftl->ssd, &swr);
			nsecs_latest = max(nsecs_completed, nsecs_latest);

			schedule_internal_operation(req->sq_id, nsecs_completed, wbuf,
						    spp->pgs_per_oneshotpg * spp->pgsz);
		}

		consume_write_credit(conv_ftl);
		check_and_refill_write_credit(conv_ftl);
	}

	if ((cmd->rw.control & NVME_RW_FUA) || (spp->write_early_completion == 0)) {
		/* Wait all flash operations */
		ret->nsecs_target = nsecs_latest;
	} else {
		/* Early completion */
		ret->nsecs_target = nsecs_xfer_completed;
	}
	ret->status = NVME_SC_SUCCESS;

	return true;
}

static void conv_flush(struct nvmev_ns *ns, struct nvmev_request *req, struct nvmev_result *ret)
{
	uint64_t start, latest;
	uint32_t i;
	struct conv_ftl *conv_ftls = (struct conv_ftl *)ns->ftls;

	start = local_clock();
	latest = start;
	for (i = 0; i < ns->nr_parts; i++) {
		latest = max(latest, ssd_next_idle_time(conv_ftls[i].ssd));
	}

	NVMEV_DEBUG_VERBOSE("%s: latency=%llu\n", __func__, latest - start);

	ret->status = NVME_SC_SUCCESS;
	ret->nsecs_target = latest;
	return;
}

/*
 * Derive deterministic per-request start offsets without global mutable state.
 * This spreads "extra" pages across channels/LUNs while keeping run-to-run stability.
 */
static inline void get_extra_start_offsets(struct nvmev_request *req, __u32 stage_tag,
					   int nchs, int luns_per_ch,
					   int *start_ch, int *start_lun)
{
	__u32 x = req->cmd->common.command_id;
	x = x * 1103515245u + (req->sq_id + 1u) * 12345u + stage_tag * 2654435761u;

	*start_ch = (nchs > 0) ? (int)(x % (__u32)nchs) : 0;
	*start_lun = (luns_per_ch > 0) ? (int)((x / (__u32)(nchs > 0 ? nchs : 1)) % (__u32)luns_per_ch) : 0;
}

/*
 * Estimate the average result bytes transferred per 16 KiB flash page after
 * filtering. The syndrome is one eighth of the original vector byte size,
 * followed by a 4-byte distance.
 *
 * cdw15 stores selectivity in hundredths of a percent (for example, 0.5%
 * is encoded as 50 and 5% as 500).
 * 벡터 하나릉 NiF로 읽어온다는 뜻임
 */
static __maybe_unused int conv_ifp_calculate_xfer_size2_for_vector_flash_page(__u32 value_type,
								__u32 vector_dimension,
								__u32 selectivity_hundredths_percent,
								uint64_t *xfer_size2)
{
	__u32 average_vectors_per_cluster;
	__u32 bytes_per_dimension;
	__u32 vector_bytes;
	__u32 bytes_per_result;
	uint64_t unfiltered_result_bytes;

	if (!xfer_size2 || !selectivity_hundredths_percent ||
		selectivity_hundredths_percent > 10000)
		return -EINVAL;

	/*
	

	 * SIFT:     UInt8, 128D, average 60 vectors/cluster.  
	 * SpaceV1B: UInt8, 100D, average 40 vectors/cluster.  
	 * Deep:     BFP16, 96D,  average 40 vectors/cluster.  
	 * Turing:   BFP16, 100D, average 40 vectors/cluster.  

	 임의의 쿼리로 인해 읽어들일 cluster들이 같은 16kb page 안에 있을 확률이 매우 낮아서 이렇게 모델링하면 됨..
	 사실상 클러스터 하나당으로 .. 

	 */
	if (value_type == 1 && vector_dimension == 128) {
		average_vectors_per_cluster = 60;
		bytes_per_dimension = 1;
	} else if ((value_type == 0 || value_type == 1) && vector_dimension == 100) {
		average_vectors_per_cluster = 40;
		bytes_per_dimension = 1;
	} else if (value_type == 3 && vector_dimension == 96) {
		average_vectors_per_cluster = 40;
		bytes_per_dimension = 2; /* fp32->bfp16 */
	} else if (value_type == 3 && vector_dimension == 100) {
		average_vectors_per_cluster = 40;
		bytes_per_dimension = 2; /* fp32->bfp16 */
	} else {
		return -EINVAL;
	}

	vector_bytes = bytes_per_dimension * vector_dimension;

	/* syndrome (one eighth of vector bytes, rounded up) plus distance */
	bytes_per_result = (vector_bytes + 7) / 8 + 4;

	/* Multiply first, then divide by 10,000, so sub-one-result averages stay nonzero. */
	unfiltered_result_bytes = (uint64_t)average_vectors_per_cluster *
		bytes_per_result;
	*xfer_size2 = (unfiltered_result_bytes * selectivity_hundredths_percent + 9999) / 10000;
	return 0;
}

/*
 * Estimate ordinary-IFP metadata return traffic per metadata flash page.
 * IFP-ideal keeps this transfer at zero because its metadata filtering is
 * in-chip. A probed cluster is charged as one metadata flash page here.
 *
 * SIFT1B calibration: RBER=0.003 (the worse RBER point), target recall=0.94
 * (the middle of 0.90/0.94/0.98), and p(rho)=0.5% (the middle of
 * 0.1%/0.5%/1%). The selectivity-specific expected codewords per probed
 * cluster were precomputed as follows:
 *   0.5%: 0.037582, 1%: 0.075289, 5%: 0.393585,
 *   10%: 0.806113, 20%: 1.626203.
 *
 * A SIFT1B codeword is one 128-D UInt8 vector (128 B). xfer_size2 is an
 * integer byte count, so we ceil(expected_codewords * codeword_bytes): a
 * fractional byte cannot be transferred, and this models the required
 * on-flash-page transfer capacity without truncation. SIFT1B consequently
 * returns 5 B, 10 B, 51 B, 104 B, and 209 B at 0.5%, 1%, 5%, 10%, and 20%.
 *
 * Deep1B uses a 96-D BFP16 flash codeword (192 B). Because ordinary IFP uses
 * the NAND_IFP_GUARDED path, its guarded CW/probed-cluster calibration is
 * used here: 0.027110, 0.055105, 0.296758, 0.602468, and 1.249848 at 0.5%,
 * 1%, 5%, 10%, and 20%, respectively. They produce 6 B, 11 B, 57 B, 116 B,
 * and 240 B after the same ceiling conversion. Ternary values are a separate
 * experiment and are intentionally not part of this IFP model.
 * SpaceV1B calibration uses the supplied fallback-CW/probed-cluster counts:
 *   0.5%: 588983/24598233 = 0.023944, 1%: 337997/6697928 = 0.050463,
 *   5%: 611074/2370919 = 0.257737, 10%: 550472/1011450 = 0.544240,
 *   20%: 1183186/1068511 = 1.107322 expected codewords per cluster.
 * SpaceV1B codewords are 100-B UInt8 vectors.
 * 
 * The post-calibration model is selected by metadata_tlc_mode:
 *   - GUARDED: use the calibrated guarded CW/probed-cluster values above.
 *   - GUARDED_PLUS_ONE_CW: add one complete CW per metadata flash page to
 *     the guarded value. This reproduces the earlier legacy +1-CW model.
 *   - THREE_STATE: UNKNOWN fallbacks add 30% to every guarded value.
 *   - NATIVE: native-TLC CW counts are respectively 90x, 47x, 20x, and
 *     10x the guarded value at 0.5%, 1%, 5%, and 10% selectivity. These
 *     multipliers apply identically to SIFT1B, Deep1B, and SpaceV1B.
 *   - NATIVE_PLUS_ONE_CW: the NativeTLC value plus one complete additional
 *     codeword per metadata flash page, matching the earlier +1-CW model.
 *
 * No NativeTLC measurement was supplied at 20%, so NativeTLC deliberately
 * rejects 20% rather than silently substituting a made-up multiplier.
 */
static __maybe_unused int conv_ifp_calculate_xfer_size2_for_metadata_flash_page(
	__u32 value_type, __u32 vector_dimension,
	__u32 selectivity_hundredths_percent,
	enum ifp_metadata_tlc_mode metadata_tlc_mode,
	uint64_t *xfer_size2)
{
	uint64_t expected_codewords_millionths;
	uint64_t codeword_bytes;
	uint64_t full_isp_codewords;
	uint64_t fallback_codeword_ppm;
	const uint64_t one_million = 1000000;

	if (!xfer_size2)
		return -EINVAL;

	if (value_type == 1 && vector_dimension == 128) {
		codeword_bytes = 128; /* SIFT1B: UInt8 x 128 */
		switch (selectivity_hundredths_percent) {
		case 50:   /* 0.5% */
			expected_codewords_millionths = 44000; /* supplied Guarded TLC CW/cluster */
			break;
		case 100:  /* 1% */
			expected_codewords_millionths = 86000;
			break;
		case 500:  /* 5% */
			expected_codewords_millionths = 421000;
			break;
		case 1000: /* 10% */
			expected_codewords_millionths = 829000;
			break;
		case 2000: /* 20% */
			expected_codewords_millionths = 1626203;
			break;
		default:
			return -EINVAL;
		}
	} else if ((value_type == 0 || value_type == 1) && vector_dimension == 100) {
		codeword_bytes = 100; /* SpaceV1B: UInt8 x 100 */
		switch (selectivity_hundredths_percent) {
		case 50:   /* 0.5% */
			expected_codewords_millionths = 28000;
			break;
		case 100:  /* 1% */
			expected_codewords_millionths = 57000;
			break;
		case 500:  /* 5% */
			expected_codewords_millionths = 275000;
			break;
		case 1000: /* 10% */
			expected_codewords_millionths = 565000;
			break;
		case 2000: /* 20% */
			expected_codewords_millionths = 1110000;
			break;
		case 10000: /* unfiltered: return all 40 vectors in an average cluster */
			expected_codewords_millionths = 40000000;
			break;
		default:
			return -EINVAL;
		}
	} else if (value_type == 3 && vector_dimension == 96) {
		codeword_bytes = 192; /* Deep1B: 96-D BFP16 */
		switch (selectivity_hundredths_percent) {
		case 50:   /* 0.5% */
			expected_codewords_millionths = 29000;
			break;
		case 100:  /* 1% */
			expected_codewords_millionths = 58000;
			break;
		case 500:  /* 5% */
			expected_codewords_millionths = 282000;
			break;
		case 1000: /* 10% */
			expected_codewords_millionths = 557000;
			break;
		case 2000: /* 20% */
			expected_codewords_millionths = 1094000;
			break;
		default:
			return -EINVAL;
		}
	} else {
		return -EINVAL;
	}

	switch (metadata_tlc_mode) {
	case IFP_METADATA_TLC_GUARDED:
		break;
	case IFP_METADATA_TLC_GUARDED_PLUS_ONE_CW:
		/* Legacy model: one additional complete CW per metadata flash page. */
		expected_codewords_millionths += one_million;
		break;
	case IFP_METADATA_TLC_THREE_STATE:
		if (value_type == 1 && vector_dimension == 128) {
			/* SIFT ternary CW/probed-cluster calibration. */
			switch (selectivity_hundredths_percent) {
			case 50: expected_codewords_millionths = 57000; break;  /* 0.057 */
			case 100: expected_codewords_millionths = 122000; break; /* 0.122 */
			case 500: expected_codewords_millionths = 535000; break; /* 0.535 */
			case 1000: expected_codewords_millionths = 1039000; break; /* 1.039 */
			default: expected_codewords_millionths =
				(expected_codewords_millionths * 130 + 99) / 100;
			}
		} else if (value_type == 3 && vector_dimension == 96) {
			/* Supplied Deep ternary CW/probed-cluster calibration. */
			switch (selectivity_hundredths_percent) {
			case 50: expected_codewords_millionths = 38000; break;  /* 0.038 */
			case 100: expected_codewords_millionths = 81000; break;  /* 0.081 */
			case 500: expected_codewords_millionths = 357000; break; /* 0.357 */
			case 1000: expected_codewords_millionths = 698000; break; /* 0.698 */
			case 2000: expected_codewords_millionths = 1360000; break; /* 1.360 */
			default: return -EINVAL;
			}
		} else {
			/*
			 * SpaceV Ternary 0.5% is unmeasured. Estimate it as 0.036 CW/cluster:
			 * 0.028 guarded CW x median(0.082/0.057, 0.358/0.275,
			 * 0.700/0.565) = 0.028 x 1.302 ~= 0.0365, rounded to 0.036.
			 * 20% remains unmeasured and unsupported.
			 */
			switch (selectivity_hundredths_percent) {
			case 50: expected_codewords_millionths = 36000; break;  /* estimated 0.036 */
			case 100: expected_codewords_millionths = 82000; break;  /* 0.082 */
			case 500: expected_codewords_millionths = 358000; break; /* 0.358 */
			case 1000: expected_codewords_millionths = 700000; break; /* 0.700 */
			default: return -EINVAL;
			}
		}
		break;
	case IFP_METADATA_TLC_NATIVE:
	case IFP_METADATA_TLC_NATIVE_PLUS_ONE_CW:
		/* Supplied Native/Guarded unknown-rate ratios for all datasets. */
		switch (selectivity_hundredths_percent) {
		case 50:   /* 0.5%: 70.9x */
			expected_codewords_millionths =
				(expected_codewords_millionths * 709 + 5) / 10;
			break;
		case 100:  /* 1%: 41.8x */
			expected_codewords_millionths =
				(expected_codewords_millionths * 418 + 5) / 10;
			break;
		case 500:  /* 5%: 18.5x */
			expected_codewords_millionths =
				(expected_codewords_millionths * 185 + 5) / 10;
			break;
		case 1000: /* 10%: 15.6x */
			expected_codewords_millionths =
				(expected_codewords_millionths * 156 + 5) / 10;
			break;
		default:
			return -EINVAL; /* Native 20% is intentionally unsupported. */
		}
		if (metadata_tlc_mode == IFP_METADATA_TLC_NATIVE_PLUS_ONE_CW)
			expected_codewords_millionths += one_million;
		break;
	case IFP_METADATA_TLC_SYNDROME_FALLBACK:
		/*
		 * Metadata syndrome model: only metadata CWs unresolved in flash are
		 * returned to the controller. The RBER table supplies this controller
		 * fallback percentage; its complement is the channel reduction.
		 *
		 * Use the same packed/unpacked ISP metadata baseline selected above so
		 * syndrome IFP can be compared directly with ISP in either layout.
		 */
		if (value_type == 1 && vector_dimension == 128) {
			full_isp_codewords = (isp_metadata_layout == ISP_METADATA_PACKED) ? 12 : 60;
			switch (ifp_syndrome_rber) {
			case IFP_SYNDROME_RBER_001: fallback_codeword_ppm = 593610; break;
			case IFP_SYNDROME_RBER_002: fallback_codeword_ppm = 835000; break;
			case IFP_SYNDROME_RBER_003: fallback_codeword_ppm = 933070; break;
			default: return -EINVAL;
			}
		} else if (value_type == 3 && vector_dimension == 96) {
			full_isp_codewords = (isp_metadata_layout == ISP_METADATA_PACKED) ? 10 : 40;
			switch (ifp_syndrome_rber) {
			case IFP_SYNDROME_RBER_001: fallback_codeword_ppm = 763240; break;
			case IFP_SYNDROME_RBER_002: fallback_codeword_ppm = 944030; break;
			case IFP_SYNDROME_RBER_003: fallback_codeword_ppm = 986790; break;
			default: return -EINVAL;
			}
		} else { /* SpaceV1B */
			full_isp_codewords = (isp_metadata_layout == ISP_METADATA_PACKED) ? 10 : 40;
			switch (ifp_syndrome_rber) {
			case IFP_SYNDROME_RBER_001: fallback_codeword_ppm = 513420; break;
			case IFP_SYNDROME_RBER_002: fallback_codeword_ppm = 763410; break;
			case IFP_SYNDROME_RBER_003: fallback_codeword_ppm = 885050; break;
			default: return -EINVAL;
			}
		}

		expected_codewords_millionths = full_isp_codewords * fallback_codeword_ppm;
		break;
	default:
		return -EINVAL;
	}

	/* One metadata flash page is one probed cluster in this model. */
	*xfer_size2 = (expected_codewords_millionths * codeword_bytes +
			   one_million - 1) / one_million;
	return 0;
}

/*
 * ISP transfers metadata codewords to the controller before filtering.
 * Packed mode packs records within each metadata flash page (one page per
 * cluster); no codeword is shared across clusters. Unpacked mode uses the
 * calibrated full-codeword counts per probed cluster.
 * The active 18-bit layout is 23 B/vector for SIFT/SpaceV (10 tags) and
 * 45 B/vector for Deep (20 tags).  It must match spdklib/myspdk.c.
 */
static __maybe_unused int conv_isp_calculate_xfer_size_for_metadata_flash_page(
	__u32 value_type, __u32 vector_dimension, uint64_t total_metadata_bytes,
	__u32 metadata_flash_pages, uint64_t *xfer_size)
{
	uint64_t isp_metadata_bytes_per_vector;
	uint64_t codeword_bytes;

	if (!xfer_size || !metadata_flash_pages)
		return -EINVAL;

	if (value_type == 1 && vector_dimension == 128) {
		codeword_bytes = 128; /* SIFT1B: UInt8 x 128 */
		isp_metadata_bytes_per_vector = 23; /* 18-bit tag x 10 */
	} else if ((value_type == 0 || value_type == 1) && vector_dimension == 100) {
		codeword_bytes = 100; /* SpaceV1B: UInt8 x 100 (accept legacy Int8 tag too) */
		isp_metadata_bytes_per_vector = 23; /* 18-bit tag x 10 */
	} else if (value_type == 3 && vector_dimension == 96) {
		codeword_bytes = 192; /* Deep1B: 96-D BFP16 in flash */
		isp_metadata_bytes_per_vector = 45; /* 18-bit tag x 20 */
	} else {
		return -EINVAL;
	}
	if (total_metadata_bytes % isp_metadata_bytes_per_vector)
		return -EINVAL;

	if (isp_metadata_layout == ISP_METADATA_UNPACKED) {
		uint64_t vectors_per_probed_cluster;

		if (value_type == 1 && vector_dimension == 128)
			vectors_per_probed_cluster = 60; /* SIFT1B */
		else if (value_type == 3 && vector_dimension == 96)
			vectors_per_probed_cluster = 40; /* Deep1B */
		else
			vectors_per_probed_cluster = 40; /* SpaceV1B */

		*xfer_size = vectors_per_probed_cluster * codeword_bytes;
		return 0;
	}

	/* Packed CW/cluster from dataset-specific average vector counts. */
	if (value_type == 1 && vector_dimension == 128)
		*xfer_size = 12ULL * codeword_bytes; /* SIFT: ceil(60 / 5) */
	else if (value_type == 3 && vector_dimension == 96)
		*xfer_size = 10ULL * codeword_bytes; /* Deep: ceil(40 / 4) */
	else
		*xfer_size = 10ULL * codeword_bytes; /* SpaceV: ceil(40 / 4) */
	return 0;
}

static bool conv_ifp(struct nvmev_ns *ns, struct nvmev_request *req, struct nvmev_result *ret) {
	
	struct nvme_command *cmd = req->cmd;

	/*
		conf_ifp랑 다른 점은 xfer size만

		SPTAG의  DefinitionList.h에서 관리중

		VectorValueType::Int8      = 0
		VectorValueType::UInt8     = 1
		VectorValueType::Int16     = 2
		VectorValueType::Float     = 3
		VectorValueType::Undefined = 4
	

		cdw10: vector value type (위 참고)
		cdw11: dimension
		cdw12: physical vector flash-page count. Float lists are already
		       converted from FP32 source pages to BFP16 pages by the host.

		sift1M 기준 183개 page 읽음
	*/
	__u32 cdw10 = cmd->common.cdw10[0];
	__u32 cdw11 = cmd->common.cdw10[1];
	__u32 cdw12 = cmd->common.cdw10[2];

	/* FANNS를 위한 수정 */
	/* 
		13: total metadata size, 
		14: total metadata flash count 
		15: selectivity in hundredths of a percent (500 means 5%)

	*/
	__u32 cdw13 = cmd->common.cdw10[3];
	__u32 cdw14 = cmd->common.cdw10[4];
	__u32 cdw15 = cmd->common.cdw10[5];
	/* FANNS를 위한 수정 */



	struct conv_ftl *conv_ftls = (struct conv_ftl *)ns->ftls;
	struct conv_ftl *conv_ftl = &conv_ftls[0];
	/* spp are shared by all instances*/
	struct ssdparams *spp = &conv_ftl->ssd->sp;

	uint64_t nsecs_start = req->nsecs_start;
	uint64_t nsecs_completed, nsecs_latest = nsecs_start;
	uint64_t nsecs_metadata_completed;
	uint32_t xfer_size, i;
	
	int ch, lun;

	struct ppa ppa;
	struct nand_cmd srd = {
		.type = USER_IO,
		.cmd = NAND_IFP_GUARDED,
		.stime = nsecs_start,
		.interleave_pci_dma = false,
	};

	NVMEV_ASSERT(conv_ftls);

	// int flash_pages_to_read = cdw12; 기존 벡터를 읽는 가정에서 먼저 metadata를 읽는 가정으로 바뀌었음. 
	int flash_pages_to_read = cdw14;

	int flash_pages_ch_base;
	int flash_pages_ch_extra;
	int flash_pages_this_ch;

	int flash_pages_lun_base;
	int flash_pages_lun_extra;
	int flash_pages_this_lun;
	int start_ch, start_lun;

	srd.stime += spp->fw_rd_lat;


	/* FANNS를 위한 수정 */
	// Previous 32-bit query-tag layout: 8 B/query (two tags).
	int query_metadata_size = 5; // 18-bit packed query tag x 2 = ceil(36 / 8) B/query

	/* FANNS를 위한 수정 */


	// query vector 크기 dimensin * type size
	int query_vector_size = 0;
	query_vector_size = cdw11 * (cdw10 == 3 ? sizeof(float) : sizeof(uint8_t));

	// srd.xfer_size = query_vector_size;
	// srd.xfer_size2 = 128; // 512byte당 4byte(거리). 니까. 16*1024/512*4

	/* FANNS를 위한 수정*/
	srd.xfer_size = query_metadata_size;
	if (conv_ifp_calculate_xfer_size2_for_metadata_flash_page(cdw10, cdw11,
								  cdw15, ifp_metadata_tlc_mode,
										  &srd.xfer_size2)) {
		NVMEV_ERROR("Unsupported IFP metadata xfer model: type=%u, dim=%u, selectivity=%u\n",
					cdw10, cdw11, cdw15);
		return false;
	}

	/*
	 * Syndrome fallback isolates the metadata-channel benefit against the ISP
	 * baseline.  It therefore uses the ordinary ISP/IFP read latency (30 us),
	 * while xfer_size2 remains the syndrome-induced controller fallback traffic.
	 * Other IFP metadata modes retain the Guarded-TLC latency.
	 */
	if (ifp_metadata_tlc_mode == IFP_METADATA_TLC_SYNDROME_FALLBACK)
		srd.cmd = NAND_IFP;

	// 지울 것.  ifp ideal이랑 유사하다고 가정해보자.
	// srd.xfer_size2 = 0;

	/* FANNS를 위한 수정*/


	// printk("conv_spdk: vector_type=%u, dimension=%u, flash_pages_to_read=%u, query_vector_size=%d\n",
	// 	cdw10, cdw11, flash_pages_to_read, query_vector_size);


	/*
	 * 균등 분배 정책 (고정 시작):
	 * 1) 채널 단위로 flash_pages_to_read를 nchs에 균등 분배 (차이 <= 1)
	 * 2) 각 채널 내에서 flash_pages_this_ch를 luns_per_ch에 균등 분배 (차이 <= 1)
	 * 3) extra는 항상 ch0/lun0부터 순서대로 할당
	 */
	flash_pages_ch_base = flash_pages_to_read / spp->nchs;
	flash_pages_ch_extra = flash_pages_to_read % spp->nchs;
	get_extra_start_offsets(req, 1, spp->nchs, spp->luns_per_ch, &start_ch, &start_lun);

	ppa.ppa = 0;
	for (ch = 0; ch < spp->nchs; ch++) {
		ppa.g.ch = ch;

		int ch_extra_offset = (ch + spp->nchs - start_ch) % spp->nchs;
		flash_pages_this_ch = flash_pages_ch_base + ((ch_extra_offset < flash_pages_ch_extra) ? 1 : 0);
		
		flash_pages_lun_base = flash_pages_this_ch / spp->luns_per_ch;
		flash_pages_lun_extra = flash_pages_this_ch % spp->luns_per_ch;

		for (lun = 0; lun < spp->luns_per_ch; lun++) {
			ppa.g.lun = lun;

			int lun_extra_offset = (lun + spp->luns_per_ch - start_lun) % spp->luns_per_ch;
			flash_pages_this_lun = flash_pages_lun_base + ((lun_extra_offset < flash_pages_lun_extra) ? 1 : 0);

			srd.ppa = &ppa;
			srd.flash_pages = flash_pages_this_lun;

			if (flash_pages_this_lun == 0)
				continue;

			nsecs_completed = ssd_advance_nand(conv_ftl->ssd, &srd);
			nsecs_latest = max(nsecs_completed, nsecs_latest);
		}
	}
	nsecs_metadata_completed = nsecs_latest;



	
	srd.cmd = NAND_IFP;
	flash_pages_to_read = cdw12; 

	if (cdw10 == 3)
		query_vector_size /= 2; // FP32 query represented as BFP16 in flash

	srd.stime = nsecs_latest;
	srd.xfer_size = query_vector_size;



	// srd.xfer_size2 
	if (conv_ifp_calculate_xfer_size2_for_vector_flash_page(cdw10, cdw11, cdw15,
									&srd.xfer_size2)) {
		NVMEV_ERROR("Unsupported IFP xfer model: type=%u, dim=%u, selectivity=%u\n",
					cdw10, cdw11, cdw15);
		return false;
	}



	



	flash_pages_ch_base = flash_pages_to_read / spp->nchs;
	flash_pages_ch_extra = flash_pages_to_read % spp->nchs;
	get_extra_start_offsets(req, 1, spp->nchs, spp->luns_per_ch, &start_ch, &start_lun);

	ppa.ppa = 0;
	for (ch = 0; ch < spp->nchs; ch++) {
		ppa.g.ch = ch;

		int ch_extra_offset = (ch + spp->nchs - start_ch) % spp->nchs;
		flash_pages_this_ch = flash_pages_ch_base + ((ch_extra_offset < flash_pages_ch_extra) ? 1 : 0);
		
		flash_pages_lun_base = flash_pages_this_ch / spp->luns_per_ch;
		flash_pages_lun_extra = flash_pages_this_ch % spp->luns_per_ch;

		for (lun = 0; lun < spp->luns_per_ch; lun++) {
			ppa.g.lun = lun;

			int lun_extra_offset = (lun + spp->luns_per_ch - start_lun) % spp->luns_per_ch;
			flash_pages_this_lun = flash_pages_lun_base + ((lun_extra_offset < flash_pages_lun_extra) ? 1 : 0);

			srd.ppa = &ppa;
			srd.flash_pages = flash_pages_this_lun;

			if (flash_pages_this_lun == 0)
				continue;

			nsecs_completed = ssd_advance_nand(conv_ftl->ssd, &srd);
			nsecs_latest = max(nsecs_completed, nsecs_latest);
		}
	}

	/*
	 * Each guarded IFP request first searches metadata pages, then reads the
	 * surviving vector pages. Keep their simulated critical-path latencies
	 * separately so /proc/nvmev/ifp_timing can report per-run averages.
	 */
	atomic64_inc(&nvmev_vdev->ifp_timing_requests);
	atomic64_add(nsecs_metadata_completed - nsecs_start,
			 &nvmev_vdev->ifp_metadata_nsecs);
	atomic64_add(nsecs_latest - nsecs_metadata_completed,
			 &nvmev_vdev->ifp_vector_nsecs);
	atomic64_add(nsecs_latest - nsecs_start,
			 &nvmev_vdev->ifp_total_nsecs);

	/* 
	nsecs_latest = ssd_advance_pcie(conv_ftl->ssd, nsecs_latest, query_vector_size*10);
	*/

	ret->nsecs_target = nsecs_latest;
	ret->status = NVME_SC_SUCCESS;
	return true;
}




static bool conv_ifp_ideal(struct nvmev_ns *ns, struct nvmev_request *req, struct nvmev_result *ret) {
	
	struct nvme_command *cmd = req->cmd;

	/*
		conf_ifp랑 다른 점은 xfer size만

		SPTAG의  DefinitionList.h에서 관리중

		VectorValueType::Int8      = 0
		VectorValueType::UInt8     = 1
		VectorValueType::Int16     = 2
		VectorValueType::Float     = 3
		VectorValueType::Undefined = 4
	

		cdw10: vector value type (위 참고)
		cdw11: dimension
		cdw12: physical vector flash-page count. Float lists are already
		       converted from FP32 source pages to BFP16 pages by the host.

		sift1M 기준 183개 page 읽음
	*/
	__u32 cdw10 = cmd->common.cdw10[0];
	__u32 cdw11 = cmd->common.cdw10[1];
	__u32 cdw12 = cmd->common.cdw10[2];

	/* FANNS를 위한 수정 */
	/* 
		13: total metadata size, 
		14: total metadata flash count 
		15: selectivity in hundredths of a percent (500 means 5%)

	*/
	__u32 cdw13 = cmd->common.cdw10[3];
	__u32 cdw14 = cmd->common.cdw10[4];
	__u32 cdw15 = cmd->common.cdw10[5];
	/* FANNS를 위한 수정 */



	struct conv_ftl *conv_ftls = (struct conv_ftl *)ns->ftls;
	struct conv_ftl *conv_ftl = &conv_ftls[0];
	/* spp are shared by all instances*/
	struct ssdparams *spp = &conv_ftl->ssd->sp;

	uint64_t nsecs_start = req->nsecs_start;
	uint64_t nsecs_completed, nsecs_latest = nsecs_start;
	uint32_t xfer_size, i;
	
	int ch, lun;

	struct ppa ppa;
	struct nand_cmd srd = {
		.type = USER_IO,
		.cmd = NAND_IFP_IDEAL,
		.stime = nsecs_start,
		.interleave_pci_dma = false,
	};

	NVMEV_ASSERT(conv_ftls);

	// int flash_pages_to_read = cdw12; 기존 벡터를 읽는 가정에서 먼저 metadata를 읽는 가정으로 바뀌었음. 
	int flash_pages_to_read = cdw14;

	int flash_pages_ch_base;
	int flash_pages_ch_extra;
	int flash_pages_this_ch;

	int flash_pages_lun_base;
	int flash_pages_lun_extra;
	int flash_pages_this_lun;
	int start_ch, start_lun;

	srd.stime += spp->fw_rd_lat;


	/* FANNS를 위한 수정 */
	// Previous 32-bit query-tag layout: 8 B/query (two tags).
	int query_metadata_size = 5; // 18-bit packed query tag x 2 = ceil(36 / 8) B/query

	/* FANNS를 위한 수정 */


	// query vector 크기 dimensin * type size
	int query_vector_size = 0;
	query_vector_size = cdw11 * (cdw10 == 3 ? sizeof(float) : sizeof(uint8_t));

	// srd.xfer_size = query_vector_size;
	// srd.xfer_size2 = 128; // 512byte당 4byte(거리). 니까. 16*1024/512*4

	/* FANNS를 위한 수정*/
	srd.xfer_size = query_metadata_size;
	srd.xfer_size2 = 0; // metadata를 flash에서 모두 처리할 수 있다고 가정. storage로 가져오지 않고.

	/* FANNS를 위한 수정*/


	


	// printk("conv_spdk: vector_type=%u, dimension=%u, flash_pages_to_read=%u, query_vector_size=%d\n",
	// 	cdw10, cdw11, flash_pages_to_read, query_vector_size);


	/*
	 * 균등 분배 정책 (고정 시작):
	 * 1) 채널 단위로 flash_pages_to_read를 nchs에 균등 분배 (차이 <= 1)
	 * 2) 각 채널 내에서 flash_pages_this_ch를 luns_per_ch에 균등 분배 (차이 <= 1)
	 * 3) extra는 항상 ch0/lun0부터 순서대로 할당
	 */
	flash_pages_ch_base = flash_pages_to_read / spp->nchs;
	flash_pages_ch_extra = flash_pages_to_read % spp->nchs;
	get_extra_start_offsets(req, 1, spp->nchs, spp->luns_per_ch, &start_ch, &start_lun);

	ppa.ppa = 0;
	for (ch = 0; ch < spp->nchs; ch++) {
		ppa.g.ch = ch;

		int ch_extra_offset = (ch + spp->nchs - start_ch) % spp->nchs;
		flash_pages_this_ch = flash_pages_ch_base + ((ch_extra_offset < flash_pages_ch_extra) ? 1 : 0);
		
		flash_pages_lun_base = flash_pages_this_ch / spp->luns_per_ch;
		flash_pages_lun_extra = flash_pages_this_ch % spp->luns_per_ch;

		for (lun = 0; lun < spp->luns_per_ch; lun++) {
			ppa.g.lun = lun;

			int lun_extra_offset = (lun + spp->luns_per_ch - start_lun) % spp->luns_per_ch;
			flash_pages_this_lun = flash_pages_lun_base + ((lun_extra_offset < flash_pages_lun_extra) ? 1 : 0);

			srd.ppa = &ppa;
			srd.flash_pages = flash_pages_this_lun;

			if (flash_pages_this_lun == 0)
				continue;

			nsecs_completed = ssd_advance_nand(conv_ftl->ssd, &srd);
			nsecs_latest = max(nsecs_completed, nsecs_latest);
		}
	}
	flash_pages_to_read = cdw12; 

	if (cdw10 == 3)
		query_vector_size /= 2; // FP32 query represented as BFP16 in flash

	srd.stime = nsecs_latest;
	srd.xfer_size = query_vector_size;


	// srd.xfer_size2 
	if (conv_ifp_calculate_xfer_size2_for_vector_flash_page(cdw10, cdw11, cdw15,
									&srd.xfer_size2)) {
		NVMEV_ERROR("Unsupported IFP xfer model: type=%u, dim=%u, selectivity=%u\n",
					cdw10, cdw11, cdw15);
		return false;
	}


	flash_pages_ch_base = flash_pages_to_read / spp->nchs;
	flash_pages_ch_extra = flash_pages_to_read % spp->nchs;
	get_extra_start_offsets(req, 1, spp->nchs, spp->luns_per_ch, &start_ch, &start_lun);

	ppa.ppa = 0;
	for (ch = 0; ch < spp->nchs; ch++) {
		ppa.g.ch = ch;

		int ch_extra_offset = (ch + spp->nchs - start_ch) % spp->nchs;
		flash_pages_this_ch = flash_pages_ch_base + ((ch_extra_offset < flash_pages_ch_extra) ? 1 : 0);
		
		flash_pages_lun_base = flash_pages_this_ch / spp->luns_per_ch;
		flash_pages_lun_extra = flash_pages_this_ch % spp->luns_per_ch;

		for (lun = 0; lun < spp->luns_per_ch; lun++) {
			ppa.g.lun = lun;

			int lun_extra_offset = (lun + spp->luns_per_ch - start_lun) % spp->luns_per_ch;
			flash_pages_this_lun = flash_pages_lun_base + ((lun_extra_offset < flash_pages_lun_extra) ? 1 : 0);

			srd.ppa = &ppa;
			srd.flash_pages = flash_pages_this_lun;

			if (flash_pages_this_lun == 0)
				continue;

			nsecs_completed = ssd_advance_nand(conv_ftl->ssd, &srd);
			nsecs_latest = max(nsecs_completed, nsecs_latest);
		}
	}

	/* 
	nsecs_latest = ssd_advance_pcie(conv_ftl->ssd, nsecs_latest, query_vector_size*10);
	*/

	ret->nsecs_target = nsecs_latest;
	ret->status = NVME_SC_SUCCESS;
	return true;
}




static bool conv_ifp_reis(struct nvmev_ns *ns, struct nvmev_request *req, struct nvmev_result *ret) {
	
	struct nvme_command *cmd = req->cmd;

	/*
		conf_ifp랑 다른 점은 xfer size만

		SPTAG의  DefinitionList.h에서 관리중

		VectorValueType::Int8      = 0
		VectorValueType::UInt8     = 1
		VectorValueType::Int16     = 2
		VectorValueType::Float     = 3
		VectorValueType::Undefined = 4
	

		cdw10: vector value type (위 참고)
		cdw11: dimension
		cdw12: flash page count (page count /4 ceiling)
		cdw13: reranking 해야할 vector 수인데. 사실상 읽어야할 16kb page수와 동일하다고 볼 수 있음..

		sift1M 기준 183개 page 읽음
	*/
	__u32 cdw10 = cmd->common.cdw10[0];
	__u32 cdw11 = cmd->common.cdw10[1];
	__u32 cdw12 = cmd->common.cdw10[2];
	__u32 cdw13 = cmd->common.cdw10[3];

	struct conv_ftl *conv_ftls = (struct conv_ftl *)ns->ftls;
	struct conv_ftl *conv_ftl = &conv_ftls[0];
	/* spp are shared by all instances*/
	struct ssdparams *spp = &conv_ftl->ssd->sp;

	uint64_t nsecs_start = req->nsecs_start;
	uint64_t nsecs_completed, nsecs_latest = nsecs_start;
	uint32_t xfer_size, i;
	
	int ch, lun;

	struct ppa ppa;
	struct nand_cmd srd = {
		.type = USER_IO,
		.cmd = NAND_IFP_REIS,
		.stime = nsecs_start,
		.interleave_pci_dma = false,
	};

	NVMEV_ASSERT(conv_ftls);

	int flash_pages_to_read = cdw12;

	int flash_pages_ch_base;
	int flash_pages_ch_extra;
	int flash_pages_this_ch;

	int flash_pages_lun_base;
	int flash_pages_lun_extra;
	int flash_pages_this_lun;
	int start_ch, start_lun;
	int rerank_start_ch, rerank_start_lun;

	srd.stime += spp->fw_rd_lat;

	// query vector 크기 dimensin * type size
	int query_vector_size = 0;

	/* 1bit를 쓰니까 */
	query_vector_size = cdw11 / 8;

	srd.xfer_size = query_vector_size;
	srd.xfer_size2 = 16*1024/(cdw11/8) * 4;

	int divisor = (cdw10 == 3 ? 32 : 8);
	flash_pages_to_read /= divisor;


	/*
	 * 균등 분배 정책 (고정 시작):
	 * 1) 채널 단위로 flash_pages_to_read를 nchs에 균등 분배 (차이 <= 1)
	 * 2) 각 채널 내에서 flash_pages_this_ch를 luns_per_ch에 균등 분배 (차이 <= 1)
	 * 3) extra는 항상 ch0/lun0부터 순서대로 할당
	 */
	flash_pages_ch_base = flash_pages_to_read / spp->nchs;
	flash_pages_ch_extra = flash_pages_to_read % spp->nchs;
	get_extra_start_offsets(req, 1, spp->nchs, spp->luns_per_ch, &start_ch, &start_lun);

	ppa.ppa = 0;
	for (ch = 0; ch < spp->nchs; ch++) {
		ppa.g.ch = ch;

		int ch_extra_offset = (ch + spp->nchs - start_ch) % spp->nchs;
		flash_pages_this_ch = flash_pages_ch_base + ((ch_extra_offset < flash_pages_ch_extra) ? 1 : 0);
		
		flash_pages_lun_base = flash_pages_this_ch / spp->luns_per_ch;
		flash_pages_lun_extra = flash_pages_this_ch % spp->luns_per_ch;

		for (lun = 0; lun < spp->luns_per_ch; lun++) {
			ppa.g.lun = lun;

			int lun_extra_offset = (lun + spp->luns_per_ch - start_lun) % spp->luns_per_ch;
			flash_pages_this_lun = flash_pages_lun_base + ((lun_extra_offset < flash_pages_lun_extra) ? 1 : 0);

			srd.ppa = &ppa;
			srd.flash_pages = flash_pages_this_lun;

			if (flash_pages_this_lun == 0)
				continue;

			nsecs_completed = ssd_advance_nand(conv_ftl->ssd, &srd);
			nsecs_latest = max(nsecs_completed, nsecs_latest);
		}
	}

	ppa.ppa = 0;
	flash_pages_to_read = cdw13; // reranking 해야할 숫자를 cdw13으로 받아옴
	// printk("flash_pages_to_read%d\n", flash_pages_to_read);

	flash_pages_ch_base = flash_pages_to_read / spp->nchs;
	flash_pages_ch_extra = flash_pages_to_read % spp->nchs;
	get_extra_start_offsets(req, 2, spp->nchs, spp->luns_per_ch, &rerank_start_ch, &rerank_start_lun);

	
	srd.type = USER_IO;
	srd.cmd = NAND_IFP_REIS_RERANK;
	srd.stime = nsecs_latest;
	srd.interleave_pci_dma = false;
	srd.xfer_size2 = 16*1024;


	for (ch = 0; ch < spp->nchs; ch++) {
		ppa.g.ch = ch;

		int ch_extra_offset = (ch + spp->nchs - rerank_start_ch) % spp->nchs;
		flash_pages_this_ch = flash_pages_ch_base + ((ch_extra_offset < flash_pages_ch_extra) ? 1 : 0);
		
		flash_pages_lun_base = flash_pages_this_ch / spp->luns_per_ch;
		flash_pages_lun_extra = flash_pages_this_ch % spp->luns_per_ch;

		for (lun = 0; lun < spp->luns_per_ch; lun++) {
			ppa.g.lun = lun;

			int lun_extra_offset = (lun + spp->luns_per_ch - rerank_start_lun) % spp->luns_per_ch;
			flash_pages_this_lun = flash_pages_lun_base + ((lun_extra_offset < flash_pages_lun_extra) ? 1 : 0);

			srd.ppa = &ppa;
			srd.flash_pages = flash_pages_this_lun;

			if (flash_pages_this_lun == 0)
				continue;

			nsecs_completed = ssd_advance_nand(conv_ftl->ssd, &srd);
			nsecs_latest = max(nsecs_completed, nsecs_latest);
		}
	}


	/* 
	nsecs_latest = ssd_advance_pcie(conv_ftl->ssd, nsecs_latest, query_vector_size*10);
	*/

	ret->nsecs_target = nsecs_latest;
	ret->status = NVME_SC_SUCCESS;
	return true;
}



// *IFP인 conv_spdk와 다른 점은 xfer size만 다름* 

static bool conv_isp(struct nvmev_ns *ns, struct nvmev_request *req, struct nvmev_result *ret) {
	
	struct nvme_command *cmd = req->cmd;

	/*
		SPTAG의  DefinitionList.h에서 관리중

		VectorValueType::Int8      = 0
		VectorValueType::UInt8     = 1
		VectorValueType::Int16     = 2
		VectorValueType::Float     = 3
		VectorValueType::Undefined = 4
	

		cdw10: vector value type (위 참고)
		cdw11: dimension
		cdw12: physical vector flash-page count. Float lists are already
		       converted from FP32 source pages to BFP16 pages by the host.

		sift1M 기준 183개 page 읽음
	*/
	__u32 cdw10 = cmd->common.cdw10[0];
	__u32 cdw11 = cmd->common.cdw10[1];
	__u32 cdw12 = cmd->common.cdw10[2];


	/* FANNS를 위한 수정 */
	/* 
		13: total metadata size, 
		14: total metadata flash count 
		15: selectivity in hundredths of a percent (500 means 5%)

	*/
	__u32 cdw13 = cmd->common.cdw10[3];
	__u32 cdw14 = cmd->common.cdw10[4];
	__u32 cdw15 = cmd->common.cdw10[5];
	/* FANNS를 위한 수정 */



	struct conv_ftl *conv_ftls = (struct conv_ftl *)ns->ftls;
	struct conv_ftl *conv_ftl = &conv_ftls[0];
	/* spp are shared by all instances*/
	struct ssdparams *spp = &conv_ftl->ssd->sp;

	uint64_t nsecs_start = req->nsecs_start;
	uint64_t nsecs_completed, nsecs_latest = nsecs_start;
	uint64_t nsecs_metadata_completed;
	uint32_t xfer_size, i;
	
	int ch, lun;

	struct ppa ppa;
	struct nand_cmd srd = {
		.type = USER_IO,
		.cmd = NAND_ISP,
		.stime = nsecs_start,
		.interleave_pci_dma = false,
	};

	NVMEV_ASSERT(conv_ftls);

	int flash_pages_to_read = cdw14;

	int flash_pages_ch_base;
	int flash_pages_ch_extra;
	int flash_pages_this_ch;

	int flash_pages_lun_base;
	int flash_pages_lun_extra;
	int flash_pages_this_lun;
	int start_ch, start_lun;

	srd.stime += spp->fw_rd_lat;


	/* FANNS를 위한 수정 */
	// Previous 32-bit query-tag layout: 8 B/query (two tags).
	int query_metadata_size = 5; // 18-bit packed query tag x 2 = ceil(36 / 8) B/query

	/* FANNS를 위한 수정 */

	// // query vector 크기 dimensin * type size
	int query_vector_size = 0;
	query_vector_size = cdw11 * (cdw10 == 3 ? sizeof(float) : sizeof(uint8_t));

	/* ISP metadata return traffic follows isp_metadata_packing_enabled. */
	if (conv_isp_calculate_xfer_size_for_metadata_flash_page(cdw10, cdw11,
									cdw13, cdw14, &srd.xfer_size)) {
		NVMEV_ERROR("Unsupported ISP metadata codeword model: type=%u, dim=%u, metadata=%u, pages=%u\n",
					cdw10, cdw11, cdw13, cdw14);
		return false;
	}

	/* 
	 * 균등 분배 정책 (고정 시작):
	 * 1) 채널 단위로 flash_pages_to_read를 nchs에 균등 분배 (차이 <= 1)
	 * 2) 각 채널 내에서 flash_pages_this_ch를 luns_per_ch에 균등 분배 (차이 <= 1)
	 * 3) extra는 항상 ch0/lun0부터 순서대로 할당
	 */
	flash_pages_ch_base = flash_pages_to_read / spp->nchs;
	flash_pages_ch_extra = flash_pages_to_read % spp->nchs;
	get_extra_start_offsets(req, 1, spp->nchs, spp->luns_per_ch, &start_ch, &start_lun);

	ppa.ppa = 0;
	for (ch = 0; ch < spp->nchs; ch++) {
		ppa.g.ch = ch;

		int ch_extra_offset = (ch + spp->nchs - start_ch) % spp->nchs;
		flash_pages_this_ch = flash_pages_ch_base + ((ch_extra_offset < flash_pages_ch_extra) ? 1 : 0);
		
		flash_pages_lun_base = flash_pages_this_ch / spp->luns_per_ch;
		flash_pages_lun_extra = flash_pages_this_ch % spp->luns_per_ch;

		for (lun = 0; lun < spp->luns_per_ch; lun++) {
			ppa.g.lun = lun;

			int lun_extra_offset = (lun + spp->luns_per_ch - start_lun) % spp->luns_per_ch;
			flash_pages_this_lun = flash_pages_lun_base + ((lun_extra_offset < flash_pages_lun_extra) ? 1 : 0);

			srd.ppa = &ppa;
			srd.flash_pages = flash_pages_this_lun;

			if (flash_pages_this_lun == 0)
				continue;

			nsecs_completed = ssd_advance_nand(conv_ftl->ssd, &srd);
			nsecs_latest = max(nsecs_completed, nsecs_latest);
		}
	}

	nsecs_metadata_completed = nsecs_latest;
	flash_pages_to_read = cdw12; 

	if (cdw10 == 3)
		query_vector_size /= 2; // FP32 query represented as BFP16 in flash
	srd.cmd = NAND_IFP;
	srd.stime = nsecs_latest;
	srd.xfer_size = query_vector_size;

 

	// srd.xfer_size2 
	if (conv_ifp_calculate_xfer_size2_for_vector_flash_page(cdw10, cdw11, cdw15,
									&srd.xfer_size2)) {
		NVMEV_ERROR("Unsupported IFP xfer model: type=%u, dim=%u, selectivity=%u\n",
					cdw10, cdw11, cdw15);
		return false;
	}

	
	

	flash_pages_ch_base = flash_pages_to_read / spp->nchs;
	flash_pages_ch_extra = flash_pages_to_read % spp->nchs;
	get_extra_start_offsets(req, 1, spp->nchs, spp->luns_per_ch, &start_ch, &start_lun);

	ppa.ppa = 0;
	for (ch = 0; ch < spp->nchs; ch++) {
		ppa.g.ch = ch;

		int ch_extra_offset = (ch + spp->nchs - start_ch) % spp->nchs;
		flash_pages_this_ch = flash_pages_ch_base + ((ch_extra_offset < flash_pages_ch_extra) ? 1 : 0);
		
		flash_pages_lun_base = flash_pages_this_ch / spp->luns_per_ch;
		flash_pages_lun_extra = flash_pages_this_ch % spp->luns_per_ch;

		for (lun = 0; lun < spp->luns_per_ch; lun++) {
			ppa.g.lun = lun;

			int lun_extra_offset = (lun + spp->luns_per_ch - start_lun) % spp->luns_per_ch;
			flash_pages_this_lun = flash_pages_lun_base + ((lun_extra_offset < flash_pages_lun_extra) ? 1 : 0);

			srd.ppa = &ppa;
			srd.flash_pages = flash_pages_this_lun;

			if (flash_pages_this_lun == 0)
				continue;

			nsecs_completed = ssd_advance_nand(conv_ftl->ssd, &srd);
			nsecs_latest = max(nsecs_completed, nsecs_latest);
		}
	}

	/*
	 * ISP sends every probed metadata codeword before the second, surviving
	 * vector-read phase. Keep those two serial phases separately for
	 * /proc/nvmev/isp_timing.
	 */
	atomic64_inc(&nvmev_vdev->isp_timing_requests);
	atomic64_add(nsecs_metadata_completed - nsecs_start,
			 &nvmev_vdev->isp_metadata_nsecs);
	atomic64_add(nsecs_latest - nsecs_metadata_completed,
			 &nvmev_vdev->isp_vector_nsecs);
	atomic64_add(nsecs_latest - nsecs_start,
			 &nvmev_vdev->isp_total_nsecs);



	ret->nsecs_target = nsecs_latest;
	ret->status = NVME_SC_SUCCESS;
	return true;
}



static int last_ch = -1;
static int last_lun = 0;

static bool conv_baseline(struct nvmev_ns *ns, struct nvmev_request *req, struct nvmev_result *ret) {
	
	struct nvme_command *cmd = req->cmd;

	// 읽어야 할 flash page 수
	__u32 cdw12 = cmd->common.cdw10[2];

	struct conv_ftl *conv_ftls = (struct conv_ftl *)ns->ftls;
	struct conv_ftl *conv_ftl = &conv_ftls[0];
	/* spp are shared by all instances*/
	struct ssdparams *spp = &conv_ftl->ssd->sp;

	uint64_t nsecs_start = req->nsecs_start;
	uint64_t nsecs_completed, nsecs_latest = nsecs_start;
	uint32_t xfer_size, i;
	
	struct ppa ppa;
	struct nand_cmd srd = {
		.type = USER_IO,
		.cmd = NAND_BASELINE,
		.stime = nsecs_start,
		.interleave_pci_dma = true,
	};

	NVMEV_ASSERT(conv_ftls);

	int flash_pages_to_read = cdw12;
	srd.stime += spp->fw_rd_lat;

	srd.xfer_size = 16*1024; // 16KB. 1 Flash page size;


	ppa.ppa = 0;

	for (i = 0; i < flash_pages_to_read; i++) {
		int ch = last_ch;
		int lun = last_lun;

		// channel / lun 분배: round-robin

		ch = last_ch + 1;
		if (ch == spp->nchs) {
			ch = 0;
			lun = last_lun + 1;
			if (lun == spp->luns_per_ch) {
				lun = 0;
			}
		} else {
			lun = last_lun;
		}

		ppa.g.ch = ch;
		ppa.g.lun = lun; 

		srd.ppa = &ppa; 
		srd.flash_pages = 1;


		nsecs_completed = ssd_advance_nand(conv_ftl->ssd, &srd);
		nsecs_latest = max(nsecs_completed, nsecs_latest);

		last_ch = ch;
		last_lun = lun;
	}

	ret->nsecs_target = nsecs_latest;
	ret->status = NVME_SC_SUCCESS;
	return true;
}


bool conv_proc_nvme_io_cmd(struct nvmev_ns *ns, struct nvmev_request *req, struct nvmev_result *ret)
{
	struct nvme_command *cmd = req->cmd;

	NVMEV_ASSERT(ns->csi == NVME_CSI_NVM);

	switch (cmd->common.opcode) {
	case nvme_cmd_write:
		if (!conv_write(ns, req, ret))
			return false;
		break;
	case nvme_cmd_read:
		if (!conv_read(ns, req, ret))
			return false;
		break;
	case nvme_cmd_flush:
		conv_flush(ns, req, ret);
		break;
	case 0xF1:
		if(!conv_ifp(ns, req, ret))
			return false;
		break;
	case 0xF2:
		if(!conv_baseline(ns, req, ret))
			return false;
		break;
	case 0xF3:
		if(!conv_isp(ns, req, ret))
			return false;
		break;
	case 0XF4:
		if(!conv_ifp_ideal(ns, req, ret))
			return false;
		break;
	case 0XF5:
		if(!conv_ifp_reis(ns, req, ret))
			return false;
		break;
	default:
		NVMEV_ERROR("%s: command not implemented: %s (0x%x)\n", __func__,
				nvme_opcode_string(cmd->common.opcode), cmd->common.opcode);
		break;
	}

	return true;
}
