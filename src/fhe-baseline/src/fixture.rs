use std::fs;
use std::path::Path;

use crate::{distinct, selection, Result, Workload};

pub struct Case {
    pub workload: Workload,
    pub rows: Vec<Vec<u8>>,
    pub noise: Vec<i16>,
    pub noise_owner: Option<usize>,
    pub expected: i16,
    pub id: String,
}

pub fn preflight(clients: usize, workload: Workload) -> Result<Case> {
    if !(2..=16).contains(&clients) || matches!(workload, Workload::Selection(d) if !(2..=8).contains(&d)) {
        return Err("supported preflight sizes: 2..=16 clients, 2..=8 candidates".into());
    }
    let (rows, noise, expected) = match workload {
        Workload::Selection(d) => {
            let (votes, noise) = selection::fixture(clients, d);
            let expected = selection::reference(&votes, &noise).into();
            (votes, noise.into_iter().map(i16::from).collect(), expected)
        }
        Workload::Distinct => {
            let (values, noise) = distinct::fixture(clients);
            let expected = distinct::reference(&values, noise);
            (values.into_iter().map(|v| vec![v]).collect(), vec![noise.into()], expected)
        }
    };
    Ok(Case { workload, rows, noise, expected, noise_owner: None, id: String::new() })
}

pub fn load(path: &Path) -> Result<Case> {
    let contents = fs::read_to_string(path)?;
    parse(&contents, path).map_err(|err| format!("{}: {err}", path.display()).into())
}

fn parse(contents: &str, path: &Path) -> Result<Case> {
    let mut lines = contents.lines();
    if lines.next() != Some("are-comparison-v1") {
        return Err("unsupported fixture version".into());
    }
    let header: Vec<_> = lines.next().ok_or("missing header")?.split_whitespace().collect();
    let [name, n, d, owner, expected] = header.as_slice() else {
        return Err("expected workload, client count, candidate count, owner and release".into());
    };
    let n: usize = n.parse()?;
    let d: usize = d.parse()?;
    let owner: usize = owner.parse()?;
    let expected: i16 = expected.parse()?;
    let noise: Vec<i16> = lines.next().ok_or("missing noise")?.split_whitespace()
        .map(str::parse).collect::<std::result::Result<_, _>>()?;
    let rows: Vec<Vec<u8>> = lines.map(|line| line.split_whitespace().map(str::parse).collect())
        .collect::<std::result::Result<_, _>>()?;
    if n != rows.len() || n < 2 || owner >= n {
        return Err("inconsistent client count or noise owner".into());
    }
    let (workload, reference) = match *name {
        "selection" => {
            if n > 768 || !(2..=256).contains(&d) || noise.len() != d
                || rows.iter().any(|row| row.len() != d || row.iter().any(|&v| v > 1))
            {
                return Err("selection requires 2..=768 clients, 2..=256 candidates and binary rows".into());
            }
            let codes: Vec<u8> = noise.iter().copied().map(u8::try_from)
                .collect::<std::result::Result<_, _>>()?;
            (Workload::Selection(d), i16::from(selection::reference(&rows, &codes)))
        }
        "distinct" => {
            if d != 0 || !n.is_power_of_two() || noise.len() != 1 || rows.iter().any(|row| row.len() != 1) {
                return Err("distinct requires a power-of-two number of byte rows and one signed noise code".into());
            }
            let values: Vec<u8> = rows.iter().map(|row| row[0]).collect();
            (Workload::Distinct, distinct::reference(&values, i8::try_from(noise[0])?))
        }
        _ => return Err("unsupported workload".into()),
    };
    if reference != expected {
        return Err("expected release disagrees with the plaintext reference".into());
    }
    let id = path.file_stem().and_then(|stem| stem.to_str()).ok_or("invalid fixture filename")?;
    if !id.bytes().all(|byte| byte.is_ascii_alphanumeric() || byte == b'-' || byte == b'_') {
        return Err("fixture filename must use alphanumeric characters, hyphens or underscores".into());
    }
    Ok(Case { workload, rows, noise, expected, noise_owner: Some(owner), id: id.to_owned() })
}
