#!/bin/bash

# http://redsymbol.net/articles/unofficial-bash-strict-mode/
set -euo pipefail
IFS=$'\n\t'

cd "$(dirname "$0")/.."

./scripts/build_linux.sh

echo
echo "Running app..."
./bin/app "$@"
