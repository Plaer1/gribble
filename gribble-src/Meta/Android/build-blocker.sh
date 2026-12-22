#!/bin/bash
set -eu
cd "$(dirname "$0")/../.."
export LADYBIRD_LINKS_AK=1
export CARGO_TARGET_DIR="$PWD/Meta/Android/app/app/build/blocker"
cargo build --locked --release --target aarch64-linux-android -p libweb_content_blocker_rust --features adblock/embedded-domain-resolver
