# Outsourced MPC with Semi2k

Each client sends one additive share of its input to each of two non-colluding, semi-honest servers. The servers jointly evaluate the mechanism using the Semi2k protocol in MP-SPDZ v0.4.4 over a 64-bit ring. Clients can leave after submission.

## Run

Install Python 3.9 or later, curl, OpenSSL, `xz`, `taskset`, and GNU time at `/usr/bin/time`. For a local run, generate the [common input files](../are-protocol-network/README.md#common-input-files) first. Run these commands from `src/mpc-baseline` on Linux with at most 12 CPUs assigned to the process.

```bash
bash scripts/install_mpspdz.sh .local/mp-spdz-0.4.4
python3 scripts/benchmark.py --mp-spdz .local/mp-spdz-0.4.4 --ready-clients \
  --fixture-dir ../../benchmark-inputs/shepherd-v1 --clients 8 --workloads distinct \
  --networks lan wan --repetitions 1 --output runs/example
```

To run all four workloads in one command, replace `--workloads distinct` with `--workloads gausssum selection distinct lcb --candidates 8`. Pass the client counts you generated after `--clients`, keep `--networks lan wan`, and choose a new output directory.

On [Phoenix](../are-protocol-network/README.md#experimental-setup-on-phoenix), `bash scripts/phoenix.sh mpc` from the repository root launches four array tasks on cpu-small, each with 12 CPUs.

The pinned executable needs AES, AVX2, BMI2 and ADX. The link proxy targets 0.1 ms LAN and 100 ms WAN round trips between servers, as in [MD-ML §6.1](https://www.usenix.org/system/files/usenixsecurity24-yuan.pdf#page=11) and [SMASH §7.1](https://www.usenix.org/system/files/conference/usenixsecurity26/sec26_prepub_lv.pdf#page=11). Check `echo_rtt_ms` for actual calibration. Bandwidth is uncapped and clients submit locally.

`clients.csv` records share creation CPU time and upload bytes. `servers.csv` records each party. In `runs.csv`, `release_to_exit_s` includes submission, staging, VM startup and live preprocessing. `online_s` measures just the VM online phase. Separate rows by network.
