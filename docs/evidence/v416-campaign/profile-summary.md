# Profile summary — 1,000-page realistic fixture, candidate `nift status`

These are local closeout profiles on the 1,000-page realistic fixture used by
`benchmarks/website_scaling_campaign.py`, captured from the hardened candidate.
They supplement the Linode timing/RSS evidence; they are not used as timing
certification themselves.

## strace -c -f nift status

`strace-status-summary.txt` is the syscall summary. The dominant remaining
syscalls are the expected one-open page-metadata scan (`openat`, `fstat`,
`close`; ~1010 calls each, ~10% of traced syscall time each). Directory
scanning and shared-file revalidation no longer dominate.

## callgrind nift status

`callgrind-status-top.txt` is the top of `callgrind_annotate` output (60,049,840
Ir total). The largest functions are the view-based metadata parser
(`FastJson::parse_view`, 15.1% inclusive-of-self instruction count),
`ProjectInfo::build_reasons`, cached dependency status lookup, and ordinary
string/memory operations. No hierarchy-wide recomputation appears in the
profile.
