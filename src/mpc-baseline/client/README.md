# Client submission

For each 64-bit word x the client sends a random word r to server 0 and x − r modulo 2⁶⁴ to server 1. Each packet starts with a four-byte client ID. Each collector writes its own share file in client order. The benchmark uses local datagrams and starts the two VMs after collection.

From the MPC directory, try two clients with one word each.

```bash
dir=$(mktemp -d)
python3 client/ingress.py receive "$dir/s0" "$dir/Input-P0-0" 2 1 &
python3 client/ingress.py receive "$dir/s1" "$dir/Input-P1-0" 2 1 &
# Wait for both sockets to appear before submitting.
while [[ ! -S "$dir/s0" || ! -S "$dir/s1" ]]; do sleep 0.1; done
echo '[42]' | python3 client/ingress.py submit 0 "$dir/s0" "$dir/s1"
echo '[17]' | python3 client/ingress.py submit 1 "$dir/s0" "$dir/s1"
wait
```

The [benchmark](../README.md) starts all clients before the timed release. Each client only needs its row and any assigned noise values.
