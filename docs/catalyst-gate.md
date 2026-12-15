# Catalyst frame delivery

Use feature branches and pull requests into main. Require the GitHub Actions check **Catalyst frame delivery** and an up-to-date branch in repository settings. Include administrators and leave bypass lists empty. Keep direct pushes disabled. Repository settings are separate from this workflow.

On pull requests Catalyst builds the current base and the prospective merge, runs CTest in both checkouts and measures five warmed WARP runs per revision. Any failed test, missing evidence, failed timing policy or median slowdown above 10% fails the check. A neutral change can pass. Manual runs compare against origin/main. Rerun after updating stale branches.

The candidate must also pass mirage_delivery_replay. The diagnostic exercises native admission, publication, ordering, deadline expiry, capacity loss, retry spacing, visibility recovery and D3D11 event retirement. It injects ideal output opportunities, blocking time and Present results. It tests 18, 20, 40 and 60 FPS input budgets on a 60 Hz model. The 40 FPS case supplies packets on demand to isolate output scheduling. The trace reports simulated Present return P95. It is not a real game capture, swap-chain or driver benchmark.

Run locally using `ctest --test-dir build -C Release -R mirage_delivery_replay -V --no-tests=error`. Inspect regression.json and delivery.log in the Catalyst artifact. For physical delivery compare matched PresentMon traces on the same hardware. Review workflow, policy and test edits before merging.
