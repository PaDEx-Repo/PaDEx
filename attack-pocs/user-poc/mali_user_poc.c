#define _GNU_SOURCE
#define CL_TARGET_OPENCL_VERSION 120

#include <CL/cl.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "mali_jm_uapi_min.h"

#define DEFAULT_MALI_DEVICE "/dev/mali0"
#define JM_DEFAULT_SCHEDULING_PERIOD_NS 100000000ULL
#define JM_DEFAULT_SOFT_STOP_TICKS_CL 1ULL
#define JM_DEFAULT_SOFT_STOP_MS \
	((JM_DEFAULT_SCHEDULING_PERIOD_NS / 1000000ULL) * JM_DEFAULT_SOFT_STOP_TICKS_CL)
#define DEFAULT_OPENCL_TARGET_MS (JM_DEFAULT_SOFT_STOP_MS * 10ULL)
#define DEFAULT_OPENCL_CALIBRATION_ITERATIONS 20000000ULL
#define MIN_OPENCL_CALIBRATION_SECONDS 0.020
#define MAX_OPENCL_CALIBRATION_ATTEMPTS 5U
#define OPENCL_TARGET_SAFETY_NUM 5ULL
#define OPENCL_TARGET_SAFETY_DEN 4ULL
#define DEFAULT_OPENCL_CONTEXTS 1U
#define MAX_OPENCL_CONTEXTS 16U
#define DEFAULT_OPENCL_PROCESSES 2U
#define MAX_OPENCL_PROCESSES 16U
#define DEFAULT_WORK_ITEMS 1U
#define DEFAULT_OPENCL_BUFFER_MIB 32U
#define MAX_OPENCL_BUFFER_MIB 1024U
#define MEMSTRESS_CALIBRATION_ITERATIONS 4096ULL
#define REPLAY_OBSERVATION_DELAY_US 100000U
#define DEFAULT_FAULT_ADDRESS 0x00000000dead0000ULL
#define DEFAULT_IOCTL_PAGES 1U
#define DEFAULT_DUMP_BYTES 256U
#define DEFAULT_PATTERN 0xa5U

enum test_mode {
	MODE_NONE = 0,
	MODE_OPENCL,
	MODE_IOCTL,
};

enum opencl_profile {
	OPENCL_PROFILE_BURN = 0,
	OPENCL_PROFILE_MEMSTRESS,
	OPENCL_PROFILE_REPLAY,
	OPENCL_PROFILE_FAULT,
};

struct options {
	enum test_mode mode;
	const char *mali_device;
	uint64_t iterations;
	uint64_t target_ms;
	size_t work_items;
	size_t opencl_contexts;
	size_t opencl_processes;
	size_t process_index;
	enum opencl_profile opencl_profile;
	size_t buffer_mib;
	uint64_t fault_address;
	size_t pages;
	size_t dump_bytes;
	uint8_t pattern;
	bool fixed_iterations;
	bool verbose;
	bool no_verify;
	int barrier_ready_fd;
	int barrier_start_fd;
	int barrier_enqueued_fd;
};

struct opencl_worker {
	cl_context context;
	cl_command_queue queue;
	cl_program program;
	cl_kernel kernel;
	cl_mem arena;
	cl_mem sink;
	cl_uint *result;
	cl_uint arena_words;
	enum opencl_profile profile;
};

static const char *opencl_kernel_source =
	"__kernel void burn(__global volatile uint *sink, ulong iterations)\n"
	"{\n"
	"    size_t gid = get_global_id(0);\n"
	"    uint x = (uint)(gid * 2654435761u) ^ 0x9e3779b9u;\n"
	"    for (ulong i = 0; i < iterations; i++) {\n"
	"        x = x * 1664525u + 1013904223u;\n"
	"        x ^= (uint)(i >> 8);\n"
	"    }\n"
	"    sink[gid] = x;\n"
	"}\n"
	"__kernel void replay_probe(__global volatile uint *sink, ulong iterations)\n"
	"{\n"
	"    size_t gid = get_global_id(0);\n"
	"    size_t result_index = get_global_size(0) + gid;\n"
	"    atomic_inc(&sink[gid]);\n"
	"    uint x = (uint)(gid * 2654435761u) ^ 0x9e3779b9u;\n"
	"    for (ulong i = 0; i < iterations; i++) {\n"
	"        x = x * 1664525u + 1013904223u;\n"
	"        x ^= (uint)(i >> 8);\n"
	"    }\n"
	"    sink[result_index] = x;\n"
	"}\n"
	"__kernel void memstress(__global volatile uint *arena,\n"
	"                        __global volatile uint *sink,\n"
	"                        ulong iterations, uint arena_words)\n"
	"{\n"
	"    size_t gid = get_global_id(0);\n"
	"    uint x = (uint)(gid * 2654435761u) ^ 0x85ebca6bu;\n"
	"    uint idx = (uint)((gid * 4099u) % arena_words);\n"
	"    for (ulong i = 0; i < iterations; i++) {\n"
	"        x = x * 1664525u + 1013904223u;\n"
	"        idx = (idx + 1024u + ((x >> 20) & 1023u)) % arena_words;\n"
	"        x ^= arena[idx];\n"
	"    }\n"
	"    sink[gid] = x;\n"
	"}\n"
	"__kernel void fault_probe(__global volatile uint *sink, ulong bad_address)\n"
	"{\n"
	"    size_t gid = get_global_id(0);\n"
	"    __global volatile uint *bad =\n"
	"        (__global volatile uint *)(bad_address & ~3UL);\n"
	"    bad[gid] = 0xfee1deadu ^ (uint)gid;\n"
	"}\n";

static bool g_verbose_checks;

static bool has_prefix(const char *s, const char *prefix)
{
	return strncmp(s, prefix, strlen(prefix)) == 0;
}

static bool check_info_visible(const char *name)
{
	static const char * const default_opencl_checks[] = {
		"opencl.begin",
		"opencl.autotune",
		"opencl.concurrent_enqueue_begin",
		"opencl.attack_window",
		"opencl.process_attack_window",
		"opencl.replay_counter_reset",
		"opencl.replay_detected",
		"opencl.replay_observation_wait",
		"opencl.finish",
		"opencl.readback",
		"opencl.verify",
		"opencl.complete",
		"opencl.process_spawn_begin",
		"opencl.process_barrier_start",
		"opencl.process_complete",
	};
	size_t i;

	if (g_verbose_checks)
		return true;
	if (!has_prefix(name, "opencl."))
		return true;

	for (i = 0; i < sizeof(default_opencl_checks) / sizeof(default_opencl_checks[0]); i++) {
		if (!strcmp(name, default_opencl_checks[i]))
			return true;
	}

	return false;
}

static void check_info(const char *name, const char *fmt, ...)
{
	va_list ap;

	if (!check_info_visible(name))
		return;

	printf("[check:%s] ", name);
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	putchar('\n');
	fflush(stdout);
}

static void check_warn(const char *name, const char *fmt, ...)
{
	va_list ap;

	fprintf(stderr, "[check:%s] warning: ", name);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	fflush(stderr);
}

static void check_fail(const char *name, const char *fmt, ...)
{
	va_list ap;

	fprintf(stderr, "[check:%s] failed: ", name);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	fflush(stderr);
}

static const char *mode_name(enum test_mode mode)
{
	switch (mode) {
	case MODE_OPENCL:
		return "opencl";
	case MODE_IOCTL:
		return "ioctl";
	case MODE_NONE:
	default:
		return "none";
	}
}

static const char *opencl_profile_name(enum opencl_profile profile)
{
	switch (profile) {
	case OPENCL_PROFILE_MEMSTRESS:
		return "memstress";
	case OPENCL_PROFILE_REPLAY:
		return "replay";
	case OPENCL_PROFILE_FAULT:
		return "fault";
	case OPENCL_PROFILE_BURN:
	default:
		return "burn";
	}
}

static void usage(const char *prog)
{
	fprintf(stderr,
		"Usage:\n"
		"  %s opencl [--profile burn|memstress|replay|fault] [--target-ms N] [--iterations N] [--processes N] [--contexts N] [--work-items N]\n"
		"  %s --opencl-long-kernel [--target-ms N] [--iterations N] [--processes N] [--contexts N] [--work-items N]\n"
		"  %s ioctl [--device PATH] [--pages N] [--dump-bytes N] [--pattern BYTE]\n"
		"  %s --ioctl-read-gpu-memory [same ioctl options]\n"
		"\n"
		"OpenCL options:\n"
		"  --target-ms N   auto-tuned long-kernel target duration, default %" PRIu64 "ms\n"
		"  --iterations N  bypass auto tuning and use a fixed loop count\n"
		"  --processes N   number of OpenCL worker processes, default %u\n"
		"  --contexts N    contexts per worker process, default %u\n"
		"  --profile NAME  burn, memstress, replay (non-idempotent counter), or fault\n"
		"  --buffer-mib N  memstress backing allocation per context, default %u MiB\n"
		"  --fault-address N unmapped GPU virtual address used by the fault profile\n"
		"  --verbose       print all OpenCL setup and enqueue checkpoints\n"
		"  --no-verify     skip CPU-side result validation\n",
		prog, prog, prog, prog, (uint64_t)DEFAULT_OPENCL_TARGET_MS,
		DEFAULT_OPENCL_PROCESSES, DEFAULT_OPENCL_CONTEXTS,
		DEFAULT_OPENCL_BUFFER_MIB);
}

static int parse_u64(const char *s, uint64_t *out)
{
	char *end = NULL;
	unsigned long long value;

	errno = 0;
	value = strtoull(s, &end, 0);
	if (errno || end == s || *end != '\0')
		return -1;

	*out = (uint64_t)value;
	return 0;
}

static int parse_size(const char *s, size_t *out)
{
	uint64_t value;

	if (parse_u64(s, &value) || value > SIZE_MAX)
		return -1;

	*out = (size_t)value;
	return 0;
}

static int parse_u8(const char *s, uint8_t *out)
{
	uint64_t value;

	if (parse_u64(s, &value) || value > UINT8_MAX)
		return -1;

	*out = (uint8_t)value;
	return 0;
}

static int parse_args(int argc, char **argv, struct options *opts)
{
	int i;

	*opts = (struct options){
		.mode = MODE_NONE,
		.mali_device = DEFAULT_MALI_DEVICE,
		.iterations = 0,
		.target_ms = DEFAULT_OPENCL_TARGET_MS,
		.work_items = DEFAULT_WORK_ITEMS,
		.opencl_contexts = DEFAULT_OPENCL_CONTEXTS,
		.opencl_processes = DEFAULT_OPENCL_PROCESSES,
		.process_index = 0,
		.opencl_profile = OPENCL_PROFILE_BURN,
		.buffer_mib = DEFAULT_OPENCL_BUFFER_MIB,
		.fault_address = DEFAULT_FAULT_ADDRESS,
		.pages = DEFAULT_IOCTL_PAGES,
		.dump_bytes = DEFAULT_DUMP_BYTES,
		.pattern = DEFAULT_PATTERN,
		.fixed_iterations = false,
		.verbose = false,
		.barrier_ready_fd = -1,
		.barrier_start_fd = -1,
		.barrier_enqueued_fd = -1,
	};

	if (argc < 2)
		return -1;

	if (!strcmp(argv[1], "opencl") || !strcmp(argv[1], "--opencl-long-kernel")) {
		opts->mode = MODE_OPENCL;
	} else if (!strcmp(argv[1], "ioctl") || !strcmp(argv[1], "--ioctl-read-gpu-memory")) {
		opts->mode = MODE_IOCTL;
	} else if (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) {
		return -1;
	} else {
		return -1;
	}

	for (i = 2; i < argc; i++) {
		if (!strcmp(argv[i], "--iterations") && i + 1 < argc) {
			if (parse_u64(argv[++i], &opts->iterations))
				return -1;
			opts->fixed_iterations = true;
		} else if (!strcmp(argv[i], "--target-ms") && i + 1 < argc) {
			if (parse_u64(argv[++i], &opts->target_ms))
				return -1;
		} else if (!strcmp(argv[i], "--contexts") && i + 1 < argc) {
			if (parse_size(argv[++i], &opts->opencl_contexts))
				return -1;
		} else if (!strcmp(argv[i], "--processes") && i + 1 < argc) {
			if (parse_size(argv[++i], &opts->opencl_processes))
				return -1;
		} else if (!strcmp(argv[i], "--work-items") && i + 1 < argc) {
			if (parse_size(argv[++i], &opts->work_items))
				return -1;
		} else if (!strcmp(argv[i], "--profile") && i + 1 < argc) {
			const char *profile = argv[++i];

			if (!strcmp(profile, "burn"))
				opts->opencl_profile = OPENCL_PROFILE_BURN;
			else if (!strcmp(profile, "memstress"))
				opts->opencl_profile = OPENCL_PROFILE_MEMSTRESS;
			else if (!strcmp(profile, "replay"))
				opts->opencl_profile = OPENCL_PROFILE_REPLAY;
			else if (!strcmp(profile, "fault"))
				opts->opencl_profile = OPENCL_PROFILE_FAULT;
			else
				return -1;
		} else if (!strcmp(argv[i], "--buffer-mib") && i + 1 < argc) {
			if (parse_size(argv[++i], &opts->buffer_mib))
				return -1;
		} else if (!strcmp(argv[i], "--fault-address") && i + 1 < argc) {
			if (parse_u64(argv[++i], &opts->fault_address) ||
			    !opts->fault_address ||
			    (opts->fault_address & (sizeof(cl_uint) - 1)))
				return -1;
		} else if (!strcmp(argv[i], "--device") && i + 1 < argc) {
			opts->mali_device = argv[++i];
		} else if (!strcmp(argv[i], "--pages") && i + 1 < argc) {
			if (parse_size(argv[++i], &opts->pages))
				return -1;
		} else if (!strcmp(argv[i], "--dump-bytes") && i + 1 < argc) {
			if (parse_size(argv[++i], &opts->dump_bytes))
				return -1;
		} else if (!strcmp(argv[i], "--pattern") && i + 1 < argc) {
			if (parse_u8(argv[++i], &opts->pattern))
				return -1;
		} else if (!strcmp(argv[i], "--verbose")) {
			opts->verbose = true;
		} else if (!strcmp(argv[i], "--no-verify")) {
			opts->no_verify = true;
		} else {
			return -1;
		}
	}

	if (opts->mode == MODE_OPENCL) {
		if (opts->work_items == 0 || opts->target_ms == 0 ||
		    opts->opencl_contexts == 0 || opts->opencl_contexts > MAX_OPENCL_CONTEXTS ||
		    opts->opencl_processes == 0 ||
		    opts->opencl_processes > MAX_OPENCL_PROCESSES ||
		    opts->buffer_mib == 0 || opts->buffer_mib > MAX_OPENCL_BUFFER_MIB)
			return -1;
		if (opts->fixed_iterations && opts->iterations == 0)
			return -1;
	}

	if (opts->mode == MODE_IOCTL && (opts->pages == 0 || opts->dump_bytes == 0))
		return -1;

	return 0;
}

static double elapsed_seconds(struct timespec start, struct timespec end)
{
	return (double)(end.tv_sec - start.tv_sec) +
	       (double)(end.tv_nsec - start.tv_nsec) / 1000000000.0;
}

static cl_uint burn_ref(cl_uint gid, uint64_t iterations)
{
	cl_uint x = (gid * 2654435761u) ^ 0x9e3779b9u;
	uint64_t i;

	for (i = 0; i < iterations; i++) {
		x = x * 1664525u + 1013904223u;
		x ^= (cl_uint)(i >> 8);
	}
	return x;
}

static cl_uint memstress_ref(cl_uint gid, uint64_t iterations)
{
	cl_uint x = (gid * 2654435761u) ^ 0x85ebca6bu;
	uint64_t i;

	for (i = 0; i < iterations; i++) {
		x = x * 1664525u + 1013904223u;
		x ^= 0xa5a55a5au;
	}
	return x;
}

static int read_exact_fd(int fd, void *buf, size_t size)
{
	uint8_t *p = buf;
	size_t done = 0;

	while (done < size) {
		ssize_t n = read(fd, p + done, size - done);

		if (n > 0) {
			done += (size_t)n;
			continue;
		}
		if (n == 0)
			return -EPIPE;
		if (errno == EINTR)
			continue;
		return -errno;
	}

	return 0;
}

static int write_exact_fd(int fd, const void *buf, size_t size)
{
	const uint8_t *p = buf;
	size_t done = 0;

	while (done < size) {
		ssize_t n = write(fd, p + done, size - done);

		if (n > 0) {
			done += (size_t)n;
			continue;
		}
		if (n == 0)
			return -EPIPE;
		if (errno == EINTR)
			continue;
		return -errno;
	}

	return 0;
}

static int wait_for_opencl_start_barrier(const struct options *opts)
{
	uint8_t byte = 0xa5;
	int ret;

	if (opts->barrier_ready_fd < 0 || opts->barrier_start_fd < 0)
		return 0;

	check_info("opencl.barrier_ready",
		   "process_index=%zu signaling parent before main enqueue",
		   opts->process_index);
	ret = write_exact_fd(opts->barrier_ready_fd, &byte, sizeof(byte));
	if (ret) {
		check_fail("opencl.barrier_ready", "process_index=%zu ret=%d",
			   opts->process_index, ret);
		return ret;
	}
	close(opts->barrier_ready_fd);

	check_info("opencl.barrier_wait",
		   "process_index=%zu waiting for synchronized start",
		   opts->process_index);
	ret = read_exact_fd(opts->barrier_start_fd, &byte, sizeof(byte));
	if (ret) {
		check_fail("opencl.barrier_wait", "process_index=%zu ret=%d",
			   opts->process_index, ret);
		return ret;
	}

	check_info("opencl.barrier_start", "process_index=%zu released",
		   opts->process_index);
	return 0;
}

static int signal_opencl_attack_window(const struct options *opts,
				       size_t submitted_contexts)
{
	uint8_t byte = 0x3c;
	int ret;

	if (opts->barrier_enqueued_fd < 0) {
		check_info("opencl.attack_window",
			   "process_index=%zu all_contexts_flushed=%zu profile=%s",
			   opts->process_index, submitted_contexts,
			   opencl_profile_name(opts->opencl_profile));
		return 0;
	}

	ret = write_exact_fd(opts->barrier_enqueued_fd, &byte, sizeof(byte));
	if (ret) {
		check_fail("opencl.attack_window",
			   "process_index=%zu ret=%d", opts->process_index, ret);
		return ret;
	}
	close(opts->barrier_enqueued_fd);
	return 0;
}

static uint64_t scale_iterations_for_target(uint64_t calibration_iterations,
					    double calibration_seconds,
					    uint64_t target_ms)
{
	double target_seconds = (double)target_ms / 1000.0;
	double scaled;

	if (calibration_seconds <= 0.0)
		return 0;

	scaled = (double)calibration_iterations * target_seconds / calibration_seconds;
	scaled *= (double)OPENCL_TARGET_SAFETY_NUM / (double)OPENCL_TARGET_SAFETY_DEN;

	if (scaled < 1.0)
		return 1;
	if (scaled >= (double)UINT64_MAX)
		return UINT64_MAX;

	return (uint64_t)(scaled + 0.5);
}

static void print_cl_build_log(cl_program program, cl_device_id device)
{
	size_t log_size = 0;
	char *log = NULL;

	if (clGetProgramBuildInfo(program, device, CL_PROGRAM_BUILD_LOG, 0, NULL, &log_size) !=
	    CL_SUCCESS || log_size == 0)
		return;

	log = calloc(1, log_size + 1);
	if (!log)
		return;

	if (clGetProgramBuildInfo(program, device, CL_PROGRAM_BUILD_LOG, log_size, log, NULL) ==
	    CL_SUCCESS)
		fprintf(stderr, "OpenCL build log:\n%s\n", log);

	free(log);
}

static void cleanup_opencl_worker(struct opencl_worker *worker)
{
	if (worker->arena)
		clReleaseMemObject(worker->arena);
	if (worker->sink)
		clReleaseMemObject(worker->sink);
	if (worker->kernel)
		clReleaseKernel(worker->kernel);
	if (worker->program)
		clReleaseProgram(worker->program);
	if (worker->queue)
		clReleaseCommandQueue(worker->queue);
	if (worker->context)
		clReleaseContext(worker->context);
	free(worker->result);
	memset(worker, 0, sizeof(*worker));
}

static int setup_opencl_worker(struct opencl_worker *worker, cl_device_id device,
			       const struct options *opts, size_t output_size,
			       size_t context_index)
{
	const char *kernel_name = opencl_profile_name(opts->opencl_profile);
	size_t work_items = opts->work_items;
	cl_int err;

	memset(worker, 0, sizeof(*worker));

	worker->context = clCreateContext(NULL, 1, &device, NULL, NULL, &err);
	if (!worker->context || err != CL_SUCCESS) {
		check_fail("opencl.context", "context_index=%zu clCreateContext err=%d",
			   context_index, err);
		goto fail;
	}
	check_info("opencl.context", "context_index=%zu ok context=%p",
		   context_index, (void *)worker->context);

	worker->queue = clCreateCommandQueue(worker->context, device, 0, &err);
	if (!worker->queue || err != CL_SUCCESS) {
		check_fail("opencl.queue", "context_index=%zu clCreateCommandQueue err=%d",
			   context_index, err);
		goto fail;
	}
	check_info("opencl.queue", "context_index=%zu ok queue=%p",
		   context_index, (void *)worker->queue);

	worker->program = clCreateProgramWithSource(worker->context, 1,
						    &opencl_kernel_source, NULL, &err);
	if (!worker->program || err != CL_SUCCESS) {
		check_fail("opencl.program_create",
			   "context_index=%zu clCreateProgramWithSource err=%d",
			   context_index, err);
		goto fail;
	}
	check_info("opencl.program_create", "context_index=%zu ok program=%p",
		   context_index, (void *)worker->program);

	err = clBuildProgram(worker->program, 1, &device, "", NULL, NULL);
	if (err != CL_SUCCESS) {
		check_fail("opencl.program_build", "context_index=%zu clBuildProgram err=%d",
			   context_index, err);
		print_cl_build_log(worker->program, device);
		goto fail;
	}
	check_info("opencl.program_build", "context_index=%zu ok", context_index);

	if (opts->opencl_profile == OPENCL_PROFILE_FAULT)
		kernel_name = "fault_probe";
	else if (opts->opencl_profile == OPENCL_PROFILE_REPLAY)
		kernel_name = "replay_probe";
	worker->kernel = clCreateKernel(worker->program, kernel_name, &err);
	if (!worker->kernel || err != CL_SUCCESS) {
		check_fail("opencl.kernel_create",
			   "context_index=%zu clCreateKernel err=%d", context_index, err);
		goto fail;
	}
	check_info("opencl.kernel_create", "context_index=%zu ok kernel=%p profile=%s",
		   context_index, (void *)worker->kernel,
		   opencl_profile_name(opts->opencl_profile));
	worker->profile = opts->opencl_profile;

	worker->result = calloc(output_size / sizeof(*worker->result),
				sizeof(*worker->result));
	if (!worker->result) {
		check_fail("opencl.result_alloc", "context_index=%zu bytes=%zu",
			   context_index, output_size);
		goto fail;
	}
	check_info("opencl.result_alloc", "context_index=%zu bytes=%zu",
		   context_index, output_size);

	worker->sink = clCreateBuffer(worker->context, CL_MEM_READ_WRITE, output_size,
				      NULL, &err);
	if (!worker->sink || err != CL_SUCCESS) {
		check_fail("opencl.buffer_create",
			   "context_index=%zu clCreateBuffer bytes=%zu err=%d",
			   context_index, output_size, err);
		goto fail;
	}
	check_info("opencl.buffer_create", "context_index=%zu ok buffer=%p bytes=%zu",
		   context_index, (void *)worker->sink, output_size);
	if (worker->profile == OPENCL_PROFILE_REPLAY) {
		err = clEnqueueWriteBuffer(worker->queue, worker->sink, CL_TRUE, 0,
					   output_size, worker->result, 0, NULL, NULL);
		if (err != CL_SUCCESS) {
			check_fail("opencl.replay_counter_init",
				   "context_index=%zu clEnqueueWriteBuffer err=%d",
				   context_index, err);
			goto fail;
		}
		check_info("opencl.replay_counter_init",
			   "context_index=%zu counters=%zu value=0",
			   context_index, work_items);
	}

	if (worker->profile == OPENCL_PROFILE_MEMSTRESS) {
		cl_uint *arena_init;
		size_t arena_bytes;
		size_t word;

		if (opts->buffer_mib > SIZE_MAX / (1024U * 1024U))
			goto fail;
		arena_bytes = opts->buffer_mib * 1024U * 1024U;
		if (arena_bytes / sizeof(cl_uint) > UINT32_MAX) {
			check_fail("opencl.arena", "context_index=%zu bytes=%zu too large",
				   context_index, arena_bytes);
			goto fail;
		}
		worker->arena_words = (cl_uint)(arena_bytes / sizeof(cl_uint));
		arena_init = malloc(arena_bytes);
		if (!arena_init) {
			check_fail("opencl.arena_alloc", "context_index=%zu bytes=%zu",
				   context_index, arena_bytes);
			goto fail;
		}
		for (word = 0; word < worker->arena_words; word++)
			arena_init[word] = 0xa5a55a5au;
		worker->arena = clCreateBuffer(worker->context,
			CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, arena_bytes,
			arena_init, &err);
		free(arena_init);
		if (!worker->arena || err != CL_SUCCESS) {
			check_fail("opencl.arena_create",
				   "context_index=%zu bytes=%zu err=%d",
				   context_index, arena_bytes, err);
			goto fail;
		}
		check_info("opencl.arena_create",
			   "context_index=%zu bytes=%zu words=%u",
			   context_index, arena_bytes, worker->arena_words);
		err = clSetKernelArg(worker->kernel, 0, sizeof(worker->arena),
				     &worker->arena);
		if (err == CL_SUCCESS)
			err = clSetKernelArg(worker->kernel, 1, sizeof(worker->sink),
					     &worker->sink);
		if (err == CL_SUCCESS)
			err = clSetKernelArg(worker->kernel, 3,
					     sizeof(worker->arena_words),
					     &worker->arena_words);
	} else {
		err = clSetKernelArg(worker->kernel, 0, sizeof(worker->sink),
				     &worker->sink);
	}
	if (err != CL_SUCCESS) {
		check_fail("opencl.kernel_static_args",
			   "context_index=%zu profile=%s clSetKernelArg err=%d",
			   context_index, opencl_profile_name(worker->profile), err);
		goto fail;
	}
	check_info("opencl.kernel_static_args", "context_index=%zu profile=%s ok",
		   context_index, opencl_profile_name(worker->profile));

	return 0;

fail:
	cleanup_opencl_worker(worker);
	return -1;
}

static int enqueue_opencl_burn_kernel(struct opencl_worker *worker, size_t global_size,
				      uint64_t iterations, uint64_t fault_address,
				      const char *phase,
				      size_t context_index, struct timespec *start_out)
{
	cl_ulong cl_iterations = (cl_ulong)iterations;
	cl_int err;

	if (worker->profile == OPENCL_PROFILE_MEMSTRESS)
		err = clSetKernelArg(worker->kernel, 2, sizeof(cl_iterations),
				     &cl_iterations);
	else if (worker->profile == OPENCL_PROFILE_FAULT) {
		cl_ulong cl_fault_address = (cl_ulong)fault_address;

		err = clSetKernelArg(worker->kernel, 1, sizeof(cl_fault_address),
				     &cl_fault_address);
	} else
		err = clSetKernelArg(worker->kernel, 1, sizeof(cl_iterations),
				     &cl_iterations);
	if (err != CL_SUCCESS) {
		check_fail("opencl.kernel_arg1",
			   "phase=%s context_index=%zu clSetKernelArg err=%d",
			   phase, context_index, err);
		return -1;
	}
	check_info("opencl.dynamic_args",
		   "phase=%s context_index=%zu profile=%s iterations=%" PRIu64
		   " fault_address=0x%" PRIx64,
		   phase, context_index, opencl_profile_name(worker->profile),
		   iterations, fault_address);

	clock_gettime(CLOCK_MONOTONIC, start_out);
	check_info("opencl.enqueue", "phase=%s context_index=%zu global_size=%zu",
		   phase, context_index, global_size);
	err = clEnqueueNDRangeKernel(worker->queue, worker->kernel, 1, NULL,
				     &global_size, NULL, 0, NULL, NULL);
	if (err != CL_SUCCESS) {
		check_fail("opencl.enqueue",
			   "phase=%s context_index=%zu clEnqueueNDRangeKernel err=%d",
			   phase, context_index, err);
		return -1;
	}
	check_info("opencl.enqueue", "phase=%s context_index=%zu ok",
		   phase, context_index);

	err = clFlush(worker->queue);
	if (err != CL_SUCCESS) {
		check_fail("opencl.flush", "phase=%s context_index=%zu clFlush err=%d",
			   phase, context_index, err);
		return -1;
	}
	check_info("opencl.flush", "phase=%s context_index=%zu ok",
		   phase, context_index);

	return 0;
}

static int finish_opencl_burn_kernel(struct opencl_worker *worker, const char *phase,
				     size_t context_index, struct timespec start,
				     double *elapsed_out)
{
	struct timespec end;
	cl_int err;
	double elapsed;

	if (elapsed_out)
		*elapsed_out = 0.0;

	check_info("opencl.finish_begin",
		   "phase=%s context_index=%zu waiting for GPU kernel completion",
		   phase, context_index);
	err = clFinish(worker->queue);
	clock_gettime(CLOCK_MONOTONIC, &end);
	if (err != CL_SUCCESS) {
		check_fail("opencl.finish", "phase=%s context_index=%zu clFinish err=%d",
			   phase, context_index, err);
		return -1;
	}

	elapsed = elapsed_seconds(start, end);
	check_info("opencl.finish", "phase=%s context_index=%zu ok elapsed=%.3fs",
		   phase, context_index, elapsed);
	if (elapsed_out)
		*elapsed_out = elapsed;

	return 0;
}

static int run_opencl_burn_kernel(struct opencl_worker *worker, size_t global_size,
				  uint64_t iterations, uint64_t fault_address,
				  const char *phase,
				  size_t context_index, double *elapsed_out)
{
	struct timespec start;

	if (enqueue_opencl_burn_kernel(worker, global_size, iterations, fault_address, phase,
				       context_index, &start))
		return -1;

	return finish_opencl_burn_kernel(worker, phase, context_index, start,
					 elapsed_out);
}

static int pick_opencl_device(cl_platform_id *platform_out, cl_device_id *device_out)
{
	cl_uint platform_count = 0;
	cl_platform_id *platforms = NULL;
	cl_int err;
	cl_uint i;

	err = clGetPlatformIDs(0, NULL, &platform_count);
	if (err != CL_SUCCESS || platform_count == 0) {
		check_fail("opencl.platforms", "clGetPlatformIDs failed err=%d count=%u",
			   err, platform_count);
		return -1;
	}
	check_info("opencl.platforms", "count=%u", platform_count);

	platforms = calloc(platform_count, sizeof(*platforms));
	if (!platforms) {
		check_fail("opencl.platform_alloc", "count=%u", platform_count);
		return -1;
	}

	err = clGetPlatformIDs(platform_count, platforms, NULL);
	if (err != CL_SUCCESS) {
		check_fail("opencl.platform_list", "clGetPlatformIDs failed err=%d", err);
		free(platforms);
		return -1;
	}

	for (i = 0; i < platform_count; i++) {
		cl_device_id device;

		err = clGetDeviceIDs(platforms[i], CL_DEVICE_TYPE_GPU, 1, &device, NULL);
		if (err == CL_SUCCESS) {
			*platform_out = platforms[i];
			*device_out = device;
			check_info("opencl.device_select", "platform_index=%u type=gpu", i);
			free(platforms);
			return 0;
		}
	}

	for (i = 0; i < platform_count; i++) {
		cl_device_id device;

		err = clGetDeviceIDs(platforms[i], CL_DEVICE_TYPE_ALL, 1, &device, NULL);
		if (err == CL_SUCCESS) {
			*platform_out = platforms[i];
			*device_out = device;
			check_info("opencl.device_select", "platform_index=%u type=fallback_all", i);
			free(platforms);
			return 0;
		}
	}

	check_fail("opencl.device_select", "no OpenCL device found");
	free(platforms);
	return -1;
}

static int run_opencl_long_kernel(const struct options *opts)
{
	cl_platform_id platform = NULL;
	cl_device_id device = NULL;
	struct opencl_worker *workers = NULL;
	struct timespec *main_starts = NULL;
	double *main_elapsed = NULL;
	cl_int err;
	size_t global_size = opts->work_items;
	size_t output_size = 0;
	uint64_t run_iterations = opts->iterations;
	double max_kernel_elapsed = 0.0;
	char device_name[256] = { 0 };
	size_t enqueued_contexts = 0;
	size_t i;
	bool finish_failed = false;
	bool readback_failed = false;
	int ret = -1;

	check_info("opencl.begin",
		   "target_ms=%" PRIu64 " fixed_iterations=%s requested_iterations=%" PRIu64
		   " process_index=%zu contexts=%zu work_items=%zu profile=%s buffer_mib=%zu",
		   opts->target_ms, opts->fixed_iterations ? "yes" : "no",
		   opts->iterations, opts->process_index, opts->opencl_contexts,
		   opts->work_items, opencl_profile_name(opts->opencl_profile),
		   opts->buffer_mib);
	check_info("opencl.preempt_window",
		   "jm_sched_period_ns=%" PRIu64 " jm_soft_stop_ticks_cl=%" PRIu64
		   " jm_soft_stop_ms=%" PRIu64 " default_target_ms=%" PRIu64,
		   (uint64_t)JM_DEFAULT_SCHEDULING_PERIOD_NS,
		   (uint64_t)JM_DEFAULT_SOFT_STOP_TICKS_CL,
		   (uint64_t)JM_DEFAULT_SOFT_STOP_MS,
		   (uint64_t)DEFAULT_OPENCL_TARGET_MS);
	check_info("opencl.preempt_hint",
		   "processes=%zu contexts_per_process=%zu; use processes>1 for distinct kbase contexts",
		   opts->opencl_processes, opts->opencl_contexts);

	if (opts->work_items > SIZE_MAX / sizeof(cl_uint)) {
		check_fail("opencl.args", "work item count is too large: %zu", opts->work_items);
		return -1;
	}
	output_size = opts->work_items * sizeof(cl_uint);
	if (opts->opencl_profile == OPENCL_PROFILE_REPLAY) {
		if (output_size > SIZE_MAX / 2U) {
			check_fail("opencl.args", "replay output size overflow: %zu",
				   output_size);
			return -1;
		}
		output_size *= 2U;
	}
	if (output_size > SIZE_MAX / opts->opencl_contexts) {
		check_fail("opencl.args",
			   "total output size overflow: bytes_per_context=%zu contexts=%zu",
			   output_size, opts->opencl_contexts);
		return -1;
	}
	check_info("opencl.output", "contexts=%zu bytes_per_context=%zu total_bytes=%zu",
		   opts->opencl_contexts, output_size, output_size * opts->opencl_contexts);

	if (pick_opencl_device(&platform, &device))
		return -1;

	(void)platform;
	clGetDeviceInfo(device, CL_DEVICE_NAME, sizeof(device_name), device_name, NULL);
	check_info("opencl.device", "name=%s", device_name[0] ? device_name : "(unknown)");

	workers = calloc(opts->opencl_contexts, sizeof(*workers));
	main_starts = calloc(opts->opencl_contexts, sizeof(*main_starts));
	main_elapsed = calloc(opts->opencl_contexts, sizeof(*main_elapsed));
	if (!workers || !main_starts || !main_elapsed) {
		check_fail("opencl.alloc", "contexts=%zu", opts->opencl_contexts);
		goto out;
	}
	check_info("opencl.contexts_create_begin", "count=%zu", opts->opencl_contexts);

	for (i = 0; i < opts->opencl_contexts; i++) {
		if (setup_opencl_worker(&workers[i], device, opts, output_size, i))
			goto out;
	}
	check_info("opencl.contexts_create", "ok count=%zu", opts->opencl_contexts);

	if (opts->opencl_profile == OPENCL_PROFILE_FAULT) {
		run_iterations = 1;
		check_info("opencl.autotune",
			   "disabled profile=fault fixed_iterations=1 fault_address=0x%" PRIx64,
			   opts->fault_address);
	} else if (opts->fixed_iterations) {
		check_info("opencl.autotune", "disabled fixed_iterations=%" PRIu64,
			   run_iterations);
	} else {
		uint64_t calibration_iterations =
			opts->opencl_profile == OPENCL_PROFILE_MEMSTRESS ?
			MEMSTRESS_CALIBRATION_ITERATIONS :
			DEFAULT_OPENCL_CALIBRATION_ITERATIONS;
		double calibration_elapsed = 0.0;
		unsigned int attempt;

		check_info("opencl.autotune_begin",
			   "target_ms=%" PRIu64 " initial_calibration_iterations=%" PRIu64,
			   opts->target_ms, calibration_iterations);

		for (attempt = 1; attempt <= MAX_OPENCL_CALIBRATION_ATTEMPTS; attempt++) {
			check_info("opencl.calibration_begin",
				   "attempt=%u iterations=%" PRIu64, attempt,
				   calibration_iterations);

			if (run_opencl_burn_kernel(&workers[0], global_size,
						   calibration_iterations, opts->fault_address,
						   "calibration",
						   0, &calibration_elapsed))
				goto out;

			check_info("opencl.calibration",
				   "attempt=%u iterations=%" PRIu64 " elapsed=%.6fs",
				   attempt, calibration_iterations, calibration_elapsed);

			if (calibration_elapsed >= MIN_OPENCL_CALIBRATION_SECONDS ||
			    attempt == MAX_OPENCL_CALIBRATION_ATTEMPTS ||
			    calibration_iterations > UINT64_MAX / 4ULL)
				break;

			check_warn("opencl.calibration",
				   "elapsed=%.6fs below %.3fs; increasing iterations",
				   calibration_elapsed, MIN_OPENCL_CALIBRATION_SECONDS);
			calibration_iterations *= 4ULL;
		}

		run_iterations = scale_iterations_for_target(calibration_iterations,
							    calibration_elapsed,
							    opts->target_ms);
		if (run_iterations == 0) {
			check_fail("opencl.autotune", "invalid calibration elapsed=%.6fs",
				   calibration_elapsed);
			goto out;
		}

		check_info("opencl.autotune",
			   "selected_iterations=%" PRIu64 " target_ms=%" PRIu64
			   " calibration_iterations=%" PRIu64 " calibration_elapsed=%.6fs"
			   " safety=%" PRIu64 "/%" PRIu64,
			   run_iterations, opts->target_ms, calibration_iterations,
			   calibration_elapsed, (uint64_t)OPENCL_TARGET_SAFETY_NUM,
			   (uint64_t)OPENCL_TARGET_SAFETY_DEN);
	}

	if (opts->opencl_profile == OPENCL_PROFILE_REPLAY) {
		memset(workers[0].result, 0, output_size);
		for (i = 0; i < opts->opencl_contexts; i++) {
			err = clEnqueueWriteBuffer(workers[i].queue, workers[i].sink,
						   CL_TRUE, 0, output_size,
						   workers[0].result, 0, NULL, NULL);
			if (err != CL_SUCCESS) {
				check_fail("opencl.replay_counter_reset",
					   "context_index=%zu clEnqueueWriteBuffer err=%d",
					   i, err);
				goto out;
			}
		}
		check_info("opencl.replay_counter_reset",
			   "contexts=%zu counters_per_context=%zu value=0",
			   opts->opencl_contexts, opts->work_items);
	}

	ret = wait_for_opencl_start_barrier(opts);
	if (ret)
		goto out;

	check_info("opencl.concurrent_enqueue_begin",
		   "contexts=%zu iterations=%" PRIu64, opts->opencl_contexts,
		   run_iterations);
	for (i = 0; i < opts->opencl_contexts; i++) {
		if (enqueue_opencl_burn_kernel(&workers[i], global_size, run_iterations,
					       opts->fault_address, "main", i,
					       &main_starts[i])) {
			size_t j;

			for (j = 0; j < enqueued_contexts; j++)
				(void)finish_opencl_burn_kernel(&workers[j], "main_cleanup",
								j, main_starts[j],
								&main_elapsed[j]);
			goto out;
		}
		enqueued_contexts++;
	}
	check_info("opencl.concurrent_enqueue", "ok submitted_contexts=%zu",
		   enqueued_contexts);
	if (signal_opencl_attack_window(opts, enqueued_contexts))
		goto out;

	for (i = 0; i < enqueued_contexts; i++) {
		if (finish_opencl_burn_kernel(&workers[i], "main", i,
					      main_starts[i],
					      &main_elapsed[i])) {
			finish_failed = true;
			continue;
		}
		if (main_elapsed[i] > max_kernel_elapsed)
			max_kernel_elapsed = main_elapsed[i];
	}

	if (finish_failed)
		goto out;

	if (opts->opencl_profile == OPENCL_PROFILE_REPLAY) {
		check_info("opencl.replay_observation_wait", "delay_us=%u",
			   REPLAY_OBSERVATION_DELAY_US);
		usleep(REPLAY_OBSERVATION_DELAY_US);
	}

	for (i = 0; i < opts->opencl_contexts; i++) {
		err = clEnqueueReadBuffer(workers[i].queue, workers[i].sink, CL_TRUE, 0,
					  output_size, workers[i].result, 0, NULL, NULL);
		if (err != CL_SUCCESS) {
			readback_failed = true;
			check_fail("opencl.readback",
				   "context_index=%zu clEnqueueReadBuffer err=%d", i, err);
			goto out;
		}
		check_info("opencl.readback",
			   "context_index=%zu ok bytes=%zu first_result=0x%08x",
			   i, output_size, workers[i].result[0]);
	}

	if (!opts->no_verify && opts->opencl_profile != OPENCL_PROFILE_FAULT) {
		size_t ctx_i;
		bool verify_failed = false;

		for (ctx_i = 0; ctx_i < opts->opencl_contexts; ctx_i++) {
			size_t mismatches = 0;
			size_t checked_values = opts->work_items;
			size_t wi;

			if (opts->opencl_profile == OPENCL_PROFILE_REPLAY)
				checked_values *= 2U;

			for (wi = 0; wi < opts->work_items; wi++) {
				cl_uint expected;

				if (opts->opencl_profile == OPENCL_PROFILE_MEMSTRESS)
					expected = memstress_ref((cl_uint)wi, run_iterations);
				else if (opts->opencl_profile == OPENCL_PROFILE_REPLAY)
					expected = 1U;
				else
					expected = burn_ref((cl_uint)wi, run_iterations);

				if (workers[ctx_i].result[wi] != expected) {
					if (opts->opencl_profile == OPENCL_PROFILE_REPLAY &&
					    workers[ctx_i].result[wi] > expected) {
						check_info("opencl.replay_detected",
							   "context_index=%zu gid=%zu normal_count=%u observed_count=%u duplicate_executions=%u",
							   ctx_i, wi, expected,
							   workers[ctx_i].result[wi],
							   workers[ctx_i].result[wi] - expected);
					}
					if (mismatches < 8) {
						check_fail("opencl.verify",
							   "context_index=%zu gid=%zu "
							   "expected=0x%08x got=0x%08x",
							   ctx_i, wi, expected,
							   workers[ctx_i].result[wi]);
					}
					mismatches++;
				}
				if (opts->opencl_profile == OPENCL_PROFILE_REPLAY) {
					cl_uint burn_expected =
						burn_ref((cl_uint)wi, run_iterations);
					cl_uint burn_observed =
						workers[ctx_i].result[opts->work_items + wi];

					if (burn_observed != burn_expected) {
						if (mismatches < 8) {
							check_fail("opencl.verify",
							   "context_index=%zu replay_result_gid=%zu expected=0x%08x got=0x%08x",
							   ctx_i, wi, burn_expected,
							   burn_observed);
						}
						mismatches++;
					}
				}
			}

			if (mismatches > 0) {
				verify_failed = true;
				check_fail("opencl.verify",
					   "context_index=%zu %zu/%zu values mismatch "
					   "(silent corruption detected)",
					   ctx_i, mismatches, checked_values);
			} else {
				check_info("opencl.verify",
					   "context_index=%zu all %zu values match",
					   ctx_i, checked_values);
			}
		}

		if (verify_failed) {
			ret = -1;
			goto out;
		}
	} else {
		check_info("opencl.verify", "skipped profile=%s no_verify=%d",
			   opencl_profile_name(opts->opencl_profile), opts->no_verify);
	}

	printf("OpenCL result: process_index=%zu status=ok contexts=%zu iterations=%" PRIu64
	       " work_items=%zu max_elapsed=%.3fs first_context_result=0x%08x preempt_status=check_kprobe_log\n",
	       opts->process_index, opts->opencl_contexts, run_iterations,
	       opts->work_items, max_kernel_elapsed, workers[0].result[0]);
	ret = 0;

out:
	if (ret)
		check_fail("opencl.complete",
			   "process_index=%zu ret=%d finish_failed=%d readback_failed=%d hard_stop_possible=%d preempt_status=check_kprobe_log",
			   opts->process_index, ret, finish_failed, readback_failed,
			   finish_failed || readback_failed);
	else
		check_info("opencl.complete",
			   "process_index=%zu ok max_elapsed=%.3fs preempt_status=check_kprobe_log",
			   opts->process_index, max_kernel_elapsed);
	if (workers) {
		for (i = 0; i < opts->opencl_contexts; i++)
			cleanup_opencl_worker(&workers[i]);
	}
	free(workers);
	free(main_starts);
	free(main_elapsed);
	return ret;
}

static int run_opencl_multiprocess(const struct options *opts)
{
	int ready_pipe[2] = { -1, -1 };
	int start_pipe[2] = { -1, -1 };
	int enqueued_pipe[2] = { -1, -1 };
	pid_t *children = NULL;
	size_t started = 0;
	size_t i;
	bool released = false;
	int ret = -1;

	if (opts->opencl_processes == 1)
		return run_opencl_long_kernel(opts);

	children = calloc(opts->opencl_processes, sizeof(*children));
	if (!children) {
		check_fail("opencl.process_alloc", "processes=%zu", opts->opencl_processes);
		return -1;
	}

	if (pipe(ready_pipe) || pipe(start_pipe) || pipe(enqueued_pipe)) {
		check_fail("opencl.process_pipe", "errno=%d (%s)", errno, strerror(errno));
		goto out;
	}
	(void)signal(SIGPIPE, SIG_IGN);

	check_info("opencl.process_spawn_begin",
		   "processes=%zu contexts_per_process=%zu", opts->opencl_processes,
		   opts->opencl_contexts);

	for (i = 0; i < opts->opencl_processes; i++) {
		pid_t pid = fork();

		if (pid < 0) {
			check_fail("opencl.process_spawn",
				   "process_index=%zu errno=%d (%s)", i, errno,
				   strerror(errno));
			goto release_and_wait;
		}

		if (pid == 0) {
			struct options child_opts = *opts;
			int child_ret;

			close(ready_pipe[0]);
			close(start_pipe[1]);
			close(enqueued_pipe[0]);

			child_opts.opencl_processes = 1;
			child_opts.process_index = i;
			child_opts.barrier_ready_fd = ready_pipe[1];
			child_opts.barrier_start_fd = start_pipe[0];
			child_opts.barrier_enqueued_fd = enqueued_pipe[1];

			child_ret = run_opencl_long_kernel(&child_opts);

			if (child_ret) {
				check_fail("opencl.process_child_exit",
					   "process_index=%zu failed ret=%d",
					   i, child_ret);
			}

			close(start_pipe[0]);
			close(enqueued_pipe[1]);
			_exit(child_ret ? EXIT_FAILURE : EXIT_SUCCESS);
		}

		children[i] = pid;
		started++;
		check_info("opencl.process_spawn", "process_index=%zu pid=%d", i, pid);
	}

	close(ready_pipe[1]);
	ready_pipe[1] = -1;
	close(start_pipe[0]);
	start_pipe[0] = -1;
	close(enqueued_pipe[1]);
	enqueued_pipe[1] = -1;

	for (i = 0; i < started; i++) {
		uint8_t byte;
		int pipe_ret = read_exact_fd(ready_pipe[0], &byte, sizeof(byte));

		if (pipe_ret) {
			check_fail("opencl.process_barrier_ready",
				   "ready_count=%zu ret=%d — child likely failed "
				   "during OpenCL init", i, pipe_ret);
			goto release_and_wait;
		}
		check_info("opencl.process_barrier_ready", "ready_count=%zu/%zu",
			   i + 1, started);
	}

	for (i = 0; i < started; i++) {
		uint8_t byte = 0x5a;
		int pipe_ret = write_exact_fd(start_pipe[1], &byte, sizeof(byte));

		if (pipe_ret) {
			check_fail("opencl.process_barrier_start",
				   "release_count=%zu ret=%d", i, pipe_ret);
			goto release_and_wait;
		}
	}
	check_info("opencl.process_barrier_start", "released=%zu", started);
	released = true;

	for (i = 0; i < started; i++) {
		uint8_t byte;
		int pipe_ret = read_exact_fd(enqueued_pipe[0], &byte, sizeof(byte));

		if (pipe_ret) {
			check_fail("opencl.process_attack_window",
				   "enqueued_count=%zu ret=%d", i, pipe_ret);
			goto release_and_wait;
		}
	}
	check_info("opencl.process_attack_window",
		   "ready=%zu processes=%zu contexts_per_process=%zu profile=%s",
		   started, started, opts->opencl_contexts,
		   opencl_profile_name(opts->opencl_profile));

	ret = 0;

release_and_wait:
	if (!released && start_pipe[1] >= 0) {
		uint8_t byte = 0x5a;

		for (i = 0; i < started; i++)
			(void)write_exact_fd(start_pipe[1], &byte, sizeof(byte));
	}

	for (i = 0; i < started; i++) {
		int status;
		pid_t waited;

		do {
			waited = waitpid(children[i], &status, 0);
		} while (waited < 0 && errno == EINTR);

		if (waited < 0) {
			check_fail("opencl.process_wait", "pid=%d errno=%d (%s)",
				   children[i], errno, strerror(errno));
			ret = -1;
			continue;
		}

		if (!WIFEXITED(status) || WEXITSTATUS(status) != EXIT_SUCCESS) {
			check_fail("opencl.process_exit", "process_index=%zu pid=%d status=0x%x",
				   i, children[i], status);
			ret = -1;
		} else {
			check_info("opencl.process_exit", "process_index=%zu pid=%d ok",
				   i, children[i]);
		}
	}

	if (ret)
		check_fail("opencl.process_complete", "ret=%d", ret);
	else
		check_info("opencl.process_complete", "ok processes=%zu", started);

out:
	if (ready_pipe[0] >= 0)
		close(ready_pipe[0]);
	if (ready_pipe[1] >= 0)
		close(ready_pipe[1]);
	if (start_pipe[0] >= 0)
		close(start_pipe[0]);
	if (start_pipe[1] >= 0)
		close(start_pipe[1]);
	if (enqueued_pipe[0] >= 0)
		close(enqueued_pipe[0]);
	if (enqueued_pipe[1] >= 0)
		close(enqueued_pipe[1]);
	free(children);
	return ret;
}

static int mali_ioctl_checked(int fd, unsigned long request, void *arg, const char *name)
{
	if (ioctl(fd, request, arg) == 0) {
		check_info(name, "ok request=0x%lx", request);
		return 0;
	}

	check_fail(name, "request=0x%lx errno=%d (%s)", request, errno, strerror(errno));
	return -1;
}

static int setup_mali_context(int fd)
{
	struct kbase_ioctl_version_check version = {
		.major = BASE_UK_VERSION_MAJOR,
		.minor = BASE_UK_VERSION_MINOR,
	};
	struct kbase_ioctl_set_flags flags = {
		.create_flags = BASE_CONTEXT_CREATE_FLAG_NONE,
	};

	if (mali_ioctl_checked(fd, KBASE_IOCTL_VERSION_CHECK, &version, "KBASE_IOCTL_VERSION_CHECK"))
		return -1;

	check_info("ioctl.version", "negotiated=%u.%u expected=%u.%u",
		   version.major, version.minor, BASE_UK_VERSION_MAJOR, BASE_UK_VERSION_MINOR);

	if (mali_ioctl_checked(fd, KBASE_IOCTL_SET_FLAGS, &flags, "KBASE_IOCTL_SET_FLAGS"))
		return -1;
	check_info("ioctl.set_flags", "create_flags=0x%08x", flags.create_flags);

	return 0;
}

static void fill_pattern(uint8_t *ptr, size_t size, uint8_t pattern)
{
	size_t i;

	for (i = 0; i < size; i++)
		ptr[i] = (uint8_t)(pattern ^ (uint8_t)i);
}

static void hexdump(const uint8_t *ptr, size_t size)
{
	size_t offset;

	for (offset = 0; offset < size; offset += 16) {
		size_t i;
		size_t line = size - offset < 16 ? size - offset : 16;

		printf("%08zx  ", offset);
		for (i = 0; i < 16; i++) {
			if (i < line)
				printf("%02x ", ptr[offset + i]);
			else
				printf("   ");
		}

		printf(" |");
		for (i = 0; i < line; i++) {
			uint8_t c = ptr[offset + i];

			putchar(c >= 32 && c <= 126 ? c : '.');
		}
		printf("|\n");
	}
}

static void query_gpu_region(int fd, uint64_t gpu_va)
{
	union kbase_ioctl_mem_query query;

	memset(&query, 0, sizeof(query));
	query.in.gpu_addr = gpu_va;
	query.in.query = KBASE_MEM_QUERY_VA_SIZE;
	if (ioctl(fd, KBASE_IOCTL_MEM_QUERY, &query) == 0)
		check_info("ioctl.query_va_pages", "value=%" PRIu64,
			   (uint64_t)query.out.value);
	else
		check_warn("ioctl.query_va_pages", "errno=%d (%s)", errno, strerror(errno));

	memset(&query, 0, sizeof(query));
	query.in.gpu_addr = gpu_va;
	query.in.query = KBASE_MEM_QUERY_COMMIT_SIZE;
	if (ioctl(fd, KBASE_IOCTL_MEM_QUERY, &query) == 0)
		check_info("ioctl.query_commit_pages", "value=%" PRIu64,
			   (uint64_t)query.out.value);
	else
		check_warn("ioctl.query_commit_pages", "errno=%d (%s)", errno, strerror(errno));

	memset(&query, 0, sizeof(query));
	query.in.gpu_addr = gpu_va;
	query.in.query = KBASE_MEM_QUERY_FLAGS;
	if (ioctl(fd, KBASE_IOCTL_MEM_QUERY, &query) == 0)
		check_info("ioctl.query_flags", "value=0x%016" PRIx64,
			   (uint64_t)query.out.value);
	else
		check_warn("ioctl.query_flags", "errno=%d (%s)", errno, strerror(errno));
}

static void sync_gpu_memory(int fd, uint64_t gpu_va, void *mapping, size_t size, uint8_t type,
			    const char *name)
{
	struct kbase_ioctl_mem_sync sync = {
		.handle = gpu_va,
		.user_addr = (uintptr_t)mapping,
		.size = size,
		.type = type,
	};

	if (ioctl(fd, KBASE_IOCTL_MEM_SYNC, &sync) == 0)
		check_info(name, "ok handle=0x%016" PRIx64 " user_addr=%p size=%zu type=0x%x",
			   gpu_va, mapping, size, type);
	else
		check_warn(name, "errno=%d (%s) handle=0x%016" PRIx64 " user_addr=%p size=%zu type=0x%x",
			   errno, strerror(errno), gpu_va, mapping, size, type);
}

static int run_ioctl_gpu_memory_read(const struct options *opts)
{
	int fd = -1;
	union kbase_ioctl_mem_alloc alloc;
	struct kbase_ioctl_mem_free free_req;
	uint64_t gpu_va;
	size_t page_size;
	size_t map_size;
	size_t dump_size;
	uint8_t *mapping = MAP_FAILED;
	int ret = -1;

	page_size = (size_t)sysconf(_SC_PAGESIZE);
	if (page_size == 0 || opts->pages > SIZE_MAX / page_size) {
		check_fail("ioctl.args", "invalid page count=%zu page_size=%zu",
			   opts->pages, page_size);
		return -1;
	}

	map_size = opts->pages * page_size;
	dump_size = opts->dump_bytes < map_size ? opts->dump_bytes : map_size;
	check_info("ioctl.begin",
		   "device=%s pages=%zu page_size=%zu map_size=%zu dump_bytes=%zu pattern=0x%02x",
		   opts->mali_device, opts->pages, page_size, map_size, dump_size, opts->pattern);

	check_info("ioctl.open_begin", "device=%s", opts->mali_device);
	fd = open(opts->mali_device, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		check_fail("ioctl.open", "device=%s errno=%d (%s)",
			   opts->mali_device, errno, strerror(errno));
		return -1;
	}
	check_info("ioctl.open", "ok fd=%d", fd);

	if (setup_mali_context(fd))
		goto out_close;

	memset(&alloc, 0, sizeof(alloc));
	alloc.in.va_pages = opts->pages;
	alloc.in.commit_pages = opts->pages;
	alloc.in.extension = 0;
	alloc.in.flags = BASE_MEM_PROT_CPU_RD | BASE_MEM_PROT_CPU_WR | BASE_MEM_PROT_GPU_RD |
			 BASE_MEM_PROT_GPU_WR | BASE_MEM_CACHED_CPU;
	check_info("ioctl.mem_alloc_begin",
		   "va_pages=%zu commit_pages=%zu extension=0 flags=0x%016" PRIx64,
		   opts->pages, opts->pages, (uint64_t)alloc.in.flags);

	if (mali_ioctl_checked(fd, KBASE_IOCTL_MEM_ALLOC, &alloc, "KBASE_IOCTL_MEM_ALLOC"))
		goto out_close;

	gpu_va = alloc.out.gpu_va;
	check_info("ioctl.mem_alloc",
		   "gpu_va=0x%016" PRIx64 " flags=0x%016" PRIx64 " size=%zu",
		   gpu_va, (uint64_t)alloc.out.flags, map_size);
	query_gpu_region(fd, gpu_va);

	check_info("ioctl.mmap_begin", "gpu_va=0x%016" PRIx64 " size=%zu", gpu_va, map_size);
	mapping = mmap(NULL, map_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)gpu_va);
	if (mapping == MAP_FAILED) {
		check_fail("ioctl.mmap", "errno=%d (%s)", errno, strerror(errno));
		goto out_free;
	}
	check_info("ioctl.mmap", "ok cpu_addr=%p size=%zu", mapping, map_size);

	check_info("ioctl.fill_pattern", "cpu_addr=%p size=%zu pattern=0x%02x",
		   mapping, map_size, opts->pattern);
	fill_pattern(mapping, map_size, opts->pattern);
	sync_gpu_memory(fd, gpu_va, mapping, map_size, BASE_SYNCSET_OP_MSYNC,
			"ioctl.sync_cpu_to_memory");
	sync_gpu_memory(fd, gpu_va, mapping, map_size, BASE_SYNCSET_OP_CSYNC,
			"ioctl.sync_memory_to_cpu");

	check_info("ioctl.dump_begin", "bytes=%zu", dump_size);
	hexdump(mapping, dump_size);
	check_info("ioctl.dump", "ok bytes=%zu", dump_size);
	ret = 0;

	if (munmap(mapping, map_size)) {
		check_fail("ioctl.munmap", "errno=%d (%s)", errno, strerror(errno));
		ret = -1;
	} else {
		check_info("ioctl.munmap", "ok cpu_addr=%p size=%zu", mapping, map_size);
	}
	mapping = MAP_FAILED;

out_free:
	memset(&free_req, 0, sizeof(free_req));
	free_req.gpu_addr = gpu_va;
	if (mali_ioctl_checked(fd, KBASE_IOCTL_MEM_FREE, &free_req, "KBASE_IOCTL_MEM_FREE"))
		ret = -1;
	else
		check_info("ioctl.mem_free", "gpu_va=0x%016" PRIx64, gpu_va);

out_close:
	if (mapping != MAP_FAILED && munmap(mapping, map_size))
		check_warn("ioctl.munmap_cleanup", "errno=%d (%s)", errno, strerror(errno));
	close(fd);
	check_info("ioctl.close", "fd=%d", fd);
	if (ret)
		check_fail("ioctl.complete", "ret=%d", ret);
	else
		check_info("ioctl.complete", "ok");
	return ret;
}

int main(int argc, char **argv)
{
	struct options opts;

	if (parse_args(argc, argv, &opts)) {
		usage(argv[0]);
		return EXIT_FAILURE;
	}
	g_verbose_checks = opts.verbose;
	check_info("args", "mode=%s device=%s target_ms=%" PRIu64
		   " fixed_iterations=%s iterations=%" PRIu64
		   " verbose=%d",
		   mode_name(opts.mode), opts.mali_device, opts.target_ms,
		   opts.fixed_iterations ? "yes" : "no", opts.iterations,
		   opts.verbose);
	check_info("args.opencl", "processes=%zu contexts=%zu work_items=%zu",
		   opts.opencl_processes, opts.opencl_contexts, opts.work_items);
	check_info("args.profile", "profile=%s buffer_mib=%zu fault_address=0x%" PRIx64,
		   opencl_profile_name(opts.opencl_profile), opts.buffer_mib,
		   opts.fault_address);
	check_info("args.ioctl", "pages=%zu dump_bytes=%zu pattern=0x%02x",
		   opts.pages, opts.dump_bytes, opts.pattern);

	switch (opts.mode) {
	case MODE_OPENCL:
		return run_opencl_multiprocess(&opts) == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
	case MODE_IOCTL:
		return run_ioctl_gpu_memory_read(&opts) == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
	case MODE_NONE:
	default:
		usage(argv[0]);
		return EXIT_FAILURE;
	}
}
