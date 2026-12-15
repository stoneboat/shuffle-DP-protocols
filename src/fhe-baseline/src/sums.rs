// Gaussian sum and continual release use the same compact client input format:
// unsigned data words followed by that client's signed noise words.
use tfhe::prelude::*;
use tfhe::{
    CompactCiphertextListBuilder, CompactCiphertextListExpander, FheInt, FheInt16, FheInt32,
    FheInt64, FheInt8, FheIntId, FheUint16, FheUint32, FheUint8,
};

use crate::{unpack, Result};

pub fn pack(
    list: &mut CompactCiphertextListBuilder,
    row: &[u32],
    bits: u32,
    noise: &[i64],
    noise_bits: u32,
) {
    for &v in row {
        match bits {
            1..=8 => list.push(v as u8),
            9..=16 => list.push(v as u16),
            _ => list.push(v),
        };
    }
    for &z in noise {
        match noise_bits {
            1..=8 => list.push(z as i8),
            9..=16 => list.push(z as i16),
            17..=32 => list.push(z as i32),
            _ => list.push(z),
        };
    }
}

fn data<Id: FheIntId>(
    row: &CompactCiphertextListExpander,
    j: usize,
    bits: u32,
) -> Result<FheInt<Id>> {
    Ok(match bits {
        1..=8 => FheInt::cast_from(row.get::<FheUint8>(j)?.ok_or("missing byte")?),
        9..=16 => FheInt::cast_from(row.get::<FheUint16>(j)?.ok_or("missing 16-bit data")?),
        _ => FheInt::cast_from(row.get::<FheUint32>(j)?.ok_or("missing 32-bit data")?),
    })
}

fn noise<Id: FheIntId>(
    row: &CompactCiphertextListExpander,
    j: usize,
    bits: u32,
) -> Result<FheInt<Id>> {
    Ok(match bits {
        1..=8 => FheInt::cast_from(row.get::<FheInt8>(j)?.ok_or("missing byte noise")?),
        9..=16 => FheInt::cast_from(row.get::<FheInt16>(j)?.ok_or("missing 16-bit noise")?),
        17..=32 => FheInt::cast_from(row.get::<FheInt32>(j)?.ok_or("missing 32-bit noise")?),
        _ => FheInt::cast_from(row.get::<FheInt64>(j)?.ok_or("missing 64-bit noise")?),
    })
}

pub fn gaussian_noise_bits(limit: i64) -> u32 {
    (limit.ilog2() + 2).max(8)
}

pub fn gaussian<Id: FheIntId>(
    uploads: &[Vec<u8>],
    owner: usize,
    bits: u32,
    limit: i64,
) -> Result<FheInt<Id>> {
    let mut terms = Vec::with_capacity(uploads.len() + 1);
    for (i, wire) in uploads.iter().enumerate() {
        let row = unpack(wire, 1 + usize::from(i == owner))?;
        terms.push(data(&row, 0, bits)?);
        if i == owner {
            terms.push(noise(&row, 1, gaussian_noise_bits(limit))?);
        }
    }
    let total: FheInt<Id> = terms.iter().sum();
    Ok(total.max(0i64).min(limit))
}

pub fn lcb<Id: FheIntId>(
    uploads: &[Vec<u8>],
    bits: u32,
    coordinates: usize,
    word_bits: u32,
    normalize: impl Fn(FheInt<Id>) -> FheInt<Id>,
) -> Result<Vec<FheInt<Id>>> {
    let mut totals: Vec<FheInt<Id>> = Vec::new();
    let mut node_covers: Vec<Vec<FheInt<Id>>> = Vec::with_capacity(uploads.len());
    let mut outputs = Vec::with_capacity(uploads.len() * coordinates);
    for (i, wire) in uploads.iter().enumerate() {
        let row = unpack(wire, 2 * coordinates)?;
        let parent = (i + 1) & i;
        let mut cover = Vec::with_capacity(coordinates);
        for j in 0..coordinates {
            let value = data(&row, j, bits)?;
            if i == 0 {
                totals.push(value);
            } else {
                totals[j] += &value;
            }
            let mut z = noise(&row, coordinates + j, word_bits)?;
            if parent > 0 {
                z += &node_covers[parent - 1][j];
            }
            // The key holder receives only the signed public-width release.
            outputs.push(normalize(&totals[j] + &z));
            cover.push(z);
        }
        node_covers.push(cover);
    }
    Ok(outputs)
}
