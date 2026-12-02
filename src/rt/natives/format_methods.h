#pragma once
// Family F6 of the CP14 built-ins: conversion and formatting. to_string on
// numbers, bools and null; the presentation methods stringify, prettify and
// highlight on any plain value; the free functions html_escape, attr_escape,
// url_encode, type and the is_* predicates. Semantics are legacy's
// (ParserExpression.cpp: serialize_value, public_type, the escape family),
// with the differences listed in docs/runtime-2/checkpoints/cp14-builtins-design.md.
#include "rt/natives/builtin.h"

#include <string>

namespace nift::rt::natives {

Status scalar_to_string(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fmt_stringify(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fmt_prettify(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fmt_highlight(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_html_escape(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_attr_escape(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_url_encode(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_type(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_is_null(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_is_bool(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_is_number(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_is_int(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_is_float(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_is_string(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_is_bytes(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_is_array(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_is_object(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_is_struct(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_is_function(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_is_collection(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);
Status fn_is_enum(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error);

// Legacy serialize_value for plain values (null, bool, numbers, strings,
// arrays, objects, Errors, map/set/stack and, B3, struct instances with their
// descriptor's privacy; bytes, functions and handles are serialization
// errors). False with `error` set on failure; a kind that cannot reach the
// serializer (a cell) is reported through `internal`.
bool serialize(const Value& value, bool pretty, std::string& out, std::string& error, bool& internal);
// write_val's serialization: compact, rejecting Error values (legacy
// serialize_value(..., reject_errors=true)); bytes, functions and handles are
// rejected by the serializer itself, as are values nested deeper than 128.
bool serialize_value(const Value& value, std::string& out, std::string& error, bool& internal);

// B0 (docs/runtime-2/checkpoints/b0-safety.md): the ordinary error text for a
// value that has no text form in an interpolation (`"$[v]"`) or a string
// append: a function, handle or future, a map/set/stack, a struct instance,
// an array or object, an Error, bytes. Null for a value that has one.
const char* unrenderable_text(const Value& value);

// Legacy public_type for the value kinds rt has ("int"/"float" by value).
const char* public_type_name(const Value& value);

} // namespace nift::rt::natives
