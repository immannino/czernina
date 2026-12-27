#!/bin/sh
# Check, lint, test and run every example. Run from the repository root.
set -eu
export PATH="$HOME/.blood/bin:$PATH"

blood pkg fetch
blood check
blood lint
blood test
python3 .github/scripts/check-docs.py
cd examples
for example in quickstart analytics ledger errors stream service; do
  blood run "$example.main"
done
