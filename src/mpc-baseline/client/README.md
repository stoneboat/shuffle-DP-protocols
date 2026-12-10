# External input

A data holder submitting a row of width `w` draws `8w` random bytes from the operating system. For each input word `x`, it sends `r` to server 0 and `(x - r) mod 2^64` to server 1. Each server receives one datagram containing a four-byte public client ID followed by `w` eight-byte big-endian words. Independently uniform masks hide the row from either server individually. The sending process exits after its two sends. The collectors and MPC servers handle the rest of the computation.

For a live LCB run, each holder passes `--lcb-noise T K` to `submit` with its unsigned data row on stdin. Here `T` is the number of one-round holders and `K` is the data bit width. The holder privately samples one noise value per coordinate before sharing. Each collector expects `2 × (d + d²)` words per row. For example, with dimension two, each holder supplies six data values and each collector receives twelve shares from that holder.

The local benchmark collectors bind separate Unix-domain datagram sockets and materialize one private MP-SPDZ input file each in client-ID order. They reject duplicate IDs and malformed frames. Each file uses signed decimal representatives of ring words. Each VM reads its own file through `-IF` and `sint.get_input_from(party)`. Adding the two private MPC inputs yields a secret sharing of the original value. MP-SPDZ performs any server-to-server exchange this input method requires. [MP-SPDZ private input documentation](https://mp-spdz.readthedocs.io/en/latest/io.html#private-inputs-from-computing-parties)

MP-SPDZ v0.4.4's standard `Client.send_private_inputs` first receives masks from the computing parties. It then adds the reconstructed masks to its inputs and sends the masked values back. The semi-honest circuit can send random shares in place of triple shares, with the same server-to-client dependency. The library also exposes lower-level direct socket-share operations. The staged input path here accepts an external submission before either VM starts and uses ordinary party input files at runtime. [Python client](https://github.com/data61/MP-SPDZ/blob/v0.4.4/ExternalIO/client.py#L115-L129) · [MPC receive routine](https://github.com/data61/MP-SPDZ/blob/v0.4.4/Compiler/types.py#L2751-L2776) · [Direct socket I/O](https://mp-spdz.readthedocs.io/en/latest/io.html#secret-shares-via-socket)

## Run an input stage

The benchmark calls `ingress.stage_inputs(rows, run_dir)` with public synthetic fixtures. This helper launches a receiver subprocess per server and a fresh Python process per holder. Each holder receives only its row on standard input. The helper serializes the simulated clients and waits for both collectors to exit. The two files appear at `<run_dir>/party-0/Input-P0-0` and `<run_dir>/party-1/Input-P1-0`. Pass `-IF <run_dir>/party-0/Input` to VM 0 and `-IF <run_dir>/party-1/Input` to VM 1.

For simultaneous submissions, `ingress.stage_ready_inputs(rows, run_dir)` returns the per-holder records and the release timestamp in seconds on Python's `time.perf_counter()` clock. The harness starts both collectors and all holder interpreters first. Each holder reads only its own fixture row and signals readiness on a private harness pipe. The harness records the release time immediately before closing a second pipe, waking every holder to generate fresh shares and submit independently. Neither pipe communicates with the MPC servers. Both collectors and all holders exit before the function returns.

An interval starting at this release excludes interpreter launch, row delivery and waiting at the local start gate. It includes scheduling contention for the assigned cores, client share generation and transmission, collector ordering and staging, per-process reporting and termination. Continuing the same wall clock through output release includes VM launch and the selected MPC run. These costs describe co-located, already-running clients. The original serial launch path measures a separate cold-harness scenario.

For independent processes, start one receiver per server with an unused socket path and a private output directory. The final two arguments are the expected client count and row width. The receiver also accepts a comma-separated list of public row widths in client-ID order. For Gaussian sum and LCB, the noise owner appends its noise words to its data row and still sends one datagram to each server.

```bash
python3 client/ingress.py receive "$socket0" "$dir0/Input-P0-0" 2 1 &
python3 client/ingress.py receive "$socket1" "$dir1/Input-P1-0" 2 1 &
# Once both sockets exist, run the two data holders.
echo '[42]' | python3 client/ingress.py submit 0 "$socket0" "$socket1"
echo '[17]' | python3 client/ingress.py submit 1 "$socket0" "$socket1"
wait
```

## Across two hosts

The CLI also accepts `udp://IPv4:port` addresses. Use each server's address on a **pre-established authenticated, encrypted private network** accessible to the clients. The UDP transport relies on that network for confidentiality and authentication. Each server operator starts its collector and waits for the local “Listening” message before the job opens to clients. For example, given private tunnel addresses `10.8.0.10` and `10.8.0.11`:

```bash
# On server 0
python3 client/ingress.py receive udp://10.8.0.10:17720 "$dir0/Input-P0-0" 2 1
# On server 1
python3 client/ingress.py receive udp://10.8.0.11:17720 "$dir1/Input-P1-0" 2 1
# On client 0, with client 1 independently submitting its own row and ID
echo '[42]' | python3 client/ingress.py submit 0 udp://10.8.0.10:17720 udp://10.8.0.11:17720
```

Provision the channel before the input round and use a fresh per-job endpoint pair. The preflight assumes delivery and honest senders assigned distinct IDs. Out-of-order arrival is supported. A duplicate or malformed datagram aborts a job, and a missing datagram triggers the receiver's 60-second idle timeout. Successful local sends alone cannot attest remote delivery. Production operations would need a job admission and recovery policy.

## Measurement and deployment scope

- `client_cpu_ns` measures CPU time for mask generation, modular subtraction and packet framing. `client_elapsed_ns` measures wall time from the start of sharing through both local sends and socket close. Each client's JSON parsing, interpreter startup and reporting are outside these intervals. The benchmark's end-to-end measurement includes orchestration.
- `client_peak_rss_kib` is the Linux high-water resident set size in KiB reported by `getrusage(RUSAGE_SELF)` for each holder process, including the Python runtime.
- `share_payload_bytes` sums both ring-share payloads. `app_bytes_sent` sums the application bytes accepted by the two send calls, including the two IDs. These are same-host Unix socket measurements. Cross-host transport, authentication and network framing would change the wire costs.
- The benchmark runs under one OS account with a trusted local harness. Private directories, disjoint input paths and separate collector processes model the two roles. For deployment, independently administer the servers, provision each client with an authenticated confidential channel to each server and keep each server’s key and input storage under its own access control. Channel provisioning is an assumption of the one-round protocol. The application sends no response, and clients provide well-formed inputs under the semi-honest threat model.
- Every run uses fresh private staging directories. A receiver times out if a client fails to send. A failed stage aborts that run. Retrying requires a new job and fresh shares.
