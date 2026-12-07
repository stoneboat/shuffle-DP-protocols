use std::collections::BTreeSet;

use tfhe::prelude::*;
use tfhe::{FheInt16, FheUint8};

pub fn fixture(clients: usize) -> (Vec<u8>, i8) {
    assert!((2..=255).contains(&clients));
    // Duplicates, both domain endpoints, and values on either side of 127.
    let inputs = [
        0, 255, 255, 101, 0, 127, 128, 101, 4, 5, 7, 5, 128, 0, 255, 66,
    ];
    let values = (0..clients).map(|i| inputs[i % inputs.len()]).collect();
    (values, -4)
}

pub fn reference(values: &[u8], noise: i8) -> i16 {
    let unique = values.iter().collect::<BTreeSet<_>>().len();
    unique as i16 + i16::from(noise)
}

pub fn evaluate(values: &[FheUint8], noise: i8) -> FheInt16 {
    assert!((2..=255).contains(&values.len()));
    // For small batches, compare each element to all its predecessors.
    // The schedule depends only on the public length, and no sort or 256-bin
    // encrypted histogram is required. The first element always contributes 1.
    let additional: FheUint8 = (1..values.len())
        .map(|i| {
            let seen = values[..i]
                .iter()
                .map(|prev| values[i].eq(prev))
                .reduce(|a, b| a | b)
                .unwrap();
            FheUint8::cast_from(!seen)
        })
        .sum();
    // The ARE sort circuit counts distinct-1. Here the encrypted result
    // includes the +1 correction and interprets the fixed noise as signed.
    FheInt16::cast_from(additional) + (1 + i16::from(noise))
}

#[cfg(test)]
mod tests {
    use super::reference;

    #[test]
    fn signed_noise_and_byte_endpoints() {
        assert_eq!(reference(&[255, 255, 255, 255], -128), -127);
        assert_eq!(reference(&[0, 127, 128, 255], 127), 131);
    }
}
