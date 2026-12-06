/* SPDX-License-Identifier: BSD-3-Clause */

#include <bl31/padex_protection.h>

#include <stdio.h>
#include <string.h>

static unsigned int failures;

#define EXPECT_EQ(label, actual, expected) do { \
	int actual_value = (actual); \
	int expected_value = (expected); \
	if (actual_value != expected_value) { \
		fprintf(stderr, "FAIL: %s: got %d, expected %d\n", (label), \
			actual_value, expected_value); \
		failures++; \
	} \
} while (0)

#define EXPECT_U64(label, actual, expected) do { \
	uint64_t actual_value = (actual); \
	uint64_t expected_value = (expected); \
	if (actual_value != expected_value) { \
		fprintf(stderr, "FAIL: %s: got 0x%llx, expected 0x%llx\n", \
			(label), (unsigned long long)actual_value, \
			(unsigned long long)expected_value); \
		failures++; \
	} \
} while (0)

static void test_sanctuary_region_permissions(void)
{
	uint32_t core7_only = PADEX_TZASC_NS_RDWR(7U);

	padex_tzasc_reset(true);
	EXPECT_EQ("configure core7 region",
		  padex_tzasc_configure_region(1U, 0x10000000U, 0x2000U,
					       PADEX_TZASC_SEC_RDWR, core7_only),
		  PADEX_PROT_OK);
	EXPECT_EQ("core7 read",
		  padex_tzasc_check_access(0x10000000U, 0x1000U, 7U, false,
					   false), PADEX_PROT_OK);
	EXPECT_EQ("core7 write",
		  padex_tzasc_check_access(0x10000000U, 0x1000U, 7U, false,
					   true), PADEX_PROT_OK);
	EXPECT_EQ("core0 denied",
		  padex_tzasc_check_access(0x10000000U, 4U, 0U, false, false),
		  PADEX_PROT_DENIED);
	EXPECT_EQ("secure access",
		  padex_tzasc_check_access(0x10000000U, 4U, 0U, true, true),
		  PADEX_PROT_OK);
	EXPECT_EQ("normal memory default",
		  padex_tzasc_check_access(0x20000000U, 4U, 0U, false, true),
		  PADEX_PROT_OK);
}

static void test_region_priority_and_crossing(void)
{
	padex_tzasc_reset(true);
	EXPECT_EQ("configure broad region",
		  padex_tzasc_configure_region(1U, 0x20000000U, 0x4000U,
					       PADEX_TZASC_SEC_RDWR,
					       PADEX_TZASC_NS_RDWR(0U)),
		  PADEX_PROT_OK);
	EXPECT_EQ("configure high priority subregion",
		  padex_tzasc_configure_region(2U, 0x20001000U, 0x1000U,
					       PADEX_TZASC_SEC_RDWR,
					       PADEX_TZASC_NS_RDWR(7U)),
		  PADEX_PROT_OK);
	EXPECT_EQ("higher region denies core0",
		  padex_tzasc_check_access(0x20001000U, 4U, 0U, false, false),
		  PADEX_PROT_DENIED);
	EXPECT_EQ("crossing into denied subregion",
		  padex_tzasc_check_access(0x20000000U, 0x2000U, 0U, false,
					   false), PADEX_PROT_DENIED);
}

static void test_context_binding(void)
{
	padex_tzasc_reset(true);
	EXPECT_EQ("bind context",
		  padex_tzasc_bind_context(0U, 3U, 0x30000000U, 0x2000U,
					   0x31000000U, 0x1000U),
		  PADEX_PROT_OK);
	EXPECT_EQ("owner reads context",
		  padex_tzasc_check_access(0x30000000U, 4U, 3U, false, false),
		  PADEX_PROT_OK);
	EXPECT_EQ("gpu reads context",
		  padex_tzasc_check_access(0x30000000U, 4U, PADEX_NSAID_GPU,
					   false, false), PADEX_PROT_OK);
	EXPECT_EQ("gpu denied shadow",
		  padex_tzasc_check_access(0x31000000U, 4U, PADEX_NSAID_GPU,
					   false, false), PADEX_PROT_DENIED);
	EXPECT_EQ("other core denied context",
		  padex_tzasc_check_access(0x30000000U, 4U, 4U, false, false),
		  PADEX_PROT_DENIED);
	EXPECT_EQ("unbind context", padex_tzasc_unbind_context(0U),
		  PADEX_PROT_OK);
}

static void test_static_context_pool(void)
{
	int64_t handles[PADEX_TZASC_MAX_CONTEXTS];
	uint64_t first;
	uint64_t second;
	uint64_t old_handle;
	unsigned int slot;

	EXPECT_EQ("context protection init", padex_protection_init(), PADEX_PROT_OK);
	for (slot = 0U; slot < PADEX_TZASC_MAX_CONTEXTS; slot++) {
		handles[slot] = padex_context_alloc(100U + slot);
		if (handles[slot] <= 0) {
			fprintf(stderr, "FAIL: allocate context slot %u: got %lld\n", slot,
				(long long)handles[slot]);
			failures++;
			return;
		}
		EXPECT_EQ("static slot mapping",
			  (int)padex_context_handle_slot((uint64_t)handles[slot]),
			  (int)slot);
		EXPECT_EQ("static core mapping",
			  (int)padex_context_handle_core((uint64_t)handles[slot]),
			  (int)(slot + PADEX_CONTEXT_CORE_FIRST));
		EXPECT_U64("authenticated shadow mapping",
			   padex_context_shadow_base((uint64_t)handles[slot]),
			   PADEX_CONTEXT_SHADOW_BASE +
			   ((uint64_t)slot * PADEX_CONTEXT_SHADOW_SIZE));
		if (slot == 0U)
			EXPECT_EQ("duplicate owner rejected",
				  (int)padex_context_alloc(100U), PADEX_PROT_BUSY);
	}
	EXPECT_EQ("fourth context rejected", (int)padex_context_alloc(200U),
		  PADEX_PROT_NO_RESOURCE);

	first = padex_context_memory_alloc((uint64_t)handles[0], 1U);
	second = padex_context_memory_alloc_by_tag(100U, 0x2000U);
	EXPECT_U64("first allocation base", first, PADEX_CONTEXT_MEMORY_BASE);
	EXPECT_U64("second allocation follows first page", second,
		   PADEX_CONTEXT_MEMORY_BASE + PADEX_TZASC_PAGE_SIZE);
	EXPECT_U64("allocated bytes", padex_context_query(0U,
			  PADEX_CONTEXT_QUERY_ALLOCATED_BYTES), 0x3000U);
	EXPECT_EQ("release with live extent", padex_context_release((uint64_t)handles[0]),
		  PADEX_PROT_BUSY);
	EXPECT_EQ("free first extent",
		  padex_context_memory_free((uint64_t)handles[0], first), PADEX_PROT_OK);
	EXPECT_EQ("free second extent",
		  padex_context_memory_free_by_tag(100U, second), PADEX_PROT_OK);
	EXPECT_EQ("unknown owner free rejected",
		  padex_context_memory_free_by_tag(999U, second),
		  PADEX_PROT_NOT_FOUND);
	old_handle = (uint64_t)handles[0];
	EXPECT_EQ("release empty context", padex_context_release(old_handle),
		  PADEX_PROT_OK);
	EXPECT_U64("released handle has no shadow", padex_context_shadow_base(old_handle),
		   0U);
	handles[0] = padex_context_alloc(300U);
	if (handles[0] <= 0) {
		fprintf(stderr, "FAIL: reallocate context slot 0: got %lld\n",
			(long long)handles[0]);
		failures++;
		return;
	}
	EXPECT_EQ("stale handle rejected", padex_context_memory_free(old_handle,
						 PADEX_CONTEXT_MEMORY_BASE),
		  PADEX_PROT_DENIED);
	if ((uint64_t)handles[0] == old_handle) {
		fprintf(stderr, "FAIL: generation did not change on slot reuse\n");
		failures++;
	}

	for (slot = 0U; slot < PADEX_TZASC_MAX_CONTEXTS; slot++)
		EXPECT_EQ("release allocated slot",
			  padex_context_release((uint64_t)handles[slot]), PADEX_PROT_OK);
}

static void test_dma_guard(void)
{
	struct padex_dma_transaction txn = {
		.controller = PADEX_DMA_EDMAC,
		.channel = 1U,
		.source = 0x10000000U,
		.destination = 0x11000000U,
		.length = 0x1000U,
	};

	EXPECT_EQ("protection init", padex_protection_init(), PADEX_PROT_OK);
	EXPECT_EQ("normal DMA", padex_dma_emulate_submit(&txn), PADEX_PROT_OK);
	txn.destination = 0x41000000U;
	EXPECT_EQ("DMA write secure memory", padex_dma_emulate_submit(&txn),
		  PADEX_PROT_DENIED);
	txn.destination = 0x11000000U;
	txn.source = 0x41000000U;
	EXPECT_EQ("DMA read secure memory", padex_dma_emulate_submit(&txn),
		  PADEX_PROT_DENIED);
	txn.source = 0x10000000U;
	txn.channel = 16U;
	EXPECT_EQ("invalid DMA channel", padex_dma_emulate_submit(&txn),
		  PADEX_PROT_INVALID);
	EXPECT_EQ("DMA approved stats",
		  (int)padex_dma_query_stats(PADEX_DMA_STATS_APPROVED), 1);
	EXPECT_EQ("DMA denied stats",
		  (int)padex_dma_query_stats(PADEX_DMA_STATS_DENIED), 2);
	EXPECT_EQ("DMA invalid stats",
		  (int)padex_dma_query_stats(PADEX_DMA_STATS_INVALID), 1);
	EXPECT_EQ("DMAC MMIO denied to Linux core",
		  padex_tzasc_check_access(0xfdf30000U, 4U, 0U, false, true),
		  PADEX_PROT_DENIED);
	EXPECT_EQ("DMAC decoder placeholder",
		  padex_dma_decode_mmio_write(0xfdf30000U, 0U, &txn),
		  PADEX_PROT_UNSUPPORTED);
}

static void test_mcu_guard(void)
{
	uint8_t digest[PADEX_MCU_DIGEST_MAX_SIZE];
	uint8_t bad_digest[PADEX_MCU_DIGEST_MAX_SIZE];

	memset(digest, 0xa5, sizeof(digest));
	memcpy(bad_digest, digest, sizeof(digest));
	bad_digest[0] ^= 1U;

	EXPECT_EQ("protection reinit", padex_protection_init(), PADEX_PROT_OK);
	EXPECT_EQ("simulated firmware load",
		  padex_mcu_emulate_load(0x90000000U, 0x4000U, digest,
					 sizeof(digest)), PADEX_PROT_OK);
	EXPECT_EQ("firmware state locked", (int)padex_mcu_query_state(),
		  PADEX_MCU_LOCKED);
	EXPECT_EQ("firmware digest match",
		  padex_mcu_verify_firmware(digest, sizeof(digest)), PADEX_PROT_OK);
	EXPECT_EQ("firmware digest mismatch",
		  padex_mcu_verify_firmware(bad_digest, sizeof(bad_digest)),
		  PADEX_PROT_DENIED);
	EXPECT_EQ("GPU firmware read",
		  padex_mcu_validate_access(0x90000000U, 4U, PADEX_NSAID_GPU,
					    false, false), PADEX_PROT_OK);
	EXPECT_EQ("GPU firmware write denied",
		  padex_mcu_validate_access(0x90000000U, 4U, PADEX_NSAID_GPU,
					    false, true), PADEX_PROT_DENIED);
	EXPECT_EQ("context core firmware read denied",
		  padex_mcu_validate_access(0x90000000U, 4U, 1U, false, false),
		  PADEX_PROT_DENIED);
	EXPECT_EQ("secure firmware update path",
		  padex_mcu_validate_access(0x90000000U, 4U, 0U, true, true),
		  PADEX_PROT_OK);
	EXPECT_EQ("firmware hash placeholder",
		  padex_mcu_hash_firmware(NULL, 0U, digest),
		  PADEX_PROT_UNSUPPORTED);
}

int main(void)
{
	test_sanctuary_region_permissions();
	test_region_priority_and_crossing();
	test_context_binding();
	test_static_context_pool();
	test_dma_guard();
	test_mcu_guard();

	if (failures != 0U) {
		fprintf(stderr, "%u protection-model test(s) failed\n", failures);
		return 1;
	}

	puts("PaDEx protection model: all tests passed");
	return 0;
}
