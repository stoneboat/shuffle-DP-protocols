mod distinct;
mod fixture;
mod selection;
mod sums;
use distinct::Method;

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
    CompressedServerKey, ConfigBuilder, FheBool, FheInt16, FheInt32, FheInt64, FheInt8, FheUint10,
    FheUint16, FheUint32, FheUint8,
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
    Distinct(Method),
    Gaussian {
        bits: u32,
        limit: i64,
    },
    Lcb {
        bits: u32,
        coordinates: usize,
        word_bits: u32,
    },
}

impl Workload {
    fn name(self) -> &'static str {
        match self {
            Self::Selection(_) => "selection",
            Self::Distinct(_) => "distinct",
            Self::Gaussian { .. } => "gausssum",
            Self::Lcb { .. } => "lcb",
        }
    }
    fn candidates(self) -> usize {
        match self {
            Self::Selection(d) => d,
            _ => 0,
        }
    }
}

// Each invocation models a different client. Its upload contains only its own compact list.
fn encrypt_client(
    pk: &CompactPublicKey,
    row: &[u32],
    workload: Workload,
    noise: &[i64],
) -> Result<Vec<u8>> {
    let mut list = CompactCiphertextList::builder(pk);
    match workload {
        Workload::Selection(d) => {
            if row.len() != d || row.iter().any(|&x| x > 1) {
                return Err("expected a binary vote vector".into());
            }
            list.extend(row.iter().map(|&value| value == 1));
            for &code in noise {
                list.push(u8::try_from(code)?);
            }
        }
        Workload::Gaussian { bits, limit } => sums::pack(
            &mut list,
            row,
            bits,
            noise,
            sums::gaussian_noise_bits(limit),
        ),
        Workload::Lcb {
            bits, word_bits, ..
        } => sums::pack(&mut list, row, bits, noise, word_bits),
        Workload::Distinct(_) => {
            if row.len() != 1 {
                return Err("expected one byte per distinct client".into());
            }
            list.push(u8::try_from(row[0])?);
            for &code in noise {
                list.push(i8::try_from(code)?);
            }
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
#[derive(Clone, Copy)]
enum Noise<'a> {
    Public(&'a [i64]),
    Client(usize),
}
fn evaluate(workload: Workload, submissions: &[Vec<u8>], noise: Noise<'_>) -> Result<Vec<u8>> {
    match workload {
        Workload::Selection(d) => {
            let mut rows = Vec::with_capacity(submissions.len());
            let mut encrypted_noise = Vec::new();
            for (id, wire) in submissions.iter().enumerate() {
                let has_noise = matches!(noise, Noise::Client(owner) if owner == id);
                let expanded = unpack(wire, if has_noise { 2 * d } else { d })?;
                let mut row = Vec::with_capacity(d);
                for j in 0..d {
                    let vote: FheBool = expanded.get(j)?.ok_or("missing vote")?;
                    row.push(FheUint8::cast_from(vote));
                }
                rows.push(row);
                if has_noise {
                    for j in 0..d {
                        let offset: FheUint8 = expanded.get(d + j)?.ok_or("missing Gumbel code")?;
                        encrypted_noise.push(offset);
                    }
                }
            }
            macro_rules! select {
                ($score:ty, $clear:ty) => {
                    selection::evaluate(&rows, d, |j, count: $score| match noise {
                        Noise::Public(codes) => count + codes[j] as $clear,
                        Noise::Client(_) => count + <$score>::cast_from(encrypted_noise[j].clone()),
                    })
                };
            }
            let result = match submissions.len() {
                0..=768 => select!(FheUint10, u16),
                769..=65280 => select!(FheUint16, u16),
                _ => select!(FheUint32, u32),
            };
            Ok(bincode::serialize(&result)?)
        }
        Workload::Distinct(method) => {
            let mut values = Vec::with_capacity(submissions.len());
            let mut encrypted_noise: Option<FheInt8> = None;
            for (id, wire) in submissions.iter().enumerate() {
                let has_noise = matches!(noise, Noise::Client(owner) if owner == id);
                let expanded = unpack(wire, if has_noise { 2 } else { 1 })?;
                let value: FheUint8 = expanded.get(0)?.ok_or("missing value")?;
                values.push(value);
                if has_noise {
                    encrypted_noise = expanded.get(1)?;
                }
            }
            let count = distinct::count(values, method);
            let result = match noise {
                Noise::Public(codes) => count + codes[0] as i16,
                Noise::Client(_) => {
                    count + FheInt16::cast_from(encrypted_noise.ok_or("missing Laplace code")?)
                }
            };
            Ok(bincode::serialize(&result)?)
        }
        Workload::Gaussian { bits, limit } => {
            let Noise::Client(owner) = noise else { return Err("Gaussian needs a noise holder".into()) };
            macro_rules! bounded_sum {
                ($word:ty) => {{
                    let result: $word = sums::gaussian(submissions, owner, bits, limit)?;
                    bincode::serialize(&result)?
                }};
            }
            Ok(match sums::gaussian_noise_bits(limit) + 1 {
                0..=16 => bounded_sum!(FheInt16),
                17..=32 => bounded_sum!(FheInt32),
                _ => bounded_sum!(FheInt64),
            })
        }
        Workload::Lcb {
            bits,
            coordinates,
            word_bits,
        } => {
            macro_rules! prefixes {
                ($word:ty, $width:expr) => {{
                    let shift = $width - word_bits;
                    let result =
                        sums::lcb(submissions, bits, coordinates, word_bits, |x: $word| {
                            if shift == 0 {
                                x
                            } else {
                                (x << shift) >> shift
                            }
                        })?;
                    bincode::serialize(&result)?
                }};
            }
            Ok(match word_bits {
                1..=16 => prefixes!(FheInt16, 16),
                17..=32 => prefixes!(FheInt32, 32),
                _ => prefixes!(FheInt64, 64),
            })
        }
    }
}

impl KeyHolder {
    fn release(&self, workload: Workload, wire: &[u8]) -> Result<Vec<i64>> {
        macro_rules! scalar {
            ($word:ty, $clear:ty) => {{
                let v: $clear = bincode::deserialize::<$word>(wire)?.decrypt(&self.0);
                vec![i64::from(v)]
            }};
        }
        macro_rules! prefixes {
            ($word:ty, $clear:ty) => {{
                bincode::deserialize::<Vec<$word>>(wire)?
                    .iter()
                    .map(|x| {
                        let v: $clear = x.decrypt(&self.0);
                        i64::from(v)
                    })
                    .collect()
            }};
        }
        Ok(match workload {
            Workload::Selection(_) => scalar!(FheUint8, u8),
            Workload::Distinct(_) => scalar!(FheInt16, i16),
            Workload::Gaussian { limit, .. } => match sums::gaussian_noise_bits(limit) + 1 {
                0..=16 => scalar!(FheInt16, i16),
                17..=32 => scalar!(FheInt32, i32),
                _ => scalar!(FheInt64, i64),
            },
            Workload::Lcb { word_bits, .. } => match word_bits {
                1..=16 => prefixes!(FheInt16, i16),
                17..=32 => prefixes!(FheInt32, i32),
                _ => prefixes!(FheInt64, i64),
            },
        })
    }
}

// One final ciphertext tests addition, equality, comparison and conditional selection together.
fn smoke(holder: &KeyHolder, pk: &CompactPublicKey) -> Result<()> {
    let encrypt = |n| encrypt_client(pk, &[n], Workload::Distinct(Method::Bitonic), &[]);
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
    case: &fixture::Case,
    holder: &KeyHolder,
    pk: &CompactPublicKey,
    csv: &mut File,
    client_csv: &mut File,
) -> Result<()> {
    let workload = case.workload;
    let clients = case.rows.len();
    let reference = &case.expected;
    let noise = case
        .noise_owner
        .map_or(Noise::Public(&case.noise), Noise::Client);
    let online = Instant::now();
    let mut encryption = Vec::with_capacity(clients);
    let mut uploads = Vec::with_capacity(clients);
    for (id, row) in case.rows.iter().enumerate() {
        let t = Instant::now();
        let offsets = case.client_noise(id);
        uploads.push(encrypt_client(pk, row, workload, offsets)?);
        encryption.push(t.elapsed().as_secs_f64());
    }
    let upload_total: usize = uploads.iter().map(Vec::len).sum();
    let upload_max = uploads
        .iter()
        .map(Vec::len)
        .max()
        .ok_or("missing uploads")?;
    let upload_regular = uploads[if case.noise_owner == Some(0) { 1 } else { 0 }].len();
    let t = Instant::now();
    let output = evaluate(workload, &uploads, noise)?;
    let eval_s = t.elapsed().as_secs_f64();
    let t = Instant::now();
    let observed = holder.release(workload, &output)?;
    let decrypt_s = t.elapsed().as_secs_f64();
    let online_s = online.elapsed().as_secs_f64();
    if &observed != reference {
        return Err(format!(
            "{}: expected {reference:?}, decrypted {observed:?}",
            workload.name()
        )
        .into());
    }
    let avg = encryption.iter().sum::<f64>() / clients as f64;
    let max = encryption.iter().copied().fold(0.0, f64::max);
    let bits = match workload {
        Workload::Selection(d) => d,
        Workload::Distinct(_) => 8,
        Workload::Gaussian { bits, .. } => bits as usize,
        Workload::Lcb {
            bits, coordinates, ..
        } => bits as usize * coordinates,
    };
    // A quoted JSON array keeps vector releases in a single CSV field.
    fn release_field(values: &[i64]) -> String {
        if values.len() == 1 {
            values[0].to_string()
        } else {
            format!("\"{values:?}\"")
        }
    }
    let method = match workload {
        Workload::Distinct(m) => m.name(),
        _ => "",
    };
    let release_width = match workload {
        Workload::Lcb { word_bits, .. } => word_bits.to_string(),
        _ => String::new(),
    };
    let ownership = match (workload, case.noise_owner) {
        (Workload::Lcb { .. }, _) => "per_round",
        (_, Some(_)) => "designated_holder",
        _ => "public_preflight",
    };
    writeln!(csv, "{},{clients},{},{bits},{},{},{avg:.9},{max:.9},{upload_regular},{eval_s:.9},{decrypt_s:.9},{online_s:.9},{},{},{},{upload_total},{upload_max},{method},{release_width},{ownership},{}", workload.name(), workload.candidates(), release_field(reference), release_field(&observed), output.len(), peak_rss_kib()?, case.id, upload_total + output.len())?;
    for (id, (elapsed, upload)) in encryption.iter().zip(&uploads).enumerate() {
        writeln!(
            client_csv,
            "{},{},{clients},{},{method},{id},{},{elapsed:.9},{}",
            case.id,
            workload.name(),
            workload.candidates(),
            case.client_noise(id).len(),
            upload.len()
        )?;
    }
    client_csv.flush()?;
    csv.flush()?;
    println!(
        "{} {method} n={clients}: verified {} release value(s), eval {eval_s:.3}s",
        workload.name(),
        observed.len()
    );
    Ok(())
}

fn client_cases(n: usize) -> [(usize, Workload); 3] {
    [
        (n, Workload::Distinct(Method::Bitonic)),
        (n, Workload::Selection(4)),
        (n, Workload::Selection(8)),
    ]
}

fn main() -> Result<()> {
    let args: Vec<_> = std::env::args().skip(1).collect();
    let usage = "usage: fhe-baseline NEW_OUTPUT_DIRECTORY [--distinct-method bitonic_sort|byte_presence|both] [clients N | selection CLIENTS CANDIDATES | distinct CLIENTS | fixtures FILE ...]";
    let out = Path::new(args.first().ok_or(usage)?);
    let (methods, options) = match &args[1..] {
        [flag, method, rest @ ..] if flag == "--distinct-method" => {
            let methods: &[Method] = match method.as_str() {
                "bitonic_sort" => &[Method::Bitonic],
                "byte_presence" => &[Method::BytePresence],
                "both" => &[Method::Bitonic, Method::BytePresence],
                _ => return Err("unknown distinct method".into()),
            };
            (methods, rest)
        }
        rest if rest.first().is_some_and(|s| s == "fixtures") => {
            (&[Method::Bitonic, Method::BytePresence][..], rest)
        }
        rest => (&[Method::Bitonic][..], rest),
    };
    let cases = match options {
        [kind, files @ ..] if kind == "fixtures" && !files.is_empty() => files
            .iter()
            .map(|file| fixture::load(Path::new(file)))
            .collect::<Result<Vec<_>>>()?,
        options => {
            let grid = match options {
                [] => [4, 8].into_iter().flat_map(client_cases).collect(),
                [kind, n] if kind == "clients" => client_cases(n.parse()?).to_vec(),
                [kind, n, d] if kind == "selection" => {
                    vec![(n.parse()?, Workload::Selection(d.parse()?))]
                }
                [kind, n] if kind == "distinct" => {
                    vec![(n.parse()?, Workload::Distinct(Method::Bitonic))]
                }
                _ => return Err(usage.into()),
            };
            grid.into_iter()
                .map(|(n, w)| fixture::preflight(n, w))
                .collect::<Result<Vec<_>>>()?
        }
    };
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
    writeln!(csv, "workload,clients,candidates,input_bits,reference,observed,client_enc_avg_s,client_enc_max_s,upload_bytes_per_client,eval_s,decrypt_s,online_s,output_bytes,peak_rss_kib,fixture_id,upload_bytes_total,upload_bytes_max,distinct_circuit,lcb_word_bits,noise_ownership,online_payload_bytes")?;
    let mut client_csv = File::create(out.join("clients.csv"))?;
    writeln!(client_csv, "fixture_id,workload,clients,candidates,distinct_circuit,client_id,noise_words,encrypt_s,upload_bytes")?;
    for mut case in cases {
        if matches!(case.workload, Workload::Distinct(_)) {
            for &method in methods {
                case.workload = Workload::Distinct(method);
                run_case(&case, &holder, &pk, &mut csv, &mut client_csv)?;
            }
        } else {
            run_case(&case, &holder, &pk, &mut csv, &mut client_csv)?;
        }
    }
    Ok(())
}
