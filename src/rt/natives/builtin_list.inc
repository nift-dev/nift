// X-macro list of the CP14 built-ins (an .inc file without include guard,
// included twice with NIFT_RT_BUILTIN defined, see builtin.h).
// rt-lint: cold-file table of names, read at compile time only
//
// NIFT_RT_BUILTIN(id, name, receiver, min args, max args, result kinds,
//                 result rule, may fail, instruction-guard target)
//
// The guard is the instruction count of one call's fixed part (kind checks,
// argument conversion, result construction on a minimal input), excluding
// per-element and per-byte work. Measured (callgrind, n = 1 workloads of
// tests/rt/builtins_bench.cpp, rounded up to 10) for the natives with a
// workload (24 in CP14, 8 more in CP15); locked with every size in tests/runtime2/builtins/builtin_guards.json
// (+10 %). The others are design targets until their workloads exist.

// ---- F1 string methods ----
NIFT_RT_BUILTIN(StrLength, "length", String, 0, 0, kInt, Fixed, true, 160)
NIFT_RT_BUILTIN(StrEmpty, "empty", String, 0, 0, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(StrSplit, "split", String, 1, 1, kArray, Fixed, true, 1190)
NIFT_RT_BUILTIN(StrTrim, "trim", String, 0, 0, kString, Fixed, false, 300)
NIFT_RT_BUILTIN(StrTrimStart, "trim_start", String, 0, 0, kString, Fixed, false, 200)
NIFT_RT_BUILTIN(StrTrimEnd, "trim_end", String, 0, 0, kString, Fixed, false, 200)
NIFT_RT_BUILTIN(StrToUpper, "to_upper", String, 0, 0, kString, Fixed, false, 270)
NIFT_RT_BUILTIN(StrToLower, "to_lower", String, 0, 0, kString, Fixed, false, 200)
NIFT_RT_BUILTIN(StrIndexOf, "index_of", String, 1, 1, kInt, Fixed, true, 250)
NIFT_RT_BUILTIN(StrLastIndexOf, "last_index_of", String, 1, 1, kInt, Fixed, true, 150)
NIFT_RT_BUILTIN(StrContains, "contains", String, 1, 1, kBool, Fixed, true, 150)
NIFT_RT_BUILTIN(StrStartsWith, "starts_with", String, 1, 1, kBool, Fixed, true, 120)
NIFT_RT_BUILTIN(StrEndsWith, "ends_with", String, 1, 1, kBool, Fixed, true, 120)
NIFT_RT_BUILTIN(StrReplace, "replace", String, 2, 2, kString, Fixed, true, 500)
NIFT_RT_BUILTIN(StrSubstr, "substr", String, 1, 2, kString, Fixed, true, 270)
NIFT_RT_BUILTIN(StrToString, "to_string", String, 0, 0, kString, Fixed, false, 60)
NIFT_RT_BUILTIN(StrToInt, "to_int", String, 0, 0, kInt, Fixed, true, 170)
NIFT_RT_BUILTIN(StrToDouble, "to_double", String, 0, 0, kNumber, Fixed, true, 990)

// ---- F2 array read-only methods ----
NIFT_RT_BUILTIN(ArrSize, "size", Array, 0, 0, kInt, Fixed, false, 60)
NIFT_RT_BUILTIN(ArrLength, "length", Array, 0, 0, kInt, Fixed, false, 60)
NIFT_RT_BUILTIN(ArrEmpty, "empty", Array, 0, 0, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(ArrFirst, "first", Array, 0, 0, kAny, ElementOf, true, 130)
NIFT_RT_BUILTIN(ArrLast, "last", Array, 0, 0, kAny, ElementOf, true, 80)
NIFT_RT_BUILTIN(ArrIndexOf, "indexOf", Array, 1, 1, kInt, Fixed, false, 150)
NIFT_RT_BUILTIN(ArrContains, "contains", Array, 1, 1, kBool, Fixed, false, 190)
NIFT_RT_BUILTIN(ArrJoin, "join", Array, 1, 1, kString, Fixed, true, 330)
NIFT_RT_BUILTIN(ArrSlice, "slice", Array, 1, 2, kArray, ElementsOf, true, 520)
NIFT_RT_BUILTIN(ArrUnique, "unique", Array, 0, 0, kArray, ElementsOf, false, 1390)
NIFT_RT_BUILTIN(ArrFlatten, "flatten", Array, 0, 0, kArray, Fixed, false, 250)
NIFT_RT_BUILTIN(ArrSum, "sum", Array, 0, 0, kNumber, Fixed, true, 160)
NIFT_RT_BUILTIN(ArrMin, "min", Array, 0, 0, kAny, ElementOf, true, 150)
NIFT_RT_BUILTIN(ArrMax, "max", Array, 0, 0, kAny, ElementOf, true, 190)
NIFT_RT_BUILTIN(ArrTake, "take", Array, 1, 1, kArray, ElementsOf, true, 630)
NIFT_RT_BUILTIN(ArrDrop, "drop", Array, 1, 1, kArray, ElementsOf, true, 250)
NIFT_RT_BUILTIN(ArrChunk, "chunk", Array, 1, 1, kArray, Fixed, true, 300)
NIFT_RT_BUILTIN(ArrFromEntries, "from_entries", Array, 0, 0, kObject, Fixed, true, 400)

// ---- F2 free collection functions ----
NIFT_RT_BUILTIN(FnMin, "min", None, 1, kVariadic, kAny, Selected, true, 200)
NIFT_RT_BUILTIN(FnMax, "max", None, 1, kVariadic, kAny, Selected, true, 200)
NIFT_RT_BUILTIN(FnRange, "range", None, 1, 3, kArray, Fixed, true, 620)

// ---- F3 object methods ----
NIFT_RT_BUILTIN(ObjSize, "size", Object, 0, 0, kInt, Fixed, false, 60)
NIFT_RT_BUILTIN(ObjEmpty, "empty", Object, 0, 0, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(ObjKeys, "keys", Object, 0, 0, kArray, Fixed, false, 2330)
NIFT_RT_BUILTIN(ObjValues, "values", Object, 0, 0, kArray, Fixed, false, 250)
NIFT_RT_BUILTIN(ObjEntries, "entries", Object, 0, 0, kArray, Fixed, false, 400)
NIFT_RT_BUILTIN(ObjHas, "has", Object, 1, 1, kBool, Fixed, true, 120)
NIFT_RT_BUILTIN(ObjGet, "get", Object, 1, 2, kAny, MemberOf, true, 240)
NIFT_RT_BUILTIN(ObjMerge, "merge", Object, 1, 1, kObject, Merged, true, 1920)
NIFT_RT_BUILTIN(ObjMergeDeep, "merge_deep", Object, 1, 1, kObject, Merged, true, 400)
NIFT_RT_BUILTIN(ObjPick, "pick", Object, 1, 1, kObject, Fixed, true, 400)
NIFT_RT_BUILTIN(ObjOmit, "omit", Object, 1, 1, kObject, Fixed, true, 400)

// ---- F6 conversion and formatting ----
NIFT_RT_BUILTIN(NumToString, "to_string", Number, 0, 0, kString, Fixed, false, 1010)
NIFT_RT_BUILTIN(BoolToString, "to_string", Bool, 0, 0, kString, Fixed, false, 60)
NIFT_RT_BUILTIN(NullToString, "to_string", Null, 0, 0, kString, Fixed, false, 60)
NIFT_RT_BUILTIN(Stringify, "stringify", Any, 0, 0, kString, Fixed, true, 4540)
NIFT_RT_BUILTIN(Prettify, "prettify", Any, 0, 0, kString, Fixed, true, 3790)
NIFT_RT_BUILTIN(Highlight, "highlight", Any, 0, 0, kString, Fixed, true, 300)
NIFT_RT_BUILTIN(FnHtmlEscape, "html_escape", None, 1, 1, kString, Fixed, true, 200)
NIFT_RT_BUILTIN(FnAttrEscape, "attr_escape", None, 1, 1, kString, Fixed, true, 200)
NIFT_RT_BUILTIN(FnUrlEncode, "url_encode", None, 1, 1, kString, Fixed, true, 200)
NIFT_RT_BUILTIN(FnType, "type", None, 1, 1, kString, Fixed, false, 80)
NIFT_RT_BUILTIN(FnIsNull, "is_null", None, 1, 1, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(FnIsBool, "is_bool", None, 1, 1, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(FnIsNumber, "is_number", None, 1, 1, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(FnIsInt, "is_int", None, 1, 1, kBool, Fixed, false, 80)
NIFT_RT_BUILTIN(FnIsFloat, "is_float", None, 1, 1, kBool, Fixed, false, 80)
NIFT_RT_BUILTIN(FnIsString, "is_string", None, 1, 1, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(FnIsBytes, "is_bytes", None, 1, 1, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(FnIsArray, "is_array", None, 1, 1, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(FnIsObject, "is_object", None, 1, 1, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(FnIsStruct, "is_struct", None, 1, 1, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(FnIsFunction, "is_function", None, 1, 1, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(FnIsCollection, "is_collection", None, 1, 1, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(FnIsEnum, "is_enum", None, 1, 1, kBool, Fixed, false, 60)

// ---- CP15 N1 number methods ----
NIFT_RT_BUILTIN(NumToInt, "to_int", Number, 0, 0, kInt, Fixed, true, 180)
NIFT_RT_BUILTIN(NumAbs, "abs", Number, 0, 0, kNumber, Fixed, false, 100)
NIFT_RT_BUILTIN(NumFloor, "floor", Number, 0, 0, kInt, Fixed, false, 100)
NIFT_RT_BUILTIN(NumCeil, "ceil", Number, 0, 0, kInt, Fixed, false, 100)
NIFT_RT_BUILTIN(NumRound, "round", Number, 0, 0, kInt, Fixed, false, 150)

// ---- CP15 B1 bytes ----
NIFT_RT_BUILTIN(FnBytes, "bytes", None, 0, 1, kBytes, Fixed, true, 360)
NIFT_RT_BUILTIN(StrEncode, "encode", String, 1, 1, kBytes, Fixed, true, 370)
NIFT_RT_BUILTIN(BytesLength, "length", Bytes, 0, 0, kInt, Fixed, false, 60)
NIFT_RT_BUILTIN(BytesSize, "size", Bytes, 0, 0, kInt, Fixed, false, 60)
NIFT_RT_BUILTIN(BytesEmpty, "empty", Bytes, 0, 0, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(BytesSlice, "slice", Bytes, 1, 2, kBytes, Fixed, true, 360)
NIFT_RT_BUILTIN(BytesDecode, "decode", Bytes, 1, 1, kString, Fixed, true, 220)
NIFT_RT_BUILTIN(FnSha256, "sha256", None, 1, 1, kString, Fixed, true, 4540)

// ---- CP15 J1 JSON values (json_parse is an API, not a script built-in) ----
NIFT_RT_BUILTIN(FnValidate, "validate", None, 2, 2, kAny, Selected, true, 103670)
NIFT_RT_BUILTIN(FnCopy, "copy", None, 1, 1, kAny, Selected, false, 60)
NIFT_RT_BUILTIN(FnDeepcopy, "deepcopy", None, 1, 1, kAny, Selected, false, 60)

// ---- CP16 host built-ins (slice 1: handle-free operations) ----
NIFT_RT_BUILTIN(HostOpen, "open", None, 1, 1, kString, Fixed, true, 100)
NIFT_RT_BUILTIN(HostOpenBytes, "open_bytes", None, 1, 1, kBytes, Fixed, true, 100)
NIFT_RT_BUILTIN(HostCat, "cat", None, 1, 1, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(HostSha256File, "sha256_file", None, 1, 1, kString, Fixed, true, 100)
NIFT_RT_BUILTIN(HostExists, "exists", None, 1, 1, kBool, Fixed, true, 60)
NIFT_RT_BUILTIN(HostIsFile, "is_file", None, 1, 1, kBool, Fixed, true, 60)
NIFT_RT_BUILTIN(HostIsDir, "is_dir", None, 1, 1, kBool, Fixed, true, 60)
NIFT_RT_BUILTIN(HostStat, "stat", None, 1, 1, kObject, Fixed, true, 100)
NIFT_RT_BUILTIN(HostLs, "ls", None, 0, 1, kArray, Fixed, true, 200)
NIFT_RT_BUILTIN(HostPwd, "pwd", None, 0, 0, kString, Fixed, false, 60)
NIFT_RT_BUILTIN(HostCd, "cd", None, 1, 1, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(HostTouch, "touch", None, 1, 1, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(HostMkdir, "mkdir", None, 1, 1, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(HostMakeDir, "make_dir", None, 1, 1, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(HostRemove, "remove", None, 1, kVariadic, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(HostRm, "rm", None, 1, kVariadic, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(HostCp, "cp", None, 2, kVariadic, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(HostCopy, "copy", None, 2, kVariadic, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(HostMv, "mv", None, 2, kVariadic, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(HostMove, "move", None, 2, kVariadic, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(HostWhich, "which", None, 1, 1, kNull | kString, Fixed, false, 60)
NIFT_RT_BUILTIN(HostGetenv, "getenv", None, 1, 1, kNull | kString, Fixed, false, 60)
NIFT_RT_BUILTIN(HostEnv, "env", None, 0, 0, kObject, Fixed, true, 200)
NIFT_RT_BUILTIN(HostSetenv, "setenv", None, 2, 2, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(HostUnsetenv, "unsetenv", None, 1, 1, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(HostOs, "os", None, 0, 0, kString, Fixed, false, 60)
NIFT_RT_BUILTIN(HostArch, "arch", None, 0, 0, kString, Fixed, false, 60)
NIFT_RT_BUILTIN(HostPlatform, "platform", None, 0, 0, kString, Fixed, false, 60)
NIFT_RT_BUILTIN(HostHardwareConcurrency, "hardware_concurrency", None, 0, 0, kInt, Fixed, false, 60)
NIFT_RT_BUILTIN(HostEpoch, "epoch", None, 0, 0, kInt, Fixed, true, 60)
NIFT_RT_BUILTIN(HostSleep, "sleep", None, 1, 1, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(HostSecureRandomBytes, "secure_random_bytes", None, 1, 1, kAny, Fixed, true, 100)

// ---- CP17 W13: file/stream handle built-ins (VM-only, typed) ----
// Factories return a typed handle; methods take the handle as receiver. W13
// admits handles only as a local binding, a method receiver, or close(handle).
NIFT_RT_BUILTIN(HandleFile, "file", None, 1, 1, kFile, Fixed, true, 100)
NIFT_RT_BUILTIN(HandleIfstream, "ifstream", None, 1, 1, kStream, Fixed, true, 100)
NIFT_RT_BUILTIN(HandleOfstream, "ofstream", None, 1, 1, kStream, Fixed, true, 100)
NIFT_RT_BUILTIN(HandleClose, "close", None, 1, 1, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(FileOpen, "open", File, 0, 1, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(FileClose, "close", File, 0, 0, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(FileRead, "read", File, 0, 1, kString, Fixed, true, 100)
NIFT_RT_BUILTIN(FileReadAll, "read_all", File, 0, 0, kString, Fixed, true, 100)
NIFT_RT_BUILTIN(FileReadLine, "read_line", File, 0, 0, kString | kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(FileReadBytes, "read_bytes", File, 1, 1, kBytes, Fixed, true, 100)
NIFT_RT_BUILTIN(FileReadAllBytes, "read_all_bytes", File, 0, 0, kBytes, Fixed, true, 100)
NIFT_RT_BUILTIN(FileCat, "cat", File, 0, 0, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(FileWrite, "write", File, 1, 1, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(FileWriteLine, "write_line", File, 1, 1, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(FileFlush, "flush", File, 0, 0, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(FileSave, "save", File, 0, 0, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(FileRevert, "revert", File, 0, 0, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(FilePath, "path", File, 0, 0, kString, Fixed, false, 60)
NIFT_RT_BUILTIN(FileExists, "exists", File, 0, 0, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(FileModified, "modified", File, 0, 0, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(FileTell, "tell", File, 0, 0, kInt, Fixed, true, 60)
NIFT_RT_BUILTIN(FileSeek, "seek", File, 1, 1, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(FileEof, "eof", File, 0, 0, kBool, Fixed, true, 60)
NIFT_RT_BUILTIN(FileCopy, "copy", File, 1, 1, kFile, Fixed, true, 100)
NIFT_RT_BUILTIN(FileMove, "move", File, 1, 1, kFile, Fixed, true, 100)
NIFT_RT_BUILTIN(FileRemove, "remove", File, 0, 0, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(StreamClose, "close", Stream, 0, 0, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(StreamRead, "read", Stream, 0, 1, kString, Fixed, true, 100)
NIFT_RT_BUILTIN(StreamReadAll, "read_all", Stream, 0, 0, kString, Fixed, true, 100)
NIFT_RT_BUILTIN(StreamReadLine, "read_line", Stream, 0, 0, kString | kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(StreamWrite, "write", Stream, 1, 1, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(StreamWriteLine, "write_line", Stream, 1, 1, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(StreamWriteBytes, "write_bytes", Stream, 1, 1, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(StreamFlush, "flush", Stream, 0, 0, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(StreamEof, "eof", Stream, 0, 0, kBool, Fixed, true, 60)

// ---- CP23 shared concurrency (registry-backed; not isolate heap values) ----
// Factories return typed shared handles; methods take the handle receiver.
// All argument/operation errors are catchable Error values (runtime.*).
NIFT_RT_BUILTIN(SharedMutex, "mutex", None, 0, 1, kMutex, Fixed, false, 100)
NIFT_RT_BUILTIN(SharedAtomicInt, "atomic<int>", None, 1, 1, kAtomicInt, Fixed, false, 100)
NIFT_RT_BUILTIN(SharedAtomicBool, "atomic<bool>", None, 1, 1, kAtomicBool, Fixed, false, 100)
NIFT_RT_BUILTIN(SharedChannel, "channel", None, 0, 1, kChannel, Fixed, false, 100)
NIFT_RT_BUILTIN(SharedSend, "send", None, 2, 2, kNull, Fixed, false, 100)
NIFT_RT_BUILTIN(SharedRecv, "recv", None, 1, 1, kNull, Fixed, false, 100)
NIFT_RT_BUILTIN(SharedCancel, "cancel", None, 1, 1, kNull, Fixed, false, 100)
NIFT_RT_BUILTIN(MutexLock, "lock", Mutex, 0, 0, kNull, Fixed, false, 100)
NIFT_RT_BUILTIN(MutexTryLock, "try_lock", Mutex, 0, 0, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(MutexUnlock, "unlock", Mutex, 0, 0, kNull, Fixed, false, 60)
NIFT_RT_BUILTIN(MutexLocked, "locked", Mutex, 0, 0, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(MutexGet, "get", Mutex, 0, 0, kNull, Fixed, false, 100)
NIFT_RT_BUILTIN(MutexSet, "set", Mutex, 1, 1, kNull, Fixed, false, 100)
NIFT_RT_BUILTIN(AtomicLoad, "load", Atomic, 0, 0, kInt | kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(AtomicStore, "store", Atomic, 1, 1, kNull, Fixed, false, 60)
NIFT_RT_BUILTIN(AtomicExchange, "exchange", Atomic, 1, 1, kInt | kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(AtomicFetchAdd, "fetch_add", Atomic, 1, 1, kInt, Fixed, false, 100)
NIFT_RT_BUILTIN(AtomicFetchSub, "fetch_sub", Atomic, 1, 1, kInt, Fixed, false, 100)
NIFT_RT_BUILTIN(AtomicCompareExchange, "compare_exchange", Atomic, 2, 2, kBool, Fixed, false, 100)

// ---- Weekend collections (D-063): map/set/stack values and same() ----
// Constructors take no arguments (legacy: exactly `map()`); mutators are
// compiled onto the bare binding (KeyedMutate), not natives.
NIFT_RT_BUILTIN(FnMap, "map", None, 0, 0, kMap, Fixed, false, 100)
NIFT_RT_BUILTIN(FnSet, "set", None, 0, 0, kSet, Fixed, false, 100)
NIFT_RT_BUILTIN(FnStack, "stack", None, 0, 0, kStack, Fixed, false, 100)
NIFT_RT_BUILTIN(MapGet, "get", Map, 1, 1, kAny, ElementOf, true, 100)
NIFT_RT_BUILTIN(MapContains, "contains", Map, 1, 1, kBool, Fixed, false, 100)
NIFT_RT_BUILTIN(MapSize, "size", Map, 0, 0, kInt, Fixed, false, 60)
NIFT_RT_BUILTIN(MapEmpty, "empty", Map, 0, 0, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(SetContains, "contains", Set, 1, 1, kBool, Fixed, true, 100)
NIFT_RT_BUILTIN(SetSize, "size", Set, 0, 0, kInt, Fixed, false, 60)
NIFT_RT_BUILTIN(SetEmpty, "empty", Set, 0, 0, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(StackTop, "top", Stack, 0, 0, kAny, ElementOf, true, 60)
NIFT_RT_BUILTIN(StackFront, "front", Stack, 0, 0, kAny, ElementOf, true, 60)
NIFT_RT_BUILTIN(StackContains, "contains", Stack, 1, 1, kBool, Fixed, false, 100)
NIFT_RT_BUILTIN(StackSize, "size", Stack, 0, 0, kInt, Fixed, false, 60)
NIFT_RT_BUILTIN(StackEmpty, "empty", Stack, 0, 0, kBool, Fixed, false, 60)
NIFT_RT_BUILTIN(FnSame, "same", None, 2, 2, kBool, Fixed, true, 100)

// Managed input-stream byte results. Free Bytes factories remain deferred.
NIFT_RT_BUILTIN(StreamReadBytes, "read_bytes", Stream, 1, 1, kBytes, Fixed, true, 100)
NIFT_RT_BUILTIN(StreamReadAllBytes, "read_all_bytes", Stream, 0, 0, kBytes, Fixed, true, 100)
// Stream value I/O and the compiler's insertion/extraction entries. The
// operator entries have no source method name, so only `<<`/`>>` lowering can
// bind them.
NIFT_RT_BUILTIN(StreamReadVal, "read_val", Stream, 0, 0, kScalar | kArray | kObject | kMap | kSet | kStack, Fixed, true, 100)
NIFT_RT_BUILTIN(StreamWriteVal, "write_val", Stream, 1, 1, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(StreamInsert, "", Stream, 1, 1, kStream, Fixed, true, 100)
NIFT_RT_BUILTIN(StreamExtractValue, "", Stream, 1, 1, kScalar | kArray | kObject | kMap | kSet | kStack, Fixed, true, 100)

NIFT_RT_BUILTIN(FnMinify, "minify", None, 2, 2, kObject, Fixed, true, 300)
NIFT_RT_BUILTIN(FileWriteVal, "write_val", File, 1, 1, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(FileReadVal, "read_val", File, 0, 0, kScalar | kArray | kObject | kMap | kSet | kStack, Fixed, true, 100)
NIFT_RT_BUILTIN(FileAppend, "append", File, 1, 1, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(FilePrepend, "prepend", File, 1, 1, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(FileInsert, "insert", File, 2, 2, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(FileInsertBefore, "insert_before", File, 2, 2, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(FileInsertAfter, "insert_after", File, 2, 2, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(FileReplace, "replace", File, 2, 2, kInt, Fixed, true, 100)
NIFT_RT_BUILTIN(FileReplaceOnce, "replace_once", File, 2, 2, kNull, Fixed, true, 100)
// Free read(): one stdin line in a standalone script (bounded, EOF null).
NIFT_RT_BUILTIN(FreeRead, "read", None, 0, 0, kString | kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(FnSortedMap, "sorted_map", None, 0, 0, kMap, Fixed, false, 100)
NIFT_RT_BUILTIN(FnSortedSet, "sorted_set", None, 0, 0, kSet, Fixed, false, 100)

// R2: first-class cmd() builder and its methods. The constructor is internal
// (the compiler lowers cmd(...) with R1's ordered argument validation); the
// methods are ordinary Command-receiver natives.
NIFT_RT_BUILTIN(ProcessCmd, "<process-cmd>", None, 1, 255, kCommand, Fixed, true, 100)
NIFT_RT_BUILTIN(ProcessCmdArg, "arg", Command, 1, 1, kCommand, Fixed, true, 100)
NIFT_RT_BUILTIN(ProcessCmdSpread, "spread", Command, 1, 1, kCommand, Fixed, true, 100)
NIFT_RT_BUILTIN(ProcessCmdCwd, "cwd", Command, 1, 1, kCommand, Fixed, true, 100)
NIFT_RT_BUILTIN(ProcessCmdEnv, "env", Command, 2, 2, kCommand, Fixed, true, 100)
NIFT_RT_BUILTIN(ProcessCmdStdin, "stdin", Command, 1, 1, kCommand, Fixed, true, 100)
NIFT_RT_BUILTIN(ProcessCmdStdinText, "stdin_text", Command, 1, 1, kCommand, Fixed, true, 100)
NIFT_RT_BUILTIN(ProcessCmdStdout, "stdout", Command, 1, 2, kCommand, Fixed, true, 100)
NIFT_RT_BUILTIN(ProcessCmdStderr, "stderr", Command, 1, 2, kCommand, Fixed, true, 100)
NIFT_RT_BUILTIN(ProcessCmdStderrToStdout, "stderr_to_stdout", Command, 0, 1, kCommand, Fixed, true, 100)
NIFT_RT_BUILTIN(ProcessCmdPipe, "pipe", Command, 1, 1, kCommand, Fixed, true, 100)
NIFT_RT_BUILTIN(ProcessCmdRun, "run", Command, 0, 0, kObject, Fixed, true, 100)

// Internal to the compiler's synchronous process-call lowering.
NIFT_RT_BUILTIN(ProcessCheck, "<process-check>", None, 0, 0, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(ProcessArg, "<process-argument>", None, 1, 2, kAny, Fixed, true, 100)
NIFT_RT_BUILTIN(ProcessSpread, "<process-spread>", None, 1, 2, kArray, Fixed, true, 100)
NIFT_RT_BUILTIN(ProcessRun, "<process-run>", None, 1, 255, kObject, Fixed, true, 100)
NIFT_RT_BUILTIN(ProcessRunStdout, "<process-run-stdout>", None, 2, 255, kObject, Fixed, true, 100)
// General injection (R4): reads a file through the Host layer. JSON objects,
// arrays and scalars use the strict JSON fast path; a top-level JSON string or
// any non-JSON source is evaluated by the bounded Runtime 2.0 expression
// evaluator (the compiler supplies the caller binding snapshot as arg 2).
NIFT_RT_BUILTIN(Inject, "inject", None, 1, 1, kScalar | kArray | kObject, Fixed, true, 100)
// R4 lowering: prepare reads/classifies JSON without a caller snapshot; eval
// only runs when the source is an expression and receives the snapshot then.
NIFT_RT_BUILTIN(InjectPrepare, "<inject-prepare>", None, 1, 1, kArray, Fixed, true, 100)
NIFT_RT_BUILTIN(InjectEval, "<inject-eval>", None, 2, 2, kScalar | kArray | kObject, Fixed, true, 100)

// R1: internal lowering for native argument contracts. These are never
// script-visible (angle-bracket names are not public native functions).
// NativeArgCheck validates one sequential argument (or receiver state) before
// the next argument is evaluated. PathStage* resolve and validate filesystem
// path operands one at a time and then run copy/move/remove on the staged set.
NIFT_RT_BUILTIN(NativeArgCheck, "<native-arg-check>", None, 4, 4, kNull, Fixed, true, 60)
NIFT_RT_BUILTIN(PathStageAdd, "<path-stage-add>", None, 3, 3, kArray, Fixed, true, 100)
NIFT_RT_BUILTIN(PathStageCommit, "<path-stage-commit>", None, 3, 3, kNull, Fixed, true, 100)
NIFT_RT_BUILTIN(NativeFamilyCheck, "<native-family-check>", None, 2, 2, kBool, Fixed, false, 60)
