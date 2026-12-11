use std::collections::BTreeSet;

use tfhe::prelude::*;
use tfhe::{FheInt16, FheUint16, FheUint8};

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

#[derive(Clone, Copy)]
pub enum Method {
    Bitonic,
    BytePresence,
}

impl Method {
    pub fn name(self) -> &'static str {
        match self {
            Self::Bitonic => "bitonic_sort",
            Self::BytePresence => "byte_presence",
        }
    }
}

pub fn count(mut values: Vec<FheUint8>, method: Method) -> FheInt16 {
    match method {
        Method::Bitonic => {
            // Repeating the last value preserves the count for odd-sized preflights.
            values.resize(
                values.len().next_power_of_two(),
                values.last().unwrap().clone(),
            );
            let mut span = 2;
            while span <= values.len() {
                let mut stride = span / 2;
                while stride > 0 {
                    for i in 0..values.len() {
                        let j = i ^ stride;
                        if j <= i {
                            continue;
                        }
                        let a = &values[i];
                        let b = &values[j];
                        let swap = if i & span == 0 { a.gt(b) } else { a.lt(b) };
                        let left = swap.if_then_else(b, a);
                        let right = swap.if_then_else(a, b);
                        values[i] = left;
                        values[j] = right;
                    }
                    stride /= 2;
                }
                span *= 2;
            }
            let changes: Vec<_> = values
                .windows(2)
                .map(|w| FheUint8::cast_from(w[0].ne(&w[1])))
                .collect();
            // At most 255 adjacent changes among unsigned bytes.
            let additional: FheUint8 = changes.iter().sum();
            FheInt16::cast_from(additional) + 1i16
        }
        Method::BytePresence => {
            // The high nibble chooses one of 16 masks. The low nibble sets
            // one of its 16 bits. Both methods take one encrypted data byte per client.
            let zero = FheUint16::encrypt_trivial(0u16);
            let one = FheUint16::encrypt_trivial(1u16);
            let mut masks = vec![zero.clone(); 16];
            for value in values {
                let high = &value >> 4u8;
                let bit = &one << (&value & 15u8);
                for (bucket, mask) in masks.iter_mut().enumerate() {
                    *mask |= high.eq(bucket as u8).if_then_else(&bit, &zero);
                }
            }
            let counts: Vec<_> = masks
                .iter()
                .map(|mask| FheInt16::cast_from(mask.count_ones()))
                .collect();
            counts.iter().sum()
        }
    }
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
