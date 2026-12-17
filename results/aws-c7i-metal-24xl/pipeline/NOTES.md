# Run notes

- 2026-12-17 run at fe4575c: book benchmark, sample book check and rate sweep are kept here.
- The six file-clock replays of the sample (10x, three rounds, fused and split) all failed with
  "timed out waiting for datagrams". The cause was the harness: `--timeout-s` was a deadline for the
  whole run (120 s), and a 10x replay of the 1 GiB sample prefix lasts about 293 s. Datagrams were
  arriving in order until the deadline cut each run off. `--timeout-s` is now an idle timeout. The
  failed replay files and their summary rows were removed so the box script reruns them; this note
  is the record of the failure.
- Rates over 0.8 of the measured book capacity were skipped (CAPACITY.txt).
