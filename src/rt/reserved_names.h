#pragma once
// Reservation categories for Runtime 2.0 (R6 owner ruling, Phase III).
//
// A registered native/built-in name is not reserved by itself: user functions,
// callable bindings and parameters resolve lexically (D-009 #3, D-182). Only
// genuine language syntax, template metadata (used by the template engine, not
// by script declarations) and the invocation bindings `args`/`cmd` stay
// reserved. `reserved_name` is the script-admission predicate: syntax plus
// invocation. `reserved_metadata_name` is exposed separately for the template
// binding rules and is not folded into ordinary script declarations.
#include <string_view>

namespace nift::rt {

// Language keywords, operators and receiver words (fn, struct, if, this, ...).
bool reserved_syntax_name(std::string_view name);
// Template metadata words (`title`, `content-path`, `loop`, template names).
// Reserved for template bindings; ordinary script declarations may use them.
bool reserved_metadata_name(std::string_view name);
// The script invocation bindings whose special meaning is preserved (`args`,
// `cmd`). A top-level entry script may still shadow them (args_cmd contract).
bool reserved_invocation_name(std::string_view name);
// Script-admission reservation: syntax or invocation. Never a mere built-in.
bool reserved_name(std::string_view name);

// F6 (D-102, D-106): method names whose legacy method head is tried before a plain object's callable field, so legacy
// reports "unknown value or malformed expression" where the VM would call the field (pinned: 46 names).
bool legacy_field_call_refused(std::string_view name);

} // namespace nift::rt
