use std::{fs, path::Path};

use crate::{distinct, selection, Result, Workload};
use distinct::Method;

pub struct Case {
    pub workload: Workload,
    pub rows: Vec<Vec<u32>>,
    pub noise: Vec<i64>,
    pub noise_owner: Option<usize>,
    pub expected: Vec<i64>,
    pub id: String,
}

impl Case {
    pub fn client_noise(&self, client: usize) -> &[i64] {
        match self.workload {
            Workload::Lcb { coordinates, .. } => {
                &self.noise[client * coordinates..(client + 1) * coordinates]
            }
            _ if self.noise_owner == Some(client) => &self.noise,
            _ => &[],
        }
    }
}

pub fn preflight(clients: usize, workload: Workload) -> Result<Case> {
    if !(2..=16).contains(&clients)
        || matches!(workload, Workload::Selection(d) if !(2..=8).contains(&d))
    {
        return Err("supported preflight sizes: 2..=16 clients, 2..=8 candidates".into());
    }
    let (rows, noise, expected) = match workload {
        Workload::Selection(d) => {
            let (votes, noise) = selection::fixture(clients, d);
            let expected = i64::from(selection::reference(&votes, &noise));
            (votes, noise, expected)
        }
        Workload::Distinct(_) => {
            let (values, noise) = distinct::fixture(clients);
            let expected = i64::from(distinct::reference(&values, noise));
            (
                values.into_iter().map(|v| vec![u32::from(v)]).collect(),
                vec![i64::from(noise)],
                expected,
            )
        }
        _ => return Err("use shared fixtures for Gaussian sum and LCB".into()),
    };
    Ok(Case {
        workload,
        rows,
        noise,
        expected: vec![expected],
        noise_owner: None,
        id: String::new(),
    })
}

pub fn load(path: &Path) -> Result<Case> {
    let contents = fs::read_to_string(path)?;
    parse(&contents, path).map_err(|err| format!("{}: {err}", path.display()).into())
}

fn bits(x: u128) -> u32 {
    u128::BITS - x.leading_zeros()
}

fn lcb_word_bits(
    version: &str,
    n: usize,
    c: usize,
    k: u32,
    header: &mut std::str::SplitWhitespace<'_>,
) -> Result<u32> {
    let rounds = n as u128;
    let height = u128::from(bits(rounds));
    let pairs_bits = u128::from(bits(rounds * c as u128));
    let max_value = (1u128 << k) - 1;
    let scale = height * c as u128 * max_value;
    // Same public tail bound as scripts/fixtures/noise.py. V2 used an earlier bound.
    let tail = (2 * scale * (7 * (41 + pairs_bits) + 3 * height)).div_ceil(10);
    let minimum = 1 + bits(rounds * max_value + tail);
    let width = match version {
        "are-comparison-v1" => minimum,
        "lcb-discrete-v2" => 1 + bits(rounds * max_value + 2 * scale * (41 + pairs_bits + height)),
        "lcb-discrete-v3" => header.next().ok_or("missing LCB release width")?.parse()?,
        _ => return Err("unknown LCB fixture version".into()),
    };
    if !(minimum..=64).contains(&width) {
        return Err("invalid LCB release width".into());
    }
    Ok(width)
}

fn parse(contents: &str, path: &Path) -> Result<Case> {
    let mut lines = contents.lines();
    let version = lines.next().ok_or("missing version")?;
    let mut header = lines.next().ok_or("missing header")?.split_whitespace();
    let name = header.next().ok_or("missing workload")?;
    let n: usize = header.next().ok_or("missing client count")?.parse()?;
    let d: usize = header.next().ok_or("missing dimension")?.parse()?;
    let owner: usize = header.next().ok_or("missing noise owner")?.parse()?;
    let noise = lines
        .next()
        .ok_or("missing noise")?
        .split_whitespace()
        .map(str::parse)
        .collect::<std::result::Result<Vec<i64>, _>>()?;
    let rows: Vec<Vec<u32>> = lines
        .map(|line| line.split_whitespace().map(str::parse).collect())
        .collect::<std::result::Result<_, _>>()?;
    if n != rows.len() || n < 2 || owner >= n {
        return Err("invalid client count or noise owner".into());
    }
    if name != "lcb" && version != "are-comparison-v1" {
        return Err("unknown fixture version".into());
    }
    let k: u32 = if matches!(name, "gausssum" | "lcb") {
        header.next().ok_or("missing input width")?.parse()?
    } else {
        8
    };
    if !(1..=30).contains(&k) {
        return Err("invalid input width".into());
    }
    let max_value = (1u32 << k) - 1;
    let workload = match name {
        "selection" if (2..=256).contains(&d) && n <= (u32::MAX - 255) as usize => {
            Workload::Selection(d)
        }
        "distinct" if d == 0 && n.is_power_of_two() => Workload::Distinct(Method::BytePresence),
        "gausssum" if d == 0 => {
            let limit = n as u128 * u128::from(max_value);
            if bits(limit) > 61 {
                return Err("Gaussian sum exceeds the shared MPC range".into());
            }
            Workload::Gaussian {
                bits: k,
                limit: limit as i64,
            }
        }
        "lcb" if d > 0 => {
            let c = d
                .checked_mul(d)
                .and_then(|v| v.checked_add(d))
                .ok_or("LCB dimension overflow")?;
            if n.checked_mul(c) != Some(noise.len()) {
                return Err("wrong number of LCB node draws".into());
            }
            Workload::Lcb {
                bits: k,
                coordinates: c,
                word_bits: lcb_word_bits(version, n, c, k, &mut header)?,
            }
        }
        _ => return Err("invalid workload or dimensions".into()),
    };
    let expected = header
        .map(str::parse)
        .collect::<std::result::Result<Vec<i64>, _>>()?;
    let row_width = match workload {
        Workload::Selection(d) => d,
        Workload::Lcb { coordinates, .. } => coordinates,
        _ => 1,
    };
    let data_max = if name == "selection" { 1 } else { max_value };
    if rows
        .iter()
        .any(|r| r.len() != row_width || r.iter().any(|&v| v > data_max))
    {
        return Err("invalid input row".into());
    }
    let (count, low, high) = match workload {
        Workload::Selection(d) => (d, 0, 255),
        Workload::Distinct(_) => (1, -128, 127),
        Workload::Gaussian { limit, .. } => (1, -limit, limit),
        Workload::Lcb { word_bits, .. } => {
            let w = if version == "are-comparison-v1" {
                k
            } else {
                word_bits
            };
            let max = i64::MAX >> (64 - w);
            (n * row_width, -max - 1, max)
        }
    };
    if noise.len() != count || noise.iter().any(|z| !(low..=high).contains(z)) {
        return Err("invalid noise".into());
    }
    let reference = match workload {
        Workload::Selection(_) => vec![i64::from(selection::reference(&rows, &noise))],
        Workload::Distinct(_) => vec![i64::from(distinct::reference(
            &rows.iter().map(|r| r[0] as u8).collect::<Vec<_>>(),
            noise[0] as i8,
        ))],
        Workload::Gaussian { limit, .. } => {
            vec![(rows.iter().map(|r| i64::from(r[0])).sum::<i64>() + noise[0]).clamp(0, limit)]
        }
        Workload::Lcb {
            coordinates,
            word_bits,
            ..
        } => {
            let mut totals = vec![0i64; coordinates];
            let mut prefixes = Vec::with_capacity(noise.len());
            for (i, row) in rows.iter().enumerate() {
                for (j, &value) in row.iter().enumerate() {
                    totals[j] = totals[j].wrapping_add(i64::from(value));
                    let mut sum = totals[j];
                    let mut t = i + 1;
                    while t > 0 {
                        sum = sum.wrapping_add(noise[(t - 1) * coordinates + j]);
                        t &= t - 1;
                    }
                    prefixes.push((sum << (64 - word_bits)) >> (64 - word_bits));
                }
            }
            prefixes
        }
    };
    if reference != expected {
        return Err("expected release disagrees with plaintext reference".into());
    }
    let id = path
        .file_stem()
        .and_then(|s| s.to_str())
        .ok_or("invalid fixture filename")?;
    if !id
        .bytes()
        .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
    {
        return Err("invalid fixture filename".into());
    }
    Ok(Case {
        workload,
        rows,
        noise,
        noise_owner: Some(owner),
        expected,
        id: id.to_owned(),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn read(text: &str) -> Result<Case> {
        parse(text, Path::new("example.txt"))
    }

    #[test]
    fn selection_1024_votes_plus_noise_does_not_wrap() {
        let text = format!(
            "are-comparison-v1\nselection 1024 2 1023 0\n255 255\n{}0 1\n",
            "1 0\n".repeat(1023)
        );
        let case = read(&text).unwrap();
        assert_eq!(case.expected, [0]);
        assert!(case.client_noise(0).is_empty());
        assert_eq!(case.client_noise(1023), [255, 255]);
    }

    #[test]
    fn fenwick_noise_belongs_to_each_round() {
        let case = read(
            "lcb-discrete-v3\nlcb 3 1 1 2 16 -1 0 3 -2 9 -2\n-2 -2 0 -5 4 -1\n1 2\n2 1\n2 1\n",
        )
        .unwrap();
        assert_eq!(case.client_noise(0), [-2, -2]);
        assert_eq!(case.client_noise(1), [0, -5]);
        assert_eq!(case.client_noise(2), [4, -1]);
        let mut explicit = "22".split_whitespace();
        assert_eq!(
            lcb_word_bits("lcb-discrete-v3", 1024, 6, 8, &mut explicit).unwrap(),
            22
        );
        assert!(lcb_word_bits("lcb-discrete-v3", 1024, 6, 8, &mut "8".split_whitespace()).is_err());
    }

    #[test]
    fn legacy_and_v2_fixtures_replay_at_their_public_width() {
        for version in ["are-comparison-v1", "lcb-discrete-v2"] {
            let text = format!("{version}\nlcb 2 1 0 8 0 -1 1 0\n0 -1 0 0\n0 0\n1 0\n");
            assert_eq!(read(&text).unwrap().expected, [0, -1, 1, 0]);
        }
    }

    #[test]
    fn checks_gaussian_clamps_and_declared_release() {
        let text = "are-comparison-v1\ngausssum 2 0 1 17 262142\n100000\n70000\n131071\n";
        assert_eq!(read(text).unwrap().client_noise(1), [100000]);
        assert!(read(&text.replace("262142", "300000")).is_err());
    }
}
