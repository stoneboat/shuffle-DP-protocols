use tfhe::prelude::*;
use tfhe::{FheUint, FheUint8, FheUintId};

// A one-hot vote per client and public, fixed eight-bit *biased* Gumbel inputs.
pub fn fixture(clients: usize, candidates: usize) -> (Vec<Vec<u32>>, Vec<i64>) {
    assert!((1..=255).contains(&clients) && (2..=8).contains(&candidates));
    let choices = [3, 1, 2, 1, 7, 6, 5, 1, 4, 1, 3, 2, 6, 0, 0, 7];
    let votes = (0..clients)
        .map(|i| {
            let mut ballot = vec![0; candidates];
            ballot[choices[i % choices.len()] % candidates] = 1;
            ballot
        })
        .collect();
    let noise = [129, 127, 130, 126, 128, 128, 129, 131][..candidates].to_vec();
    (votes, noise)
}

pub fn reference(votes: &[Vec<u32>], noise: &[i64]) -> u8 {
    let mut scores = noise.to_vec();
    for vote in votes {
        assert_eq!(vote.len(), scores.len());
        for (score, &bit) in scores.iter_mut().zip(vote) {
            *score += i64::from(bit);
        }
    }
    let maximum = scores.iter().max().expect("at least one candidate");
    scores.iter().position(|x| x == maximum).unwrap() as u8
}

pub fn evaluate<Id: FheUintId>(
    votes: &[Vec<FheUint8>],
    candidates: usize,
    add_noise: impl Fn(usize, FheUint<Id>) -> FheUint<Id>,
) -> FheUint8 {
    assert!(!votes.is_empty() && (2..=256).contains(&candidates));
    assert!(votes.iter().all(|vote| vote.len() == candidates));
    let score = |j: usize| {
        let count = if votes.len() <= 255 {
            let narrow: FheUint8 = votes.iter().map(|vote| &vote[j]).sum();
            FheUint::<Id>::cast_from(narrow)
        } else {
            let wide: Vec<_> = votes
                .iter()
                .map(|vote| FheUint::<Id>::cast_from(vote[j].clone()))
                .collect();
            wide.iter().sum()
        };
        add_noise(j, count)
    };
    let mut best_score = score(0);
    let mut best_idx = FheUint8::encrypt_trivial(0u8);
    for j in 1..candidates {
        let candidate_score = score(j);
        let wins = candidate_score.gt(&best_score);
        best_idx = wins.scalar_if_then_else(j as u8, &best_idx);
        if j + 1 < candidates {
            best_score = wins.if_then_else(&candidate_score, &best_score);
        }
    }
    best_idx
}

#[cfg(test)]
mod tests {
    use super::reference;

    #[test]
    fn argmax_tie_uses_first_index_and_scores_do_not_wrap() {
        let votes = vec![vec![1, 0], vec![0, 1]];
        assert_eq!(reference(&votes, &[255, 255]), 0);
        assert_eq!(reference(&votes, &[254, 255]), 1);
    }
}
