// Link-only stubs for the isolated built-ins bench (test-build isolation).
// The real CP17 file/stream natives are Host natives: they render scalar
// values and resolve handle resources, so they are intentionally excluded
// from RT_ISOLATION_SOURCES. The built-in table still names them; these stubs
// satisfy the table without pulling the render/legacy value bridge into the
// pure-builtins link.
#include "rt/natives/host_file_handles.h"
#include "rt/natives/host_stream_handles.h"
#include "rt/read_value_eval.h"

namespace nift::rt::natives {

namespace {
Status unlinked(const char*, std::string& error) {
    error = "host handle native is not linked in the isolated built-ins bench";
    return Status::Internal;
}
} // namespace

#define NIFT_HANDLE_STUB(name) \
    Status name(const Context&, const Value*, std::uint32_t, Value&, std::string& error) { return unlinked(#name, error); }

NIFT_HANDLE_STUB(handle_close)
NIFT_HANDLE_STUB(file_factory)
NIFT_HANDLE_STUB(ifstream_factory)
NIFT_HANDLE_STUB(ofstream_factory)
NIFT_HANDLE_STUB(file_open)
NIFT_HANDLE_STUB(file_close)
NIFT_HANDLE_STUB(file_read)
NIFT_HANDLE_STUB(file_read_all)
NIFT_HANDLE_STUB(file_read_line)
NIFT_HANDLE_STUB(file_read_bytes)
NIFT_HANDLE_STUB(file_read_all_bytes)
NIFT_HANDLE_STUB(file_cat)
NIFT_HANDLE_STUB(file_write)
NIFT_HANDLE_STUB(file_write_line)
NIFT_HANDLE_STUB(file_write_val)
NIFT_HANDLE_STUB(file_append)
NIFT_HANDLE_STUB(file_prepend)
NIFT_HANDLE_STUB(file_insert)
NIFT_HANDLE_STUB(file_insert_before)
NIFT_HANDLE_STUB(file_insert_after)
NIFT_HANDLE_STUB(file_replace)
NIFT_HANDLE_STUB(file_replace_once)
NIFT_HANDLE_STUB(file_flush)
NIFT_HANDLE_STUB(file_save)
NIFT_HANDLE_STUB(file_revert)
NIFT_HANDLE_STUB(file_path)
NIFT_HANDLE_STUB(file_exists)
NIFT_HANDLE_STUB(file_modified)
NIFT_HANDLE_STUB(file_tell)
NIFT_HANDLE_STUB(file_seek)
NIFT_HANDLE_STUB(file_eof)
NIFT_HANDLE_STUB(file_copy)
NIFT_HANDLE_STUB(file_move)
NIFT_HANDLE_STUB(file_remove)
NIFT_HANDLE_STUB(stream_close)
NIFT_HANDLE_STUB(stream_read)
NIFT_HANDLE_STUB(stream_read_all)
NIFT_HANDLE_STUB(stream_read_line)
NIFT_HANDLE_STUB(stream_read_bytes)
NIFT_HANDLE_STUB(stream_read_all_bytes)
NIFT_HANDLE_STUB(stream_extract_value)
NIFT_HANDLE_STUB(stream_insert)
NIFT_HANDLE_STUB(stream_read_val)
NIFT_HANDLE_STUB(stream_write_val)
NIFT_HANDLE_STUB(free_read)
NIFT_HANDLE_STUB(file_read_val)
NIFT_HANDLE_STUB(stream_write)
NIFT_HANDLE_STUB(stream_write_line)
NIFT_HANDLE_STUB(stream_write_bytes)
NIFT_HANDLE_STUB(stream_flush)
NIFT_HANDLE_STUB(stream_eof)

#undef NIFT_HANDLE_STUB

// R4: non-JSON inject() evaluates its source on the VM. That Host path is a
// deliberate VM dependency (read_value_eval), so the purely isolated builtins
// link cannot provide it; isolated binaries never call inject.
Status eval_inject_source(const Context&, std::string_view, const Value*, Value&, std::string& error) {
    return unlinked("eval_inject_source", error);
}

} // namespace nift::rt::natives
