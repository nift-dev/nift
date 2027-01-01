#include "FileSystem.h"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

static int failures = 0;
static void check(bool ok, const std::string& message) {
    if (ok) return;
    std::cerr << "FAIL: " << message << "\n";
    ++failures;
}

static bool read_all(const fs::path& path, std::string& out) {
    auto value = filesystem::read_file_checked(path);
    if (!value) return false;
    out = *value;
    return true;
}

static unsigned mode_bits(const fs::path& path) {
    struct stat info {};
    if (::lstat(path.c_str(), &info) != 0) return 0;
    return static_cast<unsigned>(info.st_mode) & 0777u;
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: v426_filesystem_correctness TMPDIR\n";
        return 2;
    }
    const fs::path root = fs::absolute(argv[1]).lexically_normal();
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);
    filesystem::set_build_root(root);

    const fs::perms read_mode = fs::perms::owner_read | fs::perms::group_read | fs::perms::others_read;
    const fs::perms user_mode = fs::perms::owner_read | fs::perms::owner_write;

    // Short writes and EINTR retries must produce the complete payload.
    filesystem::test_filesystem_reset_faults();
    filesystem::test_filesystem_set_write_chunk_limit(1);
    filesystem::test_filesystem_interrupt_write_once();
    const fs::path short_file = root / "short/nested/page.html";
    const std::string payload(257, 'x');
    check(filesystem::write_direct_file(short_file, payload, user_mode, false),
          "write_direct_file with 1-byte short writes and EINTR succeeds");
    std::string contents;
    check(read_all(short_file, contents) && contents == payload, "short-write contents complete");
    check(mode_bits(short_file) == 0600, "direct write mode exact under umask");
    filesystem::test_filesystem_reset_faults();

    // Interrupted (ENOSPC) direct write reports failure and leaves partial data
    // visible for the documented repair protocol; atomic writes preserve the old file.
    const fs::path atomic_file = root / "atomic.txt";
    check(filesystem::write_readonly_file(atomic_file, "old-content", read_mode, false),
          "initial atomic write");
    filesystem::test_filesystem_fail_write_after(1, ENOSPC);
    filesystem::test_filesystem_set_write_chunk_limit(1);
    check(!filesystem::write_readonly_file(atomic_file, "new-content", read_mode, false),
          "ENOSPC in temp write reports failure");
    check(read_all(atomic_file, contents) && contents == "old-content",
          "atomic failure preserves previous destination bytes");
    check(mode_bits(atomic_file) == 0444, "atomic failure preserves previous mode");
    filesystem::test_filesystem_reset_faults();
    bool stray_temp = false;
    for (const auto& entry : fs::directory_iterator(root))
        if (entry.path().filename().string().find(".nift-tmp-") != std::string::npos) stray_temp = true;
    check(!stray_temp, "atomic failure removes temporary file");

    const fs::path direct_fail = root / "direct-fail.txt";
    filesystem::test_filesystem_fail_write_after(1, ENOSPC);
    filesystem::test_filesystem_set_write_chunk_limit(1);
    check(!filesystem::write_direct_file(direct_fail, "new", user_mode, false),
          "direct write ENOSPC reports failure");
    filesystem::test_filesystem_reset_faults();

    // Errors reported at close (delayed-allocation filesystems) must fail.
    const fs::path close_file = root / "close-direct.txt";
    filesystem::test_filesystem_fail_close_after(0, EIO);
    check(!filesystem::write_direct_file(close_file, "data", user_mode, false),
          "direct write reports close error");
    filesystem::test_filesystem_reset_faults();
    const fs::path close_temp = root / "close-temp.txt";
    check(filesystem::write_readonly_file(close_temp, "old", read_mode, false), "close fixture old");
    filesystem::test_filesystem_fail_close_after(0, EIO);
    check(!filesystem::write_readonly_file(close_temp, "new", read_mode, false),
          "atomic write reports close error");
    check(read_all(close_temp, contents) && contents == "old",
          "atomic close failure preserves destination");
    filesystem::test_filesystem_reset_faults();
    // Warm the directory-fd path to exercise its open failure behavior.
    check(filesystem::write_file(root / "warm/a.txt", "a") || true, "warm");
    fs::create_directories(root / "warm");
    check(filesystem::write_file(root / "warm/a.txt", "a"), "warm dir cache 1");
    check(filesystem::write_file(root / "warm/b.txt", "b"), "warm dir cache 2");
    filesystem::test_filesystem_fail_open_after(0, EACCES);
    check(!filesystem::write_file(root / "warm/c.txt", "c"), "open failure reports failure");
    filesystem::test_filesystem_reset_faults();
    check(!fs::exists(root / "warm/c.txt"), "open failure creates no destination");

    // Umask behaviour: new files end with the requested mode; existing files
    // with a different mode are corrected.
    const mode_t old_umask = ::umask(0077);
    const fs::path umask_file = root / "umask.txt";
    check(filesystem::write_direct_file(umask_file, "m", fs::perms::owner_read | fs::perms::owner_write |
                                                              fs::perms::group_read, false),
          "umask write");
    check(mode_bits(umask_file) == 0640, "requested mode survives restrictive umask");
    check(filesystem::write_direct_file(umask_file, "m2", fs::perms::owner_read | fs::perms::owner_write, false),
          "mode replacement on existing direct file");
    check(mode_bits(umask_file) == 0600, "existing direct file mode updated");
    ::umask(old_umask);

    // Read-only destination direct write recovers by making the existing file
    // writable, then writes and restores the requested read-only mode.
    const fs::path readonly = root / "readonly.txt";
    check(filesystem::write_direct_file(readonly, "one", read_mode, false), "initial read-only direct");
    check(mode_bits(readonly) == 0444, "read-only mode set");
    check(filesystem::write_direct_file(readonly, "two", read_mode, false),
          "direct write replaces read-only destination");
    check(read_all(readonly, contents) && contents == "two", "read-only replacement contents");
    check(mode_bits(readonly) == 0444, "read-only mode restored after replacement");

    // Symlink destination: direct write follows the link and preserves the
    // link itself (write-through contract), while atomic replacement is
    // explicitly not used for direct outputs.
    const fs::path target = root / "target.txt";
    const fs::path link = root / "link.txt";
    check(filesystem::write_direct_file(target, "target-old", user_mode, false), "symlink target");
    std::error_code link_ec;
    fs::create_symlink(target.filename(), link, link_ec);
    if (!link_ec) {
        check(filesystem::write_direct_file(link, "target-new", user_mode, false),
              "direct write through symlink");
        check(fs::is_symlink(fs::symlink_status(link)), "direct write keeps symlink");
        check(read_all(target, contents) && contents == "target-new",
              "direct write updates symlink target");
    }

    // Existing destination directories and replacement semantics.
    const fs::path replaced_dir = root / "replace-dir";
    fs::create_directories(replaced_dir / "child");
    filesystem::test_filesystem_set_write_chunk_limit(3);
    check(filesystem::write_direct_file(replaced_dir / "child" / "f.txt", "abc", user_mode, false),
          "write inside existing directory");
    fs::remove_all(replaced_dir);
    check(filesystem::write_direct_file(replaced_dir / "child" / "f.txt", "def", user_mode, false),
          "write recreates missing directory");
    check(read_all(replaced_dir / "child" / "f.txt", contents) && contents == "def",
          "recreated directory output");
    filesystem::test_filesystem_reset_faults();

    // Stale cached directory descriptors: replace the parent directory path
    // with a different inode; the next write must land in the new directory.
    const fs::path stale_parent = root / "stale";
    fs::create_directories(stale_parent);
    const fs::path stale_file = stale_parent / "page.txt";
    check(filesystem::write_direct_file(stale_file, "one", user_mode, false), "stale write 1");
    check(filesystem::write_direct_file(stale_file, "two", user_mode, false), "stale write 2");
    const fs::path stale_old = root / "stale-old";
    std::error_code rename_ec;
    fs::rename(stale_parent, stale_old, rename_ec);
    check(!rename_ec, "rename stale parent");
    fs::create_directories(stale_parent);
    check(filesystem::write_direct_file(stale_file, "fresh-inode", user_mode, false),
          "write after directory replacement");
    check(read_all(stale_parent / "page.txt", contents) && contents == "fresh-inode",
          "write after directory replacement landed in new directory");
    check(read_all(stale_old / "page.txt", contents) && contents == "two",
          "old directory untouched after stale invalidation");

    // Removed parent (cached fd unlinked) must not swallow output.
    const fs::path removed_parent = root / "removed";
    fs::create_directories(removed_parent);
    const fs::path removed_file = removed_parent / "v.txt";
    check(filesystem::write_direct_file(removed_file, "a", user_mode, false), "removed warm 1");
    check(filesystem::write_direct_file(removed_file, "b", user_mode, false), "removed warm 2");
    fs::remove_all(removed_parent);
    check(filesystem::write_direct_file(removed_file, "c", user_mode, false),
          "write recreates removed parent");
    check(read_all(removed_file, contents) && contents == "c", "write after parent removal visible");

    // Stale temporary recovery: a dead-PID temp sibling is removed on the next
    // build pass, a live-PID temp is preserved.
    const fs::path rec_dir = root / "recovery";
    fs::create_directories(rec_dir);
    const fs::path dead_temp = rec_dir / "out.nift-tmp-999999999-1";
    const fs::path live_temp = rec_dir / ("out.nift-tmp-" + std::to_string(::getpid()) + "-1");
    std::ofstream(dead_temp) << "stale";
    std::ofstream(live_temp) << "live";
    filesystem::begin_recovery_epoch();
    check(filesystem::write_direct_file(rec_dir / "out", "fresh", user_mode, true), "recovery write");
    check(!fs::exists(dead_temp), "dead stale temporary recovered");
    check(fs::exists(live_temp), "live temporary preserved");

    // Atomic replacement guarantees: new inode is installed whole, and a
    // failed rename/temp phase never modifies an existing destination.
    const fs::path atomic_new = root / "atomic-new.txt";
    check(filesystem::write_readonly_file(atomic_new, "payload", read_mode, false), "atomic install");
    check(read_all(atomic_new, contents) && contents == "payload", "atomic install contents");
    check(mode_bits(atomic_new) == 0444, "atomic install mode");
    filesystem::test_filesystem_fail_write_after(0, ENOSPC);
    check(!filesystem::write_readonly_file(atomic_new, "overwrite", read_mode, false),
          "atomic overwrite failure rejected");
    check(read_all(atomic_new, contents) && contents == "payload",
          "atomic overwrite failure keeps old bytes");
    filesystem::test_filesystem_reset_faults();

    // Read/stat cached directory descriptors must not observe stale inodes
    // after rename, replacement or deletion (website generator filesystem contract).
    const fs::path read_parent = root / "read-stale";
    const fs::path read_old = root / "read-stale-old";
    fs::create_directories(read_parent);
    const fs::path read_file_path = read_parent / "page.txt";
    check(filesystem::write_direct_file(read_file_path, "old-read", user_mode, false), "read stale fixture old");
    std::string read_contents;
    check(read_all(read_file_path, read_contents) && read_contents == "old-read", "read stale fixture read 1");
    check(read_all(read_file_path, read_contents) && read_contents == "old-read", "read stale fixture read 2");
    (void)filesystem::dependency_status(read_file_path);
    check(filesystem::path_exists_native(read_file_path.c_str()), "read stale fixture exists");
    std::error_code read_rename_ec;
    fs::rename(read_parent, read_old, read_rename_ec);
    check(!read_rename_ec, "read stale rename parent");
    fs::create_directories(read_parent);
    check(filesystem::write_direct_file(read_file_path, "new-read", user_mode, false), "read stale fixture new");
    check(read_all(read_file_path, read_contents) && read_contents == "new-read",
          "read after directory replacement resolves new inode");
    auto new_status = filesystem::dependency_status(read_file_path);
    check(new_status.exists && new_status.is_regular, "stat after directory replacement finds new inode");
    check(read_all(read_old / "page.txt", read_contents) && read_contents == "old-read",
          "old directory contents remain untouched");
    fs::remove_all(read_parent);
    check(!filesystem::path_exists_native(read_file_path.c_str()),
          "stat after deleted cached directory reports missing");
    check(!read_all(read_file_path, read_contents),
          "read after deleted cached directory reports missing");
    fs::remove_all(read_old, ec);

    // Build-root-relative paths must also resolve a replaced project root
    // after the next build pass begins.
    const fs::path replacement_root = root / "project-root";
    const fs::path replacement_old = root / "project-root-old";
    fs::create_directories(replacement_root);
    filesystem::set_build_root(replacement_root);
    const fs::path replacement_file = replacement_root / "page.txt";
    check(filesystem::write_direct_file(replacement_file, "root-one", user_mode, false), "root-relative write");
    fs::rename(replacement_root, replacement_old);
    fs::create_directories(replacement_root);
    filesystem::begin_recovery_epoch();
    check(filesystem::write_direct_file(replacement_file, "root-two", user_mode, false), "root-relative replacement write");
    check(read_all(replacement_file, contents) && contents == "root-two", "replaced build root resolves new tree");
    check(read_all(replacement_old / "page.txt", contents) && contents == "root-one", "old build root remains intact");
    filesystem::set_build_root(root);
    fs::remove_all(replacement_old, ec);
    fs::remove_all(replacement_root, ec);

    filesystem::clear_thread_dir_fd_cache();
    fs::remove_all(root, ec);
    if (failures) {
        std::cerr << failures << " filesystem correctness checks failed\n";
        return 1;
    }
    std::cout << "v426 filesystem correctness passed\n";
    return 0;
}
