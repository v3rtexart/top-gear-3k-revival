#!/bin/sh
# regenerate port/src from the ROM and profiles
cd "$(dirname "$0")/.." && python3 tools/decomp.py "rom/Top Gear 3000 (U) [!].smc" out/entries.json out/stats.json out/entry_dd.txt port/names.txt port/src out/dyn1.txt out/dyn2.txt out/dyn3.txt out/dyn_suite.txt
