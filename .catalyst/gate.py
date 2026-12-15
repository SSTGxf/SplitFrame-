"""Reject missing benchmark evidence and material slowdowns, not neutral changes."""
import json
import math
import statistics
import sys

def gate(report):
    if report["configured_tests_passed"] is not True:
        raise ValueError("Catalyst did not confirm the configured tests")
    if report["acceptance"]["timing"]["status"] != "passed":
        raise ValueError("Catalyst timing acceptance failed")
    def median(label):
        data = report["revisions"][label]["samples_seconds"]
        if len(data) < 5 or not all(math.isfinite(x) and x > 0 for x in data):
            raise ValueError("Missing or invalid " + label + " samples")
        return statistics.median(data)
    base, candidate = median("baseline"), median("candidate")
    print(f"WARP median {base:.4f}s -> {candidate:.4f}s ({(candidate/base-1)*100:+.2f}%)")
    if candidate > base * 1.10:
        raise ValueError("WARP median regressed by more than 10%")

if __name__ == "__main__":
    with open(sys.argv[1], encoding="utf-8") as source:
        gate(json.load(source))
