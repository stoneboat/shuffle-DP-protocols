#!/usr/bin/env bash
# Set up the ARE notebook environment and register its kernel on PACE.
set -euo pipefail

env_dir=/tmp/python-venv/shuffle-dp-are
env_python="$env_dir/bin/python"
kernel_name=shuffle-dp-are

module load anaconda3/2023.03
export PYTHONNOUSERSITE=1 PYTHONDONTWRITEBYTECODE=1
export XDG_CACHE_HOME="$env_dir/cache"
export MPLCONFIGDIR="$env_dir/matplotlib"
export IPYTHONDIR="$env_dir/ipython"
export JUPYTER_RUNTIME_DIR="$env_dir/runtime"

if [[ ! -x "$env_python" ]]; then
    python -m venv --without-pip --system-site-packages "$env_dir"
fi
mkdir -p "$XDG_CACHE_HOME" "$MPLCONFIGDIR" "$IPYTHONDIR" "$JUPYTER_RUNTIME_DIR"

"$env_python" -c 'import ipykernel, matplotlib, numpy, pandas'
"$env_python" -m ipykernel install --prefix "$env_dir" \
    --name "$kernel_name" --display-name 'Python (Shuffle DP ARE)' \
    --env PYTHONNOUSERSITE "$PYTHONNOUSERSITE" \
    --env PYTHONDONTWRITEBYTECODE "$PYTHONDONTWRITEBYTECODE" \
    --env XDG_CACHE_HOME "$XDG_CACHE_HOME" \
    --env MPLCONFIGDIR "$MPLCONFIGDIR" \
    --env IPYTHONDIR "$IPYTHONDIR" \
    --env JUPYTER_RUNTIME_DIR "$JUPYTER_RUNTIME_DIR"

# Make the kernel discoverable by Jupyter and VS Code with only the spec in home.
user_jupyter_dir=$(env -u JUPYTER_DATA_DIR "$env_python" -c \
    'from jupyter_core.paths import jupyter_data_dir; print(jupyter_data_dir())')
kernel_dir="$user_jupyter_dir/kernels/$kernel_name"
mkdir -p "$kernel_dir"
install -m 644 "$env_dir/share/jupyter/kernels/$kernel_name/kernel.json" "$kernel_dir/kernel.json"

printf 'Notebook interpreter: %s\nJupyter kernel: Python (Shuffle DP ARE)\n' "$env_python"
