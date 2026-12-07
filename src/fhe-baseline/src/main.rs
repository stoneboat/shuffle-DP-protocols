mod distinct;
mod selection;

use std::error::Error;
use std::fs::{self, File};
use std::io::Write;
use std::path::Path;
use std::time::Instant;

use tfhe::prelude::*;
use tfhe::shortint::parameters::{
    PARAM_KEYSWITCH_MESSAGE_2_CARRY_2_KS_PBS_TUNIFORM_2M128,
    PARAM_MESSAGE_2_CARRY_2_KS_PBS_TUNIFORM_2M128,
    PARAM_PKE_MESSAGE_2_CARRY_2_KS_PBS_TUNIFORM_2M128,
};
use tfhe::{
    set_server_key, ClientKey, CompactCiphertextList, CompactPublicKey, CompressedCompactPublicKey,
    CompressedServerKey, ConfigBuilder, FheBool, FheInt16, FheUint8,
};

type Result<T> = std::result::Result<T, Box<dyn Error>>;

fn peak_rss_kib() -> Result<usize> {
    let status = fs::read_to_string("/proc/self/status")?;
    let line = status
        .lines()
        .find(|s| s.starts_with("VmHWM:"))
        .ok_or("missing Linux VmHWM")?;
    Ok(line
        .split_whitespace()
        .nth(1)
        .ok_or("invalid VmHWM")?
        .parse()?)
}

// Only the key holder has this type. Evaluator and client functions accept public material.
struct KeyHolder(ClientKey);

fn setup(out: &Path) -> Result<(KeyHolder, CompactPublicKey)> {
    let start = Instant::now();
    let config =
        ConfigBuilder::with_custom_parameters(PARAM_MESSAGE_2_CARRY_2_KS_PBS_TUNIFORM_2M128)
            .use_dedicated_compact_public_key_parameters((
                PARAM_PKE_MESSAGE_2_CARRY_2_KS_PBS_TUNIFORM_2M128,
                PARAM_KEYSWITCH_MESSAGE_2_CARRY_2_KS_PBS_TUNIFORM_2M128,
            ))
            .build();
    let holder = KeyHolder(ClientKey::generate(config));
    let secret_s = start.elapsed().as_secs_f64();
    let now = Instant::now();
    let public = CompressedCompactPublicKey::new(&holder.0);
    let pub_s = now.elapsed().as_secs_f64();
    let now = Instant::now();
    let eval = CompressedServerKey::new(&holder.0);
    let eval_s = now.elapsed().as_secs_f64();

    let now = Instant::now();
    let public_wire = bincode::serialize(&public)?;
    let eval_wire = bincode::serialize(&eval)?;
    drop((public, eval));
    let public_bytes = public_wire.len();
    let evaluation_bytes = eval_wire.len();
    let pk = bincode::deserialize::<CompressedCompactPublicKey>(&public_wire)?.decompress();
    let server = bincode::deserialize::<CompressedServerKey>(&eval_wire)?.decompress();
    set_server_key(server);
    let load_s = now.elapsed().as_secs_f64();
    let setup_s = start.elapsed().as_secs_f64();
    let mut file = File::create(out.join("setup.csv"))?;
    writeln!(file, "threads,secret_key_s,public_key_s,evaluation_key_s,serialize_load_s,setup_s,public_key_bytes,evaluation_key_bytes,peak_rss_kib")?;
    writeln!(file, "{},{secret_s:.9},{pub_s:.9},{eval_s:.9},{load_s:.9},{setup_s:.9},{public_bytes},{evaluation_bytes},{}", rayon::current_num_threads(), peak_rss_kib()?)?;
    Ok((holder, pk))
}

#[derive(Clone, Copy)]
enum Workload {
    Selection(usize),
    Distinct,
}

impl Workload {
    fn name(self) -> &'static str {
        match self {
            Self::Selection(_) => "selection",
            Self::Distinct => "distinct",
        }
    }
    fn candidates(self) -> usize {
        match self {
            Self::Selection(d) => d,
            Self::Distinct => 0,
        }
    }
}

// Each invocation models a different client. Its upload contains only its own compact list.
fn encrypt_client(pk: &CompactPublicKey, row: &[u8], workload: Workload) -> Result<Vec<u8>> {
    let mut list = CompactCiphertextList::builder(pk);
    match workload {
        Workload::Selection(d) => {
            if row.len() != d
                || row.iter().filter(|&&x| x == 1).count() != 1
                || row.iter().any(|&x| x > 1)
            {
                return Err("expected one one-hot vote".into());
            }
            list.extend(row.iter().map(|&value| value == 1));
        }
        Workload::Distinct => {
            if row.len() != 1 {
                return Err("expected one byte per distinct client".into());
            }
            list.push(row[0]);
        }
    }
    Ok(bincode::serialize(&list.build_packed())?)
}

fn unpack(wire: &[u8], expected: usize) -> Result<tfhe::CompactCiphertextListExpander> {
    let list: CompactCiphertextList = bincode::deserialize(wire)?;
    if list.len() != expected {
        return Err("unexpected compact list length".into());
    }
    Ok(list.expand()?)
}

// The server key installed at setup is all that expansion and homomorphic evaluation require.
enum Mechanism {
    Selection(Vec<u8>), // Fixed, public, biased Gumbel noise codes.
    Distinct(i8),       // Fixed, public, signed Laplace noise code.
}
impl Mechanism {
    fn evaluate(&self, submissions: &[Vec<u8>]) -> Result<Vec<u8>> {
        match self {
            Self::Selection(noise) => {
                let mut rows = Vec::with_capacity(submissions.len());
                for wire in submissions {
                    let expanded = unpack(wire, noise.len())?;
                    let mut row = Vec::with_capacity(noise.len());
                    for j in 0..noise.len() {
                        let vote: FheBool = expanded.get(j)?.ok_or("missing vote")?;
                        row.push(FheUint8::cast_from(vote));
                    }
                    rows.push(row);
                }
                Ok(bincode::serialize(&selection::evaluate(&rows, noise))?)
            }
            Self::Distinct(noise) => {
                let mut values = Vec::with_capacity(submissions.len());
                for wire in submissions {
                    let value: FheUint8 = unpack(wire, 1)?.get(0)?.ok_or("missing value")?;
                    values.push(value);
                }
                Ok(bincode::serialize(&distinct::evaluate(&values, *noise))?)
            }
        }
    }
}

impl KeyHolder {
    fn release(&self, workload: Workload, wire: &[u8]) -> Result<i16> {
        match workload {
            Workload::Selection(_) => {
                let index: u8 = bincode::deserialize::<FheUint8>(wire)?.decrypt(&self.0);
                Ok(i16::from(index))
            }
            Workload::Distinct => Ok(bincode::deserialize::<FheInt16>(wire)?.decrypt(&self.0)),
        }
    }
}

// One final ciphertext tests addition, equality, comparison and conditional selection together.
fn smoke(holder: &KeyHolder, pk: &CompactPublicKey) -> Result<()> {
    let encrypt = |n| encrypt_client(pk, &[n], Workload::Distinct);
    let a: FheUint8 = unpack(&encrypt(3)?, 1)?
        .get(0)?
        .ok_or("missing first input")?;
    let b: FheUint8 = unpack(&encrypt(5)?, 1)?
        .get(0)?
        .ok_or("missing second input")?;
    let sum = &a + &b;
    let check = sum.eq(8u8) & b.gt(&a) & a.ne(&b);
    let output = check.if_then_else(&sum, &a);
    let wire = bincode::serialize(&output)?;
    let value: u8 = bincode::deserialize::<FheUint8>(&wire)?.decrypt(&holder.0);
    if value != 8 {
        return Err("primitive check failed".into());
    }
    println!("Primitive check passed (3 + 5 = {value}).");
    Ok(())
}

fn run_case(
    workload: Workload,
    clients: usize,
    holder: &KeyHolder,
    pk: &CompactPublicKey,
    csv: &mut File,
) -> Result<()> {
    let (rows, mechanism, reference) = match workload {
        Workload::Selection(d) => {
            let (votes, noise) = selection::fixture(clients, d);
            let expected = i16::from(selection::reference(&votes, &noise));
            (votes, Mechanism::Selection(noise), expected)
        }
        Workload::Distinct => {
            let (values, noise) = distinct::fixture(clients);
            let expected = distinct::reference(&values, noise);
            let rows = values.into_iter().map(|v| vec![v]).collect();
            (rows, Mechanism::Distinct(noise), expected)
        }
    };
    let online = Instant::now();
    let mut encryption = Vec::with_capacity(clients);
    let mut uploads = Vec::with_capacity(clients);
    for row in &rows {
        let t = Instant::now();
        uploads.push(encrypt_client(pk, row, workload)?);
        encryption.push(t.elapsed().as_secs_f64());
    }
    let t = Instant::now();
    let output = mechanism.evaluate(&uploads)?;
    let eval_s = t.elapsed().as_secs_f64();
    let t = Instant::now();
    let observed = holder.release(workload, &output)?;
    let decrypt_s = t.elapsed().as_secs_f64();
    let online_s = online.elapsed().as_secs_f64();
    if observed != reference {
        return Err(format!(
            "{}: expected {reference}, decrypted {observed}",
            workload.name()
        )
        .into());
    }
    let bytes = uploads[0].len();
    if !uploads.iter().all(|u| u.len() == bytes) {
        return Err("variable upload sizes in case".into());
    }
    let avg = encryption.iter().sum::<f64>() / clients as f64;
    let max = encryption.into_iter().fold(0.0, f64::max);
    let bits = match workload {
        Workload::Selection(d) => d,
        Workload::Distinct => 8,
    };
    writeln!(csv, "{},{clients},{},{bits},{reference},{observed},{avg:.9},{max:.9},{bytes},{eval_s:.9},{decrypt_s:.9},{online_s:.9},{},{}", workload.name(), workload.candidates(), output.len(), peak_rss_kib()?)?;
    csv.flush()?;
    println!(
        "{} n={clients} d={}: decrypted {observed}, eval {eval_s:.3}s",
        workload.name(),
        workload.candidates()
    );
    Ok(())
}

fn client_cases(n: usize) -> [(usize, Workload); 3] {
    [
        (n, Workload::Distinct),
        (n, Workload::Selection(4)),
        (n, Workload::Selection(8)),
    ]
}

fn main() -> Result<()> {
    let args: Vec<_> = std::env::args().skip(1).collect();
    let usage = "usage: fhe-baseline NEW_OUTPUT_DIRECTORY [clients N | selection CLIENTS CANDIDATES | distinct CLIENTS]";
    let out = Path::new(args.first().ok_or(usage)?);
    let cases = match &args[1..] {
        [] => [4, 8].into_iter().flat_map(client_cases).collect(),
        [kind, n] if kind == "clients" => client_cases(n.parse()?).to_vec(),
        [kind, n, d] if kind == "selection" => vec![(n.parse()?, Workload::Selection(d.parse()?))],
        [kind, n] if kind == "distinct" => vec![(n.parse()?, Workload::Distinct)],
        _ => return Err(usage.into()),
    };
    for &(n, w) in &cases {
        if !(2..=16).contains(&n) || matches!(w, Workload::Selection(d) if !(2..=8).contains(&d)) {
            return Err("supported preflight sizes: 2..=16 clients, 2..=8 candidates".into());
        }
    }
    let cap = std::thread::available_parallelism()?.get().min(12);
    let threads = match std::env::var("RAYON_NUM_THREADS") {
        Ok(s) => s.parse::<usize>()?.clamp(1, cap),
        Err(_) => cap,
    };
    rayon::ThreadPoolBuilder::new()
        .num_threads(threads)
        .build_global()?;
    fs::create_dir(out)?;
    let (holder, pk) = setup(out)?;
    smoke(&holder, &pk)?;
    let mut csv = File::create(out.join("preflight.csv"))?;
    writeln!(csv, "workload,clients,candidates,input_bits,reference,observed,client_enc_avg_s,client_enc_max_s,upload_bytes_per_client,eval_s,decrypt_s,online_s,output_bytes,peak_rss_kib")?;
    for (n, w) in cases {
        run_case(w, n, &holder, &pk, &mut csv)?;
    }
    Ok(())
}
