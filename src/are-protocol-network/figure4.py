"""Build Figure 4 from public circuit partitions. No network or input data required."""
import argparse
import csv
from pathlib import Path
import subprocess

import matplotlib.pyplot as plt
from matplotlib.ticker import MaxNLocator

ROOT = Path(__file__).resolve().parent
SIZES = (8, 16, 32, 64, 128)
CIRCUITS = {
    "gausssum": ("Gaussian sum", 2),
    "select": ("Selection", 8),
    "distinct": ("Distinct (byte presence)", 2),
    "lcb": ("Linear contextual bandits", 2),
}
STRATEGIES = {
    "topo_bal": ("Topological", "#2166ac", "o", "-"),
    "nonxor_bal": ("Non-XOR", "#228449", "s", "--"),
    "min_max_in": ("Min-max boundary", "#c34421", "D", "-."),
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
    fig, axes = plt.subplots(2, 2, figsize=(8, 5.5), sharex=True)
    for ax, (circuit, (label, _)) in zip(axes.flat, CIRCUITS.items()):
        data = [row for row in rows if row["circuit"] == circuit]
        for key, (name, color, marker, line) in STRATEGIES.items():
            ax.plot(SIZES, [row[key] for row in data], color=color, label=name,
                    marker=marker, linestyle=line, linewidth=1.8, markersize=5,
                    markerfacecolor="white" if key != "min_max_in" else color)
        ax.set_title(label, fontsize=12)
        ax.set_xscale("log", base=2)
        ax.set_xticks(SIZES, labels=SIZES)
        ax.tick_params(labelbottom=True)
        ax.yaxis.set_major_locator(MaxNLocator(5, integer=True))
        ax.margins(y=0.12)
        ax.grid(axis="y", alpha=0.25)
        ax.spines[["top", "right"]].set_visible(False)
    fig.legend(*axes.flat[0].get_legend_handles_labels(), loc="upper center", ncol=3, frameon=False)
    fig.supxlabel("Number of clients", fontsize=12)
    fig.supylabel("Maximum incoming boundary wires per client", fontsize=12)
    fig.tight_layout(rect=(0, 0, 1, 0.93))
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
    fig.savefig(args.out / "figure4.pdf", bbox_inches="tight")
    fig.savefig(args.out / "circuit-split-strategies.png", dpi=220, bbox_inches="tight")


if __name__ == "__main__":
    main()
