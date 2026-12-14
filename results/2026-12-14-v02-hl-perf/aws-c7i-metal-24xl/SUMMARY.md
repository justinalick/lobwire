# hl-perf-summary.py output

Generated with `scripts/hl-perf-summary.py` on this directory. perf 7.0.14, user space only, core 2 pinned, turbo off (2.4 GHz), no isolcpus. Corpus path and hostnames redacted; the recording is not included (SHA-256 in PERF.txt).


## native

| Channel | Parser | cycles/frame | instructions/frame | IPC | branch misses/frame | branch miss % | L1i misses/frame | L1d misses/frame | rounds |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| l2Book | lobwire | 10,176 | 33,795 | 3.32 | 114.3 | 1.17 | 0.3 | 0.4 | 3 |
| l2Book | simdjson | 9,130 | 35,762 | 3.92 | 57.0 | 0.82 | 0.5 | 1.0 | 3 |
| trades | lobwire | 2,159 | 8,320 | 3.85 | 8.7 | 0.45 | 0.1 | 1.7 | 3 |
| trades | simdjson | 2,688 | 9,543 | 3.55 | 6.3 | 0.44 | 0.1 | 4.0 | 3 |
| bbo | lobwire | 763 | 2,772 | 3.63 | 5.3 | 0.67 | 0.0 | 0.1 | 3 |
| bbo | simdjson | 799 | 3,092 | 3.87 | 2.3 | 0.41 | 0.0 | 0.9 | 3 |
| all | lobwire | 1,260 | 4,216 | 3.35 | 9.0 | 0.79 | 0.1 | 0.1 | 3 |
| all | simdjson | 1,227 | 4,697 | 3.83 | 4.4 | 0.54 | 0.1 | 0.4 | 3 |

Top-down level 1, native (percent of slots, median over rounds):

| Channel | Parser | tma_backend_bound | tma_bad_speculation | tma_frontend_bound | tma_retiring |
| --- | --- | --- | --- | --- | --- |
| l2Book | lobwire | 3.9 | 17.4 | 34.5 | 44.2 |
| l2Book | simdjson | 5.5 | 10.7 | 26.4 | 57.4 |
| trades | lobwire | 4.7 | 7.5 | 29.2 | 58.5 |
| trades | simdjson | 22.0 | 6.4 | 14.4 | 57.3 |
| bbo | lobwire | 3.1 | 10.7 | 37.7 | 48.6 |
| bbo | simdjson | 7.0 | 7.5 | 24.8 | 60.5 |
| all | lobwire | 3.1 | 10.8 | 39.2 | 46.9 |
| all | simdjson | 9.4 | 7.9 | 24.5 | 58.2 |

## portable

| Channel | Parser | cycles/frame | instructions/frame | IPC | branch misses/frame | branch miss % | L1i misses/frame | L1d misses/frame | rounds |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| l2Book | lobwire | 10,105 | 33,648 | 3.33 | 114.7 | 1.17 | 0.3 | 0.5 | 3 |
| l2Book | simdjson | 9,106 | 34,991 | 3.84 | 54.0 | 0.78 | 0.5 | 0.9 | 3 |
| trades | lobwire | 2,253 | 9,261 | 4.11 | 8.7 | 0.45 | 0.1 | 1.8 | 3 |
| trades | simdjson | 2,646 | 9,931 | 3.75 | 6.3 | 0.44 | 0.1 | 4.5 | 3 |
| bbo | lobwire | 768 | 2,762 | 3.60 | 5.5 | 0.70 | 0.0 | 0.2 | 3 |
| bbo | simdjson | 723 | 3,022 | 4.18 | 2.4 | 0.43 | 0.0 | 1.8 | 3 |
| all | lobwire | 1,256 | 4,335 | 3.45 | 9.1 | 0.80 | 0.1 | 0.1 | 3 |
| all | simdjson | 1,203 | 4,675 | 3.89 | 4.5 | 0.55 | 0.2 | 0.4 | 3 |

Top-down level 1, portable (percent of slots, median over rounds):

| Channel | Parser | tma_backend_bound | tma_bad_speculation | tma_frontend_bound | tma_retiring |
| --- | --- | --- | --- | --- | --- |
| l2Book | lobwire | 4.3 | 18.2 | 33.3 | 44.2 |
| l2Book | simdjson | 8.2 | 10.4 | 25.2 | 56.0 |
| trades | lobwire | 12.5 | 7.2 | 21.4 | 59.0 |
| trades | simdjson | 19.1 | 7.9 | 15.3 | 57.5 |
| bbo | lobwire | 3.1 | 11.2 | 37.2 | 48.2 |
| bbo | simdjson | 7.8 | 8.3 | 22.0 | 62.0 |
| all | lobwire | 4.7 | 11.5 | 36.4 | 47.5 |
| all | simdjson | 9.7 | 8.7 | 23.5 | 58.1 |
