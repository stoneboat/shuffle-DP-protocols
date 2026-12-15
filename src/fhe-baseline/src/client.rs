use tfhe::{CompactCiphertextList, CompactPublicKey};

use crate::{sums, Result, Workload};

// Each invocation models a different client. Its upload contains only its own compact list.
pub fn encrypt(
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
