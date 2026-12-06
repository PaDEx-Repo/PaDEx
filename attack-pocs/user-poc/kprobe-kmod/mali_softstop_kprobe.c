// SPDX-License-Identifier: GPL-2.0
#include <linux/atomic.h>
#include <linux/init.h>
#include <linux/kprobes.h>
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/ptrace.h>
#include <linux/sched.h>
#include <linux/types.h>

#define DRV_NAME "mali_softstop_kprobe"

#define JS_COMMAND_SOFT_STOP 0x02
#define JS_COMMAND_SOFT_STOP_0 0x04
#define JS_COMMAND_SOFT_STOP_1 0x06
#define JS_COMMAND_MASK 0x07
#define JS_COMMAND_SW_CAUSES_DISJOINT 0x100

#define BASE_JD_REQ_FS BIT(0)
#define BASE_JD_REQ_CS BIT(1)
#define BASE_JD_REQ_T BIT(2)
#define BASE_JD_REQ_CF BIT(3)
#define BASE_JD_REQ_V BIT(4)
#define BASE_JD_REQ_ONLY_COMPUTE BIT(10)

static bool trace_request = true;
static bool trace_issue = true;
static unsigned int log_every = 1;

module_param(trace_request, bool, 0644);
MODULE_PARM_DESC(trace_request, "Hook kbase_job_slot_softstop_swflags");
module_param(trace_issue, bool, 0644);
MODULE_PARM_DESC(trace_issue, "Hook kbasep_job_slot_soft_or_hard_stop_do_action and report soft-stop actions");
module_param(log_every, uint, 0644);
MODULE_PARM_DESC(log_every, "Log every Nth soft-stop event; 0 only counts");

static atomic64_t request_hits;
static atomic64_t issue_hits;

static bool kp_request_registered;
static bool kp_issue_registered;

static unsigned long argn(const struct pt_regs *regs, unsigned int n)
{
#if defined(CONFIG_ARM64)
	return regs->regs[n];
#elif defined(CONFIG_X86_64)
	switch (n) {
	case 0:
		return regs->di;
	case 1:
		return regs->si;
	case 2:
		return regs->dx;
	case 3:
		return regs->cx;
	case 4:
		return regs->r8;
	case 5:
		return regs->r9;
	default:
		return 0;
	}
#else
	return 0;
#endif
}

static bool should_log(s64 hit)
{
	if (!log_every)
		return false;

	return hit <= 8 || (hit % log_every) == 0;
}

static bool is_soft_stop_action(unsigned long action)
{
	switch (action & JS_COMMAND_MASK) {
	case JS_COMMAND_SOFT_STOP:
	case JS_COMMAND_SOFT_STOP_0:
	case JS_COMMAND_SOFT_STOP_1:
		return true;
	default:
		return false;
	}
}

static const char *soft_stop_action_name(unsigned long action)
{
	switch (action & JS_COMMAND_MASK) {
	case JS_COMMAND_SOFT_STOP:
		return "soft_stop";
	case JS_COMMAND_SOFT_STOP_0:
		return "soft_stop_0";
	case JS_COMMAND_SOFT_STOP_1:
		return "soft_stop_1";
	default:
		return "not_soft_stop";
	}
}

static const char *core_req_hint(unsigned long core_reqs)
{
	if (core_reqs & BASE_JD_REQ_ONLY_COMPUTE)
		return "ONLY_COMPUTE";
	if (core_reqs & BASE_JD_REQ_CS)
		return "CS";
	if (core_reqs & BASE_JD_REQ_T)
		return "T";
	if (core_reqs & BASE_JD_REQ_FS)
		return "FS";
	if (core_reqs & BASE_JD_REQ_CF)
		return "CF";
	if (core_reqs & BASE_JD_REQ_V)
		return "V";
	if (!core_reqs)
		return "DEP";
	return "OTHER";
}

static int request_pre_handler(struct kprobe *p, struct pt_regs *regs)
{
	const s64 hit = atomic64_inc_return(&request_hits);
	const unsigned long kbdev = argn(regs, 0);
	const unsigned long js = argn(regs, 1);
	const unsigned long katom = argn(regs, 2);
	const unsigned long sw_flags = argn(regs, 3);

	(void)p;

	if (should_log(hit)) {
		pr_info(DRV_NAME
			": softstop_request hit=%lld pid=%d comm=%s js=%lu katom=%px kbdev=%px sw_flags=0x%lx%s\n",
			hit, current->pid, current->comm, js, (void *)katom,
			(void *)kbdev, sw_flags,
			(sw_flags & JS_COMMAND_SW_CAUSES_DISJOINT) ? "(sw_disjoint)" : "");
	}

	return 0;
}

static int issue_pre_handler(struct kprobe *p, struct pt_regs *regs)
{
	const unsigned long action = argn(regs, 2);
	const unsigned long core_reqs = argn(regs, 3);
	const unsigned long kbdev = argn(regs, 0);
	const unsigned long js = argn(regs, 1);
	const unsigned long katom = argn(regs, 4);
	s64 hit;

	(void)p;

	if (!is_soft_stop_action(action))
		return 0;

	hit = atomic64_inc_return(&issue_hits);

	if (should_log(hit)) {
		pr_info(DRV_NAME
			": softstop_issue hit=%lld pid=%d comm=%s js=%lu katom=%px kbdev=%px action=0x%lx(%s) core_reqs=0x%lx(%s)\n",
			hit, current->pid, current->comm, js, (void *)katom,
			(void *)kbdev, action,
			soft_stop_action_name(action), core_reqs,
			core_req_hint(core_reqs));
	}

	return 0;
}

static struct kprobe kp_request = {
	.symbol_name = "kbase_job_slot_softstop_swflags",
	.pre_handler = request_pre_handler,
};

static struct kprobe kp_issue = {
	.symbol_name = "kbasep_job_slot_soft_or_hard_stop_do_action",
	.pre_handler = issue_pre_handler,
};

static int register_optional_kprobe(struct kprobe *kp, bool enabled,
				    bool *registered)
{
	int ret;

	if (!enabled) {
		pr_info(DRV_NAME ": check:probe_disabled symbol=%s\n",
			kp->symbol_name);
		return 0;
	}

	ret = register_kprobe(kp);
	if (ret) {
		pr_warn(DRV_NAME ": check:probe_register_failed symbol=%s ret=%d\n",
			kp->symbol_name, ret);
		return ret;
	}

	*registered = true;
	pr_info(DRV_NAME ": check:probe_registered symbol=%s addr=%px\n",
		kp->symbol_name, kp->addr);
	return 1;
}

static void unregister_optional_kprobe(struct kprobe *kp, bool *registered)
{
	if (!*registered)
		return;

	unregister_kprobe(kp);
	*registered = false;
	pr_info(DRV_NAME ": check:probe_unregistered symbol=%s\n",
		kp->symbol_name);
}

static int __init mali_softstop_kprobe_init(void)
{
	int registered = 0;
	int ret;

	pr_info(DRV_NAME
		": check:init_begin trace_request=%d trace_issue=%d log_every=%u\n",
		trace_request, trace_issue, log_every);

	ret = register_optional_kprobe(&kp_request, trace_request,
				       &kp_request_registered);
	if (ret > 0)
		registered += ret;

	ret = register_optional_kprobe(&kp_issue, trace_issue,
				       &kp_issue_registered);
	if (ret > 0)
		registered += ret;

	if (!registered) {
		pr_err(DRV_NAME ": check:init_failed no probes registered\n");
		return -ENOENT;
	}

	pr_info(DRV_NAME ": check:init_done registered=%d\n", registered);
	return 0;
}

static void __exit mali_softstop_kprobe_exit(void)
{
	unregister_optional_kprobe(&kp_issue, &kp_issue_registered);
	unregister_optional_kprobe(&kp_request, &kp_request_registered);

	pr_info(DRV_NAME ": summary requests=%lld issues=%lld\n",
		atomic64_read(&request_hits), atomic64_read(&issue_hits));
	pr_info(DRV_NAME ": check:exit_done\n");
}

module_init(mali_softstop_kprobe_init);
module_exit(mali_softstop_kprobe_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("PaDEx");
MODULE_DESCRIPTION("Mali JM soft-stop kprobe observer");
