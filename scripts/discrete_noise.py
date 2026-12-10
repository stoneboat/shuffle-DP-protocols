"""Integer noise for the ARE and MPC workloads (epsilon = 1)."""

WORD_BITS = 64


def signed_word(value, width=WORD_BITS):
    half = 1 << (width - 1)
    return (value + half) % (2 * half) - half


def lcb_scale(rounds, coordinates, data_bits):
    if rounds < 1 or coordinates < 1 or not 1 <= data_bits <= 30:
        raise ValueError("invalid LCB dimensions")
    # A replacement affects at most bit_length(T) nodes in each coordinate.
    return rounds.bit_length() * coordinates * ((1 << data_bits) - 1)


def lcb_word_bits(rounds, coordinates, data_bits):
    scale = lcb_scale(rounds, coordinates, data_bits)
    # At epsilon=1, the public range below retains all integer prefixes except
    # with probability < 2^-40. Modulo reduction preserves DP at every width.
    height = rounds.bit_length()
    tail = 2 * scale * (41 + (rounds * coordinates).bit_length() + height)
    width = 1 + (rounds * ((1 << data_bits) - 1) + tail).bit_length()
    if width > WORD_BITS:
        raise ValueError("LCB release exceeds the 64-bit MPC ring")
    return width


def bernoulli_exp(rng, numerator, denominator):
    while numerator > denominator:
        if not bernoulli_exp(rng, 1, 1):
            return False
        numerator -= denominator
    bound = denominator
    accept = True
    while rng.randrange(bound) < numerator:
        accept = not accept
        bound += denominator
    return accept


def discrete_laplace(rng, scale):
    """Sample an integer with mass proportional to exp(-abs(z)/scale), CKS Alg. 2."""
    if scale < 1:
        raise ValueError("expected a positive integer scale")
    while True:
        magnitude = rng.randrange(scale)
        if not bernoulli_exp(rng, magnitude, scale):
            continue
        while bernoulli_exp(rng, 1, 1):
            magnitude += scale
        if rng.randrange(2):
            if magnitude == 0:
                continue
            return -magnitude
        return magnitude
