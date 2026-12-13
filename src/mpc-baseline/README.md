# Outsourced Semi2k

Each client sends one additive share to each of two non-colluding, semi-honest servers. The servers run MP-SPDZ v0.4.4 Semi2k over a 64-bit ring. Clients can leave after submission.

## Run

Use the [Phoenix build](../../README.md) and `bash scripts/phoenix.sh mpc` from the root. This launches four array tasks on cpu-small, each with 12 CPUs. For an individual check from this directory on a Linux allocation with at most 12 CPUs, run

```bash
bash scripts/install_mpspdz.sh .local/mp-spdz-0.4.4
python3 scripts/benchmark.py --mp-spdz .local/mp-spdz-0.4.4 --ready-clients \
  --fixture-dir ../../benchmark-inputs/shepherd-v1 --clients 8 --workloads distinct \
  --networks lan wan --repetitions 1 --output runs/example
```

The pinned executable needs AES, AVX2, BMI2 and ADX. The link proxy targets 0.1 ms LAN and 100 ms WAN round trips between servers, as in [MD-ML §6.1](https://www.usenix.org/system/files/usenixsecurity24-yuan.pdf#page=11) and [SMASH §7.1](https://www.usenix.org/system/files/conference/usenixsecurity26/sec26_prepub_lv.pdf#page=11). Check `echo_rtt_ms` for actual calibration. Bandwidth is uncapped and clients submit locally.

`clients.csv` records share creation CPU time and upload bytes. `servers.csv` records each party. In `runs.csv`, `release_to_exit_s` includes submission, staging, VM startup and live preprocessing. `online_s` measures just the VM online phase. Separate rows by network.
