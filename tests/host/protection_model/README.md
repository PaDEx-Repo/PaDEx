# PaDEx protection model tests

This directory tests the software-only protection model used while the
HiKey960 TZASC identity mapping and the GPU MCU loader are unavailable.

The model follows Sanctuary's TZC-400 policy representation:

- every CPU or device has a unique 4-bit NSAID;
- `REGION_ID_ACCESS[15:0]` grants non-secure reads;
- `REGION_ID_ACCESS[31:16]` grants non-secure writes;
- the highest-numbered matching region wins.

`padex_protection_init()` installs secure-only regions for the Hi3660 EDMAC,
IOMCU DMAC, and ASP DMAC MMIO pages. DMA submissions are represented as a
normalized source/destination transaction and checked against both ends.

The MCU guard records a digest supplied by a trusted measurement path. Once
locked, the model grants firmware reads to the GPU and trusted loader, rejects
all non-secure writes, and retains secure read/write access.

The context manager has four managed CPU IDs: Core 0 is the Hermes core and
Core 1--3 are statically paired with three context slots. Each slot owns a
256-MiB sub-pool at `0x41000000` and a 16-KiB shadow-MMIO region at
`0x40000000`. Allocation inside a context pool is progressive and page
aligned; a generation-bearing handle prevents stale reuse. The current MVP
accepts one managed context per TGID.

Run the host-only regression tests with:

```sh
make test
```

## Deliberate hardware boundaries

The following functions are placeholders and return
`PADEX_PROT_UNSUPPORTED`:

- `padex_dma_decode_mmio_write()` does not guess the undocumented Hi3660 DMA
  channel-register layout. A Hermes hook must atomically decode writes before
  calling `padex_dma_emulate_submit()`.
- `padex_mcu_hash_firmware()` does not fabricate an attestation result. A
  trusted loader and SHA-256 provider must measure the actual MCU image before
  calling `padex_mcu_measure_firmware()` and `padex_mcu_lock_firmware()`.

The software model and SMC validation calls do not enforce physical bus
access. Board security still requires real TZASC/NSAID configuration and
removal of the DMAC/firmware mappings from the untrusted OS.

## SMC model interface

Core 0 owns context lifecycle and shadow binding:

| Call | Arguments |
| --- | --- |
| `SHADOW_SVC_CTX_ALLOC` | `x1=TGID owner tag` |
| `SHADOW_SVC_CTX_RELEASE` | `x1=context handle` |
| `SHADOW_SVC_CTX_QUERY` | `x1=slot`, `x2=query field` |
| `SHADOW_SVC_CTX_SHADOW_BIND` | `x1=handle`, `x2=shadow key`, `x3=parent key`, `x4=Linux VA` |
| `SHADOW_SVC_CTX_SHADOW_UNBIND` | `x1=context handle` |

Context memory calls authenticate either a handle (Mali driver path) or the
unique TGID owner tag (`/dev/mem` OpenCL compatibility path):

| Call | Arguments |
| --- | --- |
| `SHADOW_SVC_CTX_MEM_ALLOC` | `x1=handle`, `x2=size` |
| `SHADOW_SVC_CTX_MEM_FREE` | `x1=handle`, `x2=extent base` |
| `SHADOW_SVC_CTX_MEM_ALLOC_TAG` | `x1=TGID`, `x2=size` |
| `SHADOW_SVC_CTX_MEM_FREE_TAG` | `x1=TGID`, `x2=extent base` |

Normal-world DMA calls are validation-only:

| Call | Arguments |
| --- | --- |
| `SHADOW_SVC_DMA_VALIDATE` | `x1=controller`, `x2=channel`, `x3=source`, `x4=destination`, `x5=length` |

This call only returns a model decision and must eventually be placed in the
real MMIO enable path.

Policy-changing calls are accepted only from the secure world:

| Call | Arguments |
| --- | --- |
| `SHADOW_SVC_TZASC_BIND_CONTEXT` | `x1=slot`, `x2=core NSAID`, `x3=memory base`, `x4=memory size`, `x5=shadow base`, `x6=shadow size` |
| `SHADOW_SVC_TZASC_UNBIND_CONTEXT` | `x1=slot` |
| `SHADOW_SVC_MCU_FW_MEASURE` | `x1=firmware base`, `x2=firmware size`, `x3..x6=SHA-256` |
| `SHADOW_SVC_MCU_FW_LOCK` | no arguments |
| `SHADOW_SVC_MCU_FW_VERIFY` | `x1..x4=SHA-256` |
