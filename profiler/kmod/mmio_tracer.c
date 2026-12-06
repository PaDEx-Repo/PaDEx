// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/ktime.h>
#include <linux/ptrace.h>
#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <linux/spinlock.h>
#include <linux/slab.h>
#include <linux/wait.h>
#include <linux/poll.h>
#include <linux/uaccess.h>

#define MALI_MODULE_NAME "mali_kbase"

#define DIR_READ  0
#define DIR_WRITE 1

static int enabled = 0;
module_param(enabled, int, 0644);
MODULE_PARM_DESC(enabled, "Enable/disable tracing (0=off, 1=on)");

static int filter_pid = -1;
module_param(filter_pid, int, 0644);
MODULE_PARM_DESC(filter_pid, "Filter by PID (-1=all)");

static int buf_entries = 4194304;
module_param(buf_entries, int, 0444);
MODULE_PARM_DESC(buf_entries, "Ring buffer size in entries (default: 4194304)");


struct mmio_event {
	u64 timestamp_ns;
	u64 value;
	unsigned long caller;
	u32 reg_enum;
	u16 pid;
	u8 direction;
	u8 width;
	char comm[16];
};

static struct mmio_event *ring_buf;
static unsigned int ring_head;
static unsigned int ring_count;
static unsigned int ring_mask;
static DEFINE_SPINLOCK(ring_lock);
static DECLARE_WAIT_QUEUE_HEAD(drain_wq);


#define JS_COMMAND_START          0x01
#define JM_JS0_COMMAND_NEXT_ENUM  103
#define JM_JS_STRIDE              19
#define JM_NUM_JOB_SLOTS          16
#define CSF_DOORBELL_FIRST        255
#define CSF_DOORBELL_LAST         318

#define JOB_COMM_MAX 128

struct job_comm_entry {
	char comm[16];
	u32  count;
};

static struct job_comm_entry job_comms[JOB_COMM_MAX];
static unsigned int job_comm_count;
static DEFINE_SPINLOCK(job_lock);

static inline bool is_jm_job_commit(u32 reg_enum, u64 value)
{
	int slot;

	if (value != JS_COMMAND_START)
		return false;
	if (reg_enum < JM_JS0_COMMAND_NEXT_ENUM)
		return false;
	slot = (reg_enum - JM_JS0_COMMAND_NEXT_ENUM);
	if (slot % JM_JS_STRIDE != 0)
		return false;
	slot /= JM_JS_STRIDE;
	return slot < JM_NUM_JOB_SLOTS;
}

static inline bool is_csf_doorbell(u32 reg_enum)
{
	return reg_enum >= CSF_DOORBELL_FIRST &&
	       reg_enum <= CSF_DOORBELL_LAST;
}

static void job_commit_record(void)
{
	unsigned long flags;
	unsigned int i;
	const char *comm = current->comm;

	spin_lock_irqsave(&job_lock, flags);
	for (i = 0; i < job_comm_count; i++) {
		if (strncmp(job_comms[i].comm, comm, 16) == 0) {
			job_comms[i].count++;
			spin_unlock_irqrestore(&job_lock, flags);
			return;
		}
	}
	if (job_comm_count < JOB_COMM_MAX) {
		strncpy(job_comms[job_comm_count].comm, comm, 15);
		job_comms[job_comm_count].comm[15] = '\0';
		job_comms[job_comm_count].count = 1;
		job_comm_count++;
	}
	spin_unlock_irqrestore(&job_lock, flags);
}

static void ring_push(struct mmio_event *ev)
{
	unsigned long flags;

	spin_lock_irqsave(&ring_lock, flags);
	ring_buf[ring_head & ring_mask] = *ev;
	ring_head++;
	ring_count++;
	spin_unlock_irqrestore(&ring_lock, flags);

	if (waitqueue_active(&drain_wq))
		wake_up_interruptible(&drain_wq);
}



struct stream_reader {
	unsigned int pos;
	bool header_sent;
	char linebuf[512];
	int  linelen;
	int  lineoff;
};

static int drain_open(struct inode *inode, struct file *file)
{
	struct stream_reader *r = kzalloc(sizeof(*r), GFP_KERNEL);

	if (!r)
		return -ENOMEM;

	spin_lock_irq(&ring_lock);
	r->pos = ring_head;
	spin_unlock_irq(&ring_lock);

	file->private_data = r;
	return nonseekable_open(inode, file);
}

static int drain_release(struct inode *inode, struct file *file)
{
	kfree(file->private_data);
	return 0;
}

static ssize_t drain_read(struct file *file, char __user *ubuf,
			    size_t count, loff_t *ppos)
{
	struct stream_reader *r = file->private_data;
	size_t copied = 0;
	int ret = 0;

	while (copied < count) {
		if (r->lineoff < r->linelen) {
			size_t n = min_t(size_t, r->linelen - r->lineoff,
					 count - copied);

			if (copy_to_user(ubuf + copied,
					 r->linebuf + r->lineoff, n))
				return copied ? (ssize_t)copied : -EFAULT;
			r->lineoff += n;
			copied += n;
			continue;
		}

		if (!r->header_sent) {
			r->linelen = scnprintf(r->linebuf, sizeof(r->linebuf),
				"# timestamp_ns pid comm dir width reg_enum value caller\n");
			r->lineoff = 0;
			r->header_sent = true;
			continue;
		}

		{
			unsigned long flags;
			struct mmio_event ev;
			bool has_event = false;

			spin_lock_irqsave(&ring_lock, flags);
			if (ring_head != r->pos) {
				if ((ring_head - r->pos) > (ring_mask + 1))
					r->pos = ring_head - (ring_mask + 1);
				ev = ring_buf[r->pos & ring_mask];
				r->pos++;
				has_event = true;
			}
			spin_unlock_irqrestore(&ring_lock, flags);

			if (has_event) {
				r->linelen = scnprintf(r->linebuf,
					sizeof(r->linebuf),
					"%llu %d %s %c %u %u 0x%llx %pS\n",
					ev.timestamp_ns, ev.pid, ev.comm,
					ev.direction ? 'W' : 'R',
					ev.width, ev.reg_enum, ev.value,
					(void *)ev.caller);
				r->lineoff = 0;
				continue;
			}
		}

		if (copied > 0)
			break;
		if (file->f_flags & O_NONBLOCK) {
			ret = -EAGAIN;
			break;
		}
		ret = wait_event_interruptible(drain_wq,
					       ring_head != r->pos);
		if (ret)
			break;
	}

	return copied > 0 ? (ssize_t)copied : ret;
}

static __poll_t drain_poll(struct file *file, poll_table *wait)
{
	struct stream_reader *r = file->private_data;

	poll_wait(file, &drain_wq, wait);
	if (!r->header_sent || ring_head != r->pos)
		return EPOLLIN | EPOLLRDNORM;
	return 0;
}

static const struct file_operations stream_fops = {
	.owner   = THIS_MODULE,
	.open    = drain_open,
	.read    = drain_read,
	.poll    = drain_poll,
	.release = drain_release,
	.llseek  = no_llseek,
};


static struct dentry *dbgfs_dir;

static int trace_show(struct seq_file *m, void *v)
{
	unsigned int start, count, i;
	unsigned long flags;

	spin_lock_irqsave(&ring_lock, flags);
	if (ring_head <= (ring_mask + 1)) {
		start = 0;
		count = ring_head;
	} else {
		start = ring_head;
		count = ring_mask + 1;
	}
	spin_unlock_irqrestore(&ring_lock, flags);

	seq_printf(m, "# PaDEx MMIO Trace (%u events, %u total)\n", count, ring_count);
	seq_puts(m, "# timestamp_ns pid comm dir width reg_enum value caller\n");

	for (i = 0; i < count; i++) {
		struct mmio_event *ev = &ring_buf[(start + i) & ring_mask];
		seq_printf(m, "%llu %d %s %c %u %u 0x%llx %pS\n",
			   ev->timestamp_ns, ev->pid, ev->comm,
			   ev->direction ? 'W' : 'R',
			   ev->width, ev->reg_enum, ev->value,
			   (void *)ev->caller);
	}

	return 0;
}

static int trace_open(struct inode *inode, struct file *file)
{
	return single_open(file, trace_show, NULL);
}

static const struct file_operations trace_fops = {
	.owner   = THIS_MODULE,
	.open    = trace_open,
	.read    = seq_read,
	.llseek  = seq_lseek,
	.release = single_release,
};

static ssize_t clear_write(struct file *f, const char __user *buf,
			    size_t count, loff_t *ppos)
{
	unsigned long flags;

	spin_lock_irqsave(&ring_lock, flags);
	ring_head = 0;
	ring_count = 0;
	spin_unlock_irqrestore(&ring_lock, flags);

	spin_lock_irqsave(&job_lock, flags);
	job_comm_count = 0;
	memset(job_comms, 0, sizeof(job_comms));
	spin_unlock_irqrestore(&job_lock, flags);

	pr_info("mmio_tracer: buffer and job counters cleared\n");
	return count;
}

static const struct file_operations clear_fops = {
	.owner = THIS_MODULE,
	.write = clear_write,
};

static struct kretprobe rp_read32;
static struct kretprobe rp_read64;
static struct kretprobe rp_read64c;

static int stats_show(struct seq_file *m, void *v)
{
	seq_printf(m, "enabled:     %d\n", enabled);
	seq_printf(m, "filter_pid:  %d\n", filter_pid);
	seq_printf(m, "buf_entries: %u\n", ring_mask + 1);
	seq_printf(m, "events:      %u\n", ring_count);
	seq_printf(m, "head:        %u\n", ring_head);
	seq_printf(m, "r32_missed:  %d\n", rp_read32.nmissed);
	seq_printf(m, "r64_missed:  %d\n", rp_read64.nmissed);
	seq_printf(m, "r64c_missed: %d\n", rp_read64c.nmissed);
	return 0;
}

static int stats_open(struct inode *inode, struct file *file)
{
	return single_open(file, stats_show, NULL);
}

static const struct file_operations stats_fops = {
	.owner   = THIS_MODULE,
	.open    = stats_open,
	.read    = seq_read,
	.llseek  = seq_lseek,
	.release = single_release,
};


static int job_commits_show(struct seq_file *m, void *v)
{
	unsigned long flags;
	unsigned int i, total = 0;

	spin_lock_irqsave(&job_lock, flags);
	seq_puts(m, "# PaDEx Job Commit Counts (per process)\n");
	seq_puts(m, "# comm count\n");
	for (i = 0; i < job_comm_count; i++) {
		seq_printf(m, "%s %u\n",
			   job_comms[i].comm, job_comms[i].count);
		total += job_comms[i].count;
	}
	seq_printf(m, "# total: %u commits from %u processes\n",
		   total, job_comm_count);
	spin_unlock_irqrestore(&job_lock, flags);
	return 0;
}

static int job_commits_open(struct inode *inode, struct file *file)
{
	return single_open(file, job_commits_show, NULL);
}

static ssize_t job_commits_clear_write(struct file *f, const char __user *buf,
					size_t count, loff_t *ppos)
{
	unsigned long flags;

	spin_lock_irqsave(&job_lock, flags);
	job_comm_count = 0;
	memset(job_comms, 0, sizeof(job_comms));
	spin_unlock_irqrestore(&job_lock, flags);

	pr_info("mmio_tracer: job commit counters cleared\n");
	return count;
}

static const struct file_operations job_commits_fops = {
	.owner   = THIS_MODULE,
	.open    = job_commits_open,
	.read    = seq_read,
	.llseek  = seq_lseek,
	.release = single_release,
};

static const struct file_operations job_commits_clear_fops = {
	.owner = THIS_MODULE,
	.write = job_commits_clear_write,
};


struct mmio_read_ctx {
	u32 reg_enum;
	int width;
	unsigned long caller;
};

static inline bool should_trace(void)
{
	if (!enabled)
		return false;
	if (filter_pid >= 0 && current->pid != filter_pid)
		return false;
	return true;
}

static inline void emit_event(int direction, int width, u32 reg_enum,
			       u64 value, unsigned long caller)
{
	struct mmio_event ev = {
		.timestamp_ns = ktime_get_ns(),
		.value = value,
		.caller = caller,
		.reg_enum = reg_enum,
		.pid = (u16)current->pid,
		.direction = direction,
		.width = width,
	};
	strncpy(ev.comm, current->comm, sizeof(ev.comm) - 1);
	ev.comm[sizeof(ev.comm) - 1] = '\0';
	ring_push(&ev);
}


static int read32_entry(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct mmio_read_ctx *ctx;

	if (!should_trace())
		return 1;

	ctx = (struct mmio_read_ctx *)ri->data;
	ctx->reg_enum = (u32)regs->regs[1];
	ctx->width = 32;
	ctx->caller = (unsigned long)regs->regs[30];
	return 0;
}

static int read32_ret(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct mmio_read_ctx *ctx = (struct mmio_read_ctx *)ri->data;

	emit_event(DIR_READ, ctx->width, ctx->reg_enum,
		   (u64)(u32)regs_return_value(regs), ctx->caller);
	return 0;
}

static int read64_entry(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct mmio_read_ctx *ctx;

	if (!should_trace())
		return 1;

	ctx = (struct mmio_read_ctx *)ri->data;
	ctx->reg_enum = (u32)regs->regs[1];
	ctx->width = 64;
	ctx->caller = (unsigned long)regs->regs[30];
	return 0;
}

static int read64_ret(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct mmio_read_ctx *ctx = (struct mmio_read_ctx *)ri->data;

	emit_event(DIR_READ, ctx->width, ctx->reg_enum,
		   (u64)regs_return_value(regs), ctx->caller);
	return 0;
}


static int write32_pre(struct kprobe *p, struct pt_regs *regs)
{
	u32 reg_enum = (u32)regs->regs[1];
	u64 value = (u64)(u32)regs->regs[2];

	if (is_jm_job_commit(reg_enum, value) || is_csf_doorbell(reg_enum))
		job_commit_record();

	if (!should_trace())
		return 0;

	emit_event(DIR_WRITE, 32, reg_enum, value,
		   (unsigned long)regs->regs[30]);
	return 0;
}

static int write64_pre(struct kprobe *p, struct pt_regs *regs)
{
	u32 reg_enum = (u32)regs->regs[1];
	u64 value = regs->regs[2];

	if (is_jm_job_commit(reg_enum, value) || is_csf_doorbell(reg_enum))
		job_commit_record();

	if (!should_trace())
		return 0;

	emit_event(DIR_WRITE, 64, reg_enum, value,
		   (unsigned long)regs->regs[30]);
	return 0;
}


static struct kretprobe rp_read32;
static struct kretprobe rp_read64;
static struct kretprobe rp_read64c;
static struct kprobe kp_write32;
static struct kprobe kp_write64;

static void reinit_probes(void)
{
	memset(&rp_read32, 0, sizeof(rp_read32));
	rp_read32.handler        = read32_ret;
	rp_read32.entry_handler  = read32_entry;
	rp_read32.data_size      = sizeof(struct mmio_read_ctx);
	rp_read32.maxactive      = 64;
	rp_read32.kp.symbol_name = "kbase_reg_read32";

	memset(&rp_read64, 0, sizeof(rp_read64));
	rp_read64.handler        = read64_ret;
	rp_read64.entry_handler  = read64_entry;
	rp_read64.data_size      = sizeof(struct mmio_read_ctx);
	rp_read64.maxactive      = 64;
	rp_read64.kp.symbol_name = "kbase_reg_read64";

	memset(&rp_read64c, 0, sizeof(rp_read64c));
	rp_read64c.handler        = read64_ret;
	rp_read64c.entry_handler  = read64_entry;
	rp_read64c.data_size      = sizeof(struct mmio_read_ctx);
	rp_read64c.maxactive      = 64;
	rp_read64c.kp.symbol_name = "kbase_reg_read64_coherent";

	memset(&kp_write32, 0, sizeof(kp_write32));
	kp_write32.symbol_name = "kbase_reg_write32";
	kp_write32.pre_handler = write32_pre;

	memset(&kp_write64, 0, sizeof(kp_write64));
	kp_write64.symbol_name = "kbase_reg_write64";
	kp_write64.pre_handler = write64_pre;
}


static bool probes_registered;

static int register_probes(bool verbose)
{
	int ret;

	reinit_probes();

	ret = register_kretprobe(&rp_read32);
	if (ret) {
		if (verbose || ret != -ENOENT)
			pr_err("mmio_tracer: kretprobe kbase_reg_read32 failed: %d\n", ret);
		return ret;
	}

	ret = register_kretprobe(&rp_read64);
	if (ret) {
		if (verbose || ret != -ENOENT)
			pr_err("mmio_tracer: kretprobe kbase_reg_read64 failed: %d\n", ret);
		goto undo_r32;
	}

	ret = register_kretprobe(&rp_read64c);
	if (ret) {
		if (verbose || ret != -ENOENT)
			pr_err("mmio_tracer: kretprobe kbase_reg_read64_coherent failed: %d\n", ret);
		goto undo_r64;
	}

	ret = register_kprobe(&kp_write32);
	if (ret) {
		if (verbose || ret != -ENOENT)
			pr_err("mmio_tracer: kprobe kbase_reg_write32 failed: %d\n", ret);
		goto undo_r64c;
	}

	ret = register_kprobe(&kp_write64);
	if (ret) {
		if (verbose || ret != -ENOENT)
			pr_err("mmio_tracer: kprobe kbase_reg_write64 failed: %d\n", ret);
		goto undo_w32;
	}

	probes_registered = true;
	pr_info("mmio_tracer: 5 probes registered on mali_kbase\n");
	return 0;

undo_w32:
	unregister_kprobe(&kp_write32);
undo_r64c:
	unregister_kretprobe(&rp_read64c);
undo_r64:
	unregister_kretprobe(&rp_read64);
undo_r32:
	unregister_kretprobe(&rp_read32);
	return ret;
}

static void unregister_probes(void)
{
	if (!probes_registered)
		return;

	unregister_kprobe(&kp_write64);
	unregister_kprobe(&kp_write32);
	unregister_kretprobe(&rp_read64c);
	unregister_kretprobe(&rp_read64);
	unregister_kretprobe(&rp_read32);
	probes_registered = false;

	pr_info("mmio_tracer: probes unregistered\n");
}


static int mali_module_notify(struct notifier_block *nb,
			      unsigned long action, void *data)
{
	struct module *mod = data;

	if (strcmp(mod->name, MALI_MODULE_NAME) != 0)
		return NOTIFY_DONE;

	switch (action) {
	case MODULE_STATE_COMING:
		pr_info("mmio_tracer: %s loading — registering probes\n",
			MALI_MODULE_NAME);
		if (register_probes(true))
			pr_err("mmio_tracer: failed to register probes during module load\n");
		break;

	case MODULE_STATE_GOING:
		pr_info("mmio_tracer: %s unloading — removing probes\n",
			MALI_MODULE_NAME);
		unregister_probes();
		break;
	}

	return NOTIFY_DONE;
}

static struct notifier_block mali_module_nb = {
	.notifier_call = mali_module_notify,
	.priority = 1,
};


static int __init mmio_tracer_init(void)
{
	unsigned int size;
	int ret;

	size = roundup_pow_of_two(buf_entries);
	ring_mask = size - 1;
	ring_buf = kvmalloc_array(size, sizeof(struct mmio_event), GFP_KERNEL | __GFP_ZERO);
	if (!ring_buf)
		return -ENOMEM;

	dbgfs_dir = debugfs_create_dir("mali_mmio", NULL);
	debugfs_create_file("trace", 0444, dbgfs_dir, NULL, &trace_fops);
	debugfs_create_file("stream", 0444, dbgfs_dir, NULL, &stream_fops);
	debugfs_create_file("clear", 0200, dbgfs_dir, NULL, &clear_fops);
	debugfs_create_file("stats", 0444, dbgfs_dir, NULL, &stats_fops);
	debugfs_create_file("job_commits", 0444, dbgfs_dir, NULL,
			    &job_commits_fops);
	debugfs_create_file("job_commits_clear", 0200, dbgfs_dir, NULL,
			    &job_commits_clear_fops);

	ret = register_module_notifier(&mali_module_nb);
	if (ret) {
		pr_err("mmio_tracer: register_module_notifier failed: %d\n", ret);
		goto fail_notifier;
	}

	ret = register_probes(false);
	if (ret == 0) {
		pr_info("mmio_tracer: %s already loaded — probes active\n",
			MALI_MODULE_NAME);
	} else {
		pr_info("mmio_tracer: %s not loaded yet — waiting for module\n",
			MALI_MODULE_NAME);
	}

	pr_info("mmio_tracer: loaded — buf=%u entries (enabled=%d)\n",
		size, enabled);
	return 0;

fail_notifier:
	debugfs_remove_recursive(dbgfs_dir);
	kvfree(ring_buf);
	return ret;
}

static void __exit mmio_tracer_exit(void)
{
	unregister_module_notifier(&mali_module_nb);
	unregister_probes();
	debugfs_remove_recursive(dbgfs_dir);

	pr_info("mmio_tracer: unloaded (%u events captured, missed: r32=%d r64=%d r64c=%d)\n",
		ring_count, rp_read32.nmissed, rp_read64.nmissed, rp_read64c.nmissed);

	kvfree(ring_buf);
}

module_init(mmio_tracer_init);
module_exit(mmio_tracer_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("PaDEx Project");
MODULE_DESCRIPTION("Non-invasive kprobe-based Mali GPU MMIO register access tracer (JM/CSF)");
