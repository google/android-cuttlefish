/* SPDX-FileCopyrightText: 2026, Google LLC */
/* SPDX-License-Identifier: BSD-2-Clause */

#include <cstdarg>
#include <cstdio>
#include <string>

#include "absl/log/log.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"

extern "C" {
#define LOGMODULE log
#include "util/log.h"
}

namespace {

std::string FormatArgs(const char* fmt, va_list args) {
  va_list args_copy;
  va_copy(args_copy, args);
  int len = std::vsnprintf(nullptr, 0, fmt, args_copy);
  va_end(args_copy);
  if (len <= 0) {
    return "";
  }
  std::string out(static_cast<size_t>(len) + 1, '\0');
  std::vsnprintf(out.data(), out.size(), fmt, args);
  out.resize(static_cast<size_t>(len));
  return out;
}

void EmitLog(log_level loglevel, const char* module, const char* file,
             const char* func, int line, absl::string_view message) {
  const char* safe_file = file ? file : "<unknown>";
  const char* safe_module = module ? module : "";
  const char* safe_func = func ? func : "";
  std::string formatted =
      absl::StrFormat("%s:%s() %s", safe_module, safe_func, message);
  switch (loglevel) {
    case LOGLEVEL_NONE:
    case LOGLEVEL_ERROR:
      LOG(ERROR).AtLocation(safe_file, line) << formatted;
      break;
    case LOGLEVEL_INFO:
      LOG(INFO).AtLocation(safe_file, line) << formatted;
      break;
    case LOGLEVEL_DEBUG:
      VLOG(1).AtLocation(safe_file, line) << formatted;
      break;
    case LOGLEVEL_TRACE:
      VLOG(2).AtLocation(safe_file, line) << formatted;
      break;
    case LOGLEVEL_WARNING:
    case LOGLEVEL_UNDEFINED:
    default:
      LOG(WARNING).AtLocation(safe_file, line) << formatted;
      break;
  }
}

}  // namespace

extern "C" {

void doLog(log_level loglevel, const char* module, log_level /*logdefault*/,
           log_level* /*status*/, const char* file, const char* func, int line,
           const char* msg, ...) {
  va_list args;
  va_start(args, msg);
  std::string formatted = FormatArgs(msg, args);
  va_end(args);
  EmitLog(loglevel, module, file, func, line, formatted);
}

void doLogBlob(log_level loglevel, const char* module, log_level /*logdefault*/,
               log_level* /*status*/, const char* file, const char* func,
               int line, const uint8_t* buffer, size_t size, const char* msg,
               ...) {
  va_list args;
  va_start(args, msg);
  std::string header = FormatArgs(msg, args);
  va_end(args);
  std::string hex =
      buffer ? absl::BytesToHexString(absl::string_view(
                   reinterpret_cast<const char*>(buffer), size))
             : "";
  EmitLog(loglevel, module, file, func, line,
          absl::StrFormat("%s (size=%zu): %s", header, size, hex));
}

}  // extern "C"
