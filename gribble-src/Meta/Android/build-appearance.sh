#!/bin/bash
set -eu
cd "$(dirname "$0")"
export LADYBIRD_LINKS_AK=1 CARGO_TARGET_DIR="$PWD/app/app/build/blocker"
cargo build --manifest-path appearance/Cargo.toml --locked --release --target aarch64-linux-android
