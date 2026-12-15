"""Workload noise for shared fixtures and live MPC holders (epsilon = 1)."""

import math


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
    # ln(2) < 7/10 and ln(4/3) < 3/10 in the prefix tail bound.
    exponent = 7 * (41 + (rounds * coordinates).bit_length()) + 3 * height
    tail = (2 * scale * exponent + 9) // 10
    width = 1 + (rounds * ((1 << data_bits) - 1) + tail).bit_length()
    if width > WORD_BITS:
        raise ValueError("LCB release exceeds the 64-bit MPC ring")
    return width


def bernoulli_exp(rng, numerator, denominator):
    """Return True with probability exp(-numerator / denominator) using integer draws."""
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


def discrete_gaussian(rng, clients, bit_width):
    sensitivity = (1 << bit_width) - 1
    target = sensitivity ** 2 * (5 + 14 * (clients - 1).bit_length())
    sigma = math.isqrt((target - 1) // 5) + 1
    while True:
        draw = discrete_laplace(rng, sigma)
        if bernoulli_exp(rng, (abs(draw) - sigma) ** 2, 2 * sigma ** 2):
            limit = clients * sensitivity
            return min(limit, max(-limit, draw))


def _quantize(value, lower, upper):
    rounded = math.copysign(math.floor(abs(value) + 0.5), value)
    return int(min(upper, max(lower, rounded)))


def biased_gumbel(rng):
    u = rng.uniform(1e-12, 1.0)
    return _quantize(128 - 2 * math.log(-math.log(u)), 0, 255) if u < 1.0 else 255


def rounded_laplace(rng, bit_width):
    half = 1 << (bit_width - 1)
    return _quantize(rng.choice((-1, 1)) * rng.expovariate(1.0), -half, half - 1)
