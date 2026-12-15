Counts per message, median over rounds, setup subtracted.

| Corpus | Workload | Parser | cycles | instructions | branches | branch-misses | L1-dcache-load-misses | LLC-load-misses | dTLB-load-misses | IPC | rounds |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| fixtures | book | lobwire | 11.6 | 46.3 | 9.404 | 0.011 | 0.002 | 0.000 | 0.000 | 3.99 | 3 |
| fixtures | book | overlay | 21.9 | 55.1 | 10.1 | 0.353 | 0.005 | -0.000 | 0.000 | 2.52 | 3 |
| large | all | itchcpp | 42.7 | 94.9 | 12.4 | 0.754 | 0.005 | 0.001 | 0.001 | 2.22 | 3 |
| large | all | lobwire | 50.0 | 87.5 | 14.7 | 1.155 | 0.008 | 0.002 | 0.002 | 1.75 | 3 |
| large | allA | itchcpp | 32.0 | 93.0 | 12.0 | -0.000 | 0.010 | 0.000 | 0.000 | 2.91 | 3 |
| large | allA | lobwire | 59.8 | 94.5 | 15.5 | 0.502 | 0.002 | 0.000 | 0.000 | 1.58 | 3 |
| large | book | itchcpp | 43.1 | 92.8 | 12.4 | 0.757 | 0.004 | 0.001 | 0.001 | 2.15 | 3 |
| large | book | lobwire | 43.9 | 46.7 | 9.435 | 1.085 | 0.039 | 0.004 | 0.003 | 1.06 | 3 |
| large | book | overlay | 34.2 | 55.4 | 10.1 | 0.668 | 0.007 | 0.002 | 0.001 | 1.62 | 3 |

Top-down level 1 (percent of slots, whole process, median over rounds):

| Corpus | Workload | Parser | tma_backend_bound | tma_bad_speculation | tma_frontend_bound | tma_retiring | setup share of cycles |
| --- | --- | --- | --- | --- | --- | --- | --- |
| fixtures | book | lobwire | 37.6 | 4.8 | 1.5 | 56.1 | 0.0% |
| fixtures | book | overlay | 4.7 | 44.7 | 10.3 | 40.3 | 0.0% |
| large | all | itchcpp | 9.3 | 50.2 | 6.4 | 34.1 | 4.8% |
| large | all | lobwire | 11.2 | 44.4 | 19.6 | 24.9 | 4.7% |
| large | allA | itchcpp | 49.9 | 2.7 | 2.5 | 44.8 | 5.1% |
| large | allA | lobwire | 64.1 | 8.9 | 4.4 | 22.7 | 4.8% |
| large | book | itchcpp | 9.3 | 46.7 | 10.7 | 32.9 | 4.8% |
| large | book | lobwire | 13.6 | 54.4 | 16.6 | 15.5 | 4.7% |
| large | book | overlay | 11.2 | 51.4 | 12.9 | 24.4 | 4.9% |
