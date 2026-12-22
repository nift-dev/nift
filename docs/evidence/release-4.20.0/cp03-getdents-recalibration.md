# CP03 `getdents` recalibration evidence (v4.20.0)

The CP03 no-op syscall budget previously pinned `getdents=2`, calibrated before
the sidecar-cache directory scan was introduced. Both the official v4.18.0
baseline binary and the v4.20.0 candidate perform two intentional directory
scans per no-op build:

1. content sidecar-cache check (`content/` directory enumeration);
2. generated-output stale-temporary sweep (`public/` directory enumeration).

Each `opendir`/readdir sequence produces two `getdents64` syscalls (entries and
end-of-directory), so the intentional total is four. The v4.20.0 recertification
captures the same `getdents=4` on the official baseline and the candidate:

```text
v420 n=20 nav=20 noop total=481 openat=40 stat=297 read=27 write=1 close=38 utimensat=0 rename=0 mkdir=0 unlink=1 readlink=0 getdents=4 futex=3 path.clock=0 path.lock=1 path.failed=3 path.unfinished=2 path.tmp=0
v418 n=20 nav=20 noop total=337 openat=40 stat=151 read=27 write=1 close=39 utimensat=0 rename=0 mkdir=0 unlink=1 readlink=0 getdents=4 futex=3 path.clock=0 path.lock=1 path.failed=3 path.unfinished=2 path.tmp=0
v420 n=200 nav=10 noop total=2601 openat=220 stat=1877 read=207 write=1 close=218 utimensat=0 rename=0 mkdir=0 unlink=1 readlink=0 getdents=4 futex=3 path.clock=0 path.lock=1 path.failed=3 path.unfinished=2 path.tmp=0
v418 n=200 nav=10 noop total=1577 openat=220 stat=851 read=207 write=1 close=219 utimensat=0 rename=0 mkdir=0 unlink=1 readlink=0 getdents=4 futex=3 path.clock=0 path.lock=1 path.failed=3 path.unfinished=2 path.tmp=0
```

The v4.20 candidate's `stat` counts rise to 297/1877 because the corrective
directory-fd cache validates the parent path's device/inode before reusing a
cached fd (preventing stale reads after a parent rename/replacement); the CP03
pins remain unchanged at 643/4223 for `stat` and 53/413 for `openat`/`close`,
so the other filesystem regression protections remain intact. `make
test-runtime2-cp03-simplify` passes with the recalibrated `getdents=4` pins.
