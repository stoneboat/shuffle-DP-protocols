# Network ARE

One client garbles each partition. Clients send tables and masked encodings directly to the evaluator and encrypted mask shares to the shuffler. The shuffler draws a global permutation. The evaluator decrypts, aggregates, decodes whole labels and evaluates gates in order.

## Run

Follow the [dependency setup](../../README.md) first. From this directory, with the shared fixtures available, run a local check on unused ports or preview the Slurm grid.

```bash
make -j4 ARCH=x86-64-v3 all test
OMP_NUM_THREADS=1 python3 run_experiment.py --port 24000 --out benchmark/phoenix-local/example \
  --fixture ../../benchmark-inputs/shepherd-v1/distinct-n8-r01.txt
python3 submit_multinode.py --clients 8 16 32 64 128 256 512 1024
```

Add `--test-only` for scheduler estimates or `--submit` to launch. Each job runs `unbal` then `min_max_in` with the same fixture. Each client gets one CPU. The evaluator and shuffler each have a separate node. Use `--circuits gausssum selection byte_presence lcb` to select cases. Bitonic sort remains available by explicit request.

## Measurements

Under `benchmark/phoenix-multinode`, each run saves `setup.csv`, checked `online.csv` and `clients.csv`. Use `client_cpu_s` for client computation including encryption and `wire_total_bytes` for upload. Use `online_wall_seconds` for elapsed time from release to output. Setup, connection establishment and synthetic fixture preparation are separate.

## Circuit measurements

Once `bin/setup` is built, run `python3 -B scripts/check_circuits.py --sizes 8 32` from the repository root to check the public partitions, wire routing and cleartext outputs on deterministic synthetic inputs. Omit `--sizes` for all 64 configurations. The `above_120pct` column reports whether the busiest partition exceeds 120% of the mean AND count. This diagnostic is separate from the correctness checks.

From this directory, regenerate the supplemental comparison or inspect a single circuit.

```bash
python3 plot_partitions.py
bin/setup --partition-stats --circuit distinct --clients 128
bin/setup --circuit-stats --circuit lcb --clients 128 --D 2 --K 8
```

The supplemental partition study counts each incoming wire once per consuming partition after primary inputs are routed separately. The script regenerates `benchmark/circuit-split-strategies.csv` and its PNG from `bin/setup`. Fanout statistics distinguish input pins from consuming gates. These commands run locally without keys or sockets.
