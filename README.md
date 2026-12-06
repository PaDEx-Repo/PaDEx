# PaDEx: Addressing Mobile GPU MMIO Risks via Prohibition and Delayed Execution

> **Research use only.** The attack PoCs are destructive and require root on a
> dedicated HiKey960 development board. They can hang or reset the GPU and may
> damage hardware. Do not run them on production or shared devices.

## Prerequisites

- x86_64 Ubuntu 24.04 LTS, or the Docker image in `build/docker/`
- At least 20 GB free disk space, `git`, `make`, `python3`, and the Android
  `repo` tool
- An AArch64 cross toolchain (`build/bootstrap.sh` builds one by default; pass
  `--no-toolchains` to use your own)
- ARM Mali DDK `BX304L01B-SW-99002-r48p0-01eac0` (not redistributed; download
  it from ARM or pass a local tarball)

## Build

```bash
export PADEX_ROOT="$PWD"

# Fetch OP-TEE 3.21.0 + Mali r48p0 and apply the PaDEx patches.
# Use --ddk /path/to/BX304L01B-SW-99002-r48p0-01eac0.tar for a local DDK.
./build/bootstrap.sh

# Build the OP-TEE/TF-A/Linux system images.
./build/build-system.sh

# Build the profiler kernel module (JM default; set TARGET=csf for Mali-G610).
./build/build-profiler.sh
TARGET=csf KDIR_CSF=/path/to/csf-kernel ./build/build-profiler.sh

# Build the 24 attack PoCs (set OPENCL_ROOT to also build the user victim).
./build/build-attack-pocs.sh
OPENCL_ROOT=$PWD/env ./build/build-attack-pocs.sh

# Flash a HiKey960 in fastboot/recovery mode.
./build/flash.sh
```

The same targets are available through the top-level `Makefile`:

```bash
make bootstrap
make build
make profiler
make pocs
make flash
make check
```

## Test

Host-side checks (no board required):

```bash
make check

# Individual checks:
python3 profiler/tests/test_parse.py
make -C tests/host/protection_model \
  TF_A=$PWD/build/optee/trusted-firmware-a test
```

On the HiKey960:

```bash
scp -r profiler attack-pocs root@hikey960:/root/
ssh root@hikey960

# Profiler
cd /root/profiler
./scripts/profiler.sh

# Attack PoCs: all 24 modes, or a single mode by number or name
cd /root/attack-pocs
./test_all_attacks.sh
./test_all_attacks.sh --case 15
./test_all_attacks.sh --case job_resubmit
```

## Reference

```bibtex
@inproceedings{qian2026padex,
  author    = {Feifan Qian and Qihang Zhou and Nan Jiang and Yuanbo Zhao and
               Xiaolong Yan and Wenzhuo Cao and Shaowen Xu and Yong Liu and
               Zhenyu Song and Xiaoqi Jia and Shengzhi Zhang},
  title     = {{PaDEx}: Addressing Mobile {GPU} {MMIO} Risks via Prohibition
               and Delayed Execution},
  booktitle = {Proceedings of the 2026 ACM SIGSAC Conference on Computer and
               Communications Security},
  series    = {CCS '26},
  year      = {2026},
  pages     = {137--151},
  publisher = {Association for Computing Machinery},
  address   = {New York, NY, USA},
  doi       = {10.1145/3830454.3846526}
}
```
