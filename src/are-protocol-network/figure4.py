"""Build Figure 4 from public circuit partitions. No network or input data required."""
import argparse
import csv
from pathlib import Path
import subprocess

import matplotlib.pyplot as plt
from matplotlib.ticker import MaxNLocator, NullLocator, StrMethodFormatter

ROOT = Path(__file__).resolve().parent
SIZES = (8, 16, 32, 64, 128)
CIRCUITS = {
    "gausssum": ("Gaussian sum", 2),
    "select": ("DP selection", 8),
    "distinct": ("Distinct elements", 2),
    "lcb": ("Linear contextual bandits", 2),
}
STRATEGIES = {
    "topo_bal": ("Topological balanced", "#2196F3"),
    "nonxor_bal": ("Non-XOR balanced", "#4CAF50"),
    "min_max_in": ("Min-max boundary", "#FF6F00"),
}


def counts(setup):
    for circuit, (_, d) in CIRCUITS.items():
        for n in SIZES:
            output = subprocess.check_output(
                [setup, "--partition-stats", "--circuit", circuit, "--clients", str(n),
                 "--D", str(d), "--K", "8"], text=True)
            values = {key: int(value) for key, value in csv.reader(output.splitlines())}
            if values.keys() != STRATEGIES.keys():
                raise ValueError(f"Unexpected partition statistics for {circuit} at {n}")
            yield {"circuit": circuit, "clients": n, **values}


def plot(rows):
    fig, axes = plt.subplots(2, 2, figsize=(11, 7))
    for ax, (circuit, (label, _)) in zip(axes.flat, CIRCUITS.items()):
        data = {row["clients"]: row for row in rows if row["circuit"] == circuit}
        for key, (name, color) in STRATEGIES.items():
            ax.plot(SIZES, [data[n][key] for n in SIZES], "o-", color=color,
                    label=name, linewidth=2.2, markersize=7)
        ax.set_xscale("log", base=2)
        ax.set_xticks(SIZES, labels=SIZES)
        if circuit == "lcb":
            ax.set_yscale("log")
            ax.yaxis.set_minor_locator(NullLocator())
            ax.yaxis.set_major_formatter(StrMethodFormatter("{x:.0f}"))
        if circuit == "select":
            low, high = ax.get_ylim()
            ax.set_ylim(top=high + 0.45 * (high - low))
        ax.yaxis.set_major_locator(MaxNLocator(5, integer=True))
        ax.set_ylabel("Boundary wires (worst client)", fontsize=14)
        ax.set_xlabel("Number of clients (N)", fontsize=14)
        ax.text(0.5, -0.32, label, transform=ax.transAxes, ha="center", va="top",
                fontsize=14, fontweight="bold")
        ax.tick_params(labelsize=12)
        ax.grid(True, which="both", alpha=0.3)
        ax.legend(fontsize=12, loc="best", framealpha=0.9)
    fig.subplots_adjust(left=0.08, right=0.98, top=0.93, bottom=0.15, hspace=0.58, wspace=0.26)
    return fig


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--setup", type=Path, default=ROOT / "bin/setup")
    parser.add_argument("--out", type=Path, default=ROOT / "benchmark")
    args = parser.parse_args()
    rows = list(counts(args.setup))
    args.out.mkdir(parents=True, exist_ok=True)
    with (args.out / "figure4.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=rows[0], lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    fig = plot(rows)
    fig.savefig(args.out / "figure4.pdf")
    fig.savefig(args.out / "circuit-split-strategies.png", dpi=220)


if __name__ == "__main__":
    main()
