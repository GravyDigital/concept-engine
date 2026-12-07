/**************************************************************************/
/*  logger.cpp                                                            */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "logger.h"

#include "core/core_globals.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/object/script_backtrace.h"
#include "core/os/time.h"
#include "core/string/regex.h"
#include "core/templates/rb_set.h"

#include <cstdio>

#if defined(MINGW_ENABLED) || defined(_MSC_VER)
#define sprintf sprintf_s
#endif

bool Logger::should_log(bool p_err) {
	return (!p_err || CoreGlobals::print_error_enabled) && (p_err || CoreGlobals::print_line_enabled);
}

void Logger::set_flush_stdout_on_print(bool p_value) {
	_flush_stdout_on_print = p_value;
}

void Logger::log_error(const char *p_function, const char *p_file, int p_line, const char *p_code, const char *p_rationale, bool p_editor_notify, ErrorType p_type, const Vector<Ref<ScriptBacktrace>> &p_script_backtraces) {
	if (!should_log(true)) {
		return;
	}

	const char *err_type = error_type_string(p_type);

	const char *err_details;
	if (p_rationale && *p_rationale) {
		err_details = p_rationale;
	} else {
		err_details = p_code;
	}

	logf_error("%s: %s\n", err_type, err_details);
	logf_error("   at: %s (%s:%i)\n", p_function, p_file, p_line);

	for (const Ref<ScriptBacktrace> &backtrace : p_script_backtraces) {
		if (!backtrace->is_empty()) {
			logf_error("%s\n", backtrace->format(3).utf8().get_data());
		}
	}
}

void Logger::logf(const char *p_format, ...) {
	if (!should_log(false)) {
		return;
	}

	va_list argp;
	va_start(argp, p_format);

	logv(p_format, argp, false);

	va_end(argp);
}

void Logger::logf_error(const char *p_format, ...) {
	if (!should_log(true)) {
		return;
	}

	va_list argp;
	va_start(argp, p_format);

	logv(p_format, argp, true);

	va_end(argp);
}

void RotatedFileLogger::clear_old_backups() {
	int max_backups = max_files - 1; // -1 for the current file

	String basename = base_path.get_file().get_basename();
	String extension = base_path.get_extension();

	Ref<DirAccess> da = DirAccess::open(base_path.get_base_dir());
	if (da.is_null()) {
		return;
	}

	da->list_dir_begin();
	String f = da->get_next();
	// backups is a RBSet because it guarantees that iterating on it is done in sorted order.
	// RotatedFileLogger depends on this behavior to delete the oldest log file first.
	RBSet<String> backups;
	while (!f.is_empty()) {
		if (!da->current_is_dir() && f.begins_with(basename) && f.get_extension() == extension && f != base_path.get_file()) {
			backups.insert(f);
		}
		f = da->get_next();
	}
	da->list_dir_end();

	if (backups.size() > max_backups) {
		// since backups are appended with timestamp and Set iterates them in sorted order,
		// first backups are the oldest
		int to_delete = backups.size() - max_backups;
		for (RBSet<String>::Element *E = backups.front(); E && to_delete > 0; E = E->next(), --to_delete) {
			da->remove(E->get());
		}
	}
}

void RotatedFileLogger::rotate_file() {
	file.unref();

	if (FileAccess::exists(base_path)) {
		if (max_files > 1) {
			String timestamp = Time::get_singleton()->get_datetime_string_from_system().replace_char(':', '.');
			String backup_name = base_path.get_basename() + timestamp;
			if (!base_path.get_extension().is_empty()) {
				backup_name += "." + base_path.get_extension();
			}

			Ref<DirAccess> da = DirAccess::open(base_path.get_base_dir());
			if (da.is_valid()) {
				da->copy(base_path, backup_name);
			}
			clear_old_backups();
		}
	} else {
		Ref<DirAccess> da = DirAccess::create(DirAccess::ACCESS_USERDATA);
		if (da.is_valid()) {
			da->make_dir_recursive(base_path.get_base_dir());
		}
	}

	file = FileAccess::open(base_path, FileAccess::WRITE);
	ERR_FAIL_COND_MSG(file.is_null(), "Failed to open log file for writing: " + base_path);
	file->detach_from_objectdb(); // Note: This FileAccess instance will exist longer than ObjectDB, therefore can't be registered in ObjectDB.
}

RotatedFileLogger::RotatedFileLogger(const String &p_base_path, int p_max_files) :
		base_path(p_base_path.simplify_path()),
		max_files(p_max_files > 0 ? p_max_files : 1) {
	rotate_file();

	strip_ansi_regex.instantiate();
	strip_ansi_regex->detach_from_objectdb(); // Note: This RegEx instance will exist longer than ObjectDB, therefore can't be registered in ObjectDB.
	strip_ansi_regex->compile("\u001b\\[((?:\\d|;)*)([a-zA-Z])");
}

void RotatedFileLogger::logv(const char *p_format, va_list p_list, bool p_err) {
	if (!should_log(p_err)) {
		return;
	}

	if (file.is_valid()) {
		const int static_buf_size = 512;
		char static_buf[static_buf_size];
		char *buf = static_buf;
		va_list list_copy;
		va_copy(list_copy, p_list);
		int len = vsnprintf(buf, static_buf_size, p_format, p_list);
		if (len >= static_buf_size) {
			buf = (char *)Memory::alloc_static(len + 1);
			vsnprintf(buf, len + 1, p_format, list_copy);
		}
		va_end(list_copy);

		// Strip ANSI escape codes (such as those inserted by `print_rich()`)
		// before writing to file, as text editors cannot display those
		// correctly.
		file->store_string(strip_ansi_regex->sub(String::utf8(buf), "", true));

		if (len >= static_buf_size) {
			Memory::free_static(buf);
		}

		if (p_err || _flush_stdout_on_print) {
			// Don't always flush when printing stdout to avoid performance
			// issues when `print()` is spammed in release builds.
			file->flush();
		}
	}
}

void StdLogger::logv(const char *p_format, va_list p_list, bool p_err) {
	if (!should_log(p_err)) {
		return;
	}

	if (p_err) {
		vfprintf(stderr, p_format, p_list);
	} else {
		vprintf(p_format, p_list);
		if (_flush_stdout_on_print) {
			// Don't always flush when printing stdout to avoid performance
			// issues when `print()` is spammed in release builds.
			fflush(stdout);
		}
	}
}

void ConceptErrorLogger::_prune_logs(bool p_clean_session_exit) {
	Ref<DirAccess> da = DirAccess::open(log_dir);
	if (da.is_null()) {
		return;
	}
	da->list_dir_begin();
	Vector<String> files;
	String fname = da->get_next();
	while (!fname.is_empty()) {
		if (!da->current_is_dir() && fname.begins_with("concept_errors_") && fname.ends_with(".log")) {
			files.push_back(fname);
		}
		fname = da->get_next();
	}
	da->list_dir_end();

	if (files.is_empty()) {
		return;
	}
	files.sort(); // Lexicographical sort puts oldest timestamp first.

	const uint64_t now_unix = Time::get_singleton() ? uint64_t(Time::get_singleton()->get_unix_time_from_system()) : 0;
	const uint64_t max_age_sec = uint64_t(MAX(1, retention_days)) * 86400ULL;

	Vector<String> kept;
	for (const String &f : files) {
		const String full = log_dir.path_join(f);
		if (p_clean_session_exit) {
			// Session completed with 0 errors: auto-clean resolved error logs so the folder stays tidy.
			da->remove(f);
			continue;
		}
		if (now_unix > 0) {
			const uint64_t mtime = FileAccess::get_modified_time(full);
			if (mtime > 0 && now_unix > mtime && (now_unix - mtime) > max_age_sec) {
				da->remove(f);
				continue;
			}
		}
		kept.push_back(f);
	}

	// Enforce max_files cap (oldest first).
	int excess = kept.size() - MAX(1, max_files);
	for (int i = 0; i < excess; i++) {
		da->remove(kept[i]);
	}
}

void ConceptErrorLogger::_ensure_file_open() {
	if (file.is_valid()) {
		return;
	}
	DirAccess::make_dir_recursive_absolute(log_dir);
	String ts = "session";
	if (Time::get_singleton()) {
		const Dictionary dt = Time::get_singleton()->get_datetime_dict_from_system();
		ts = vformat("%04d-%02d-%02d_%02d-%02d-%02d", int(dt["year"]), int(dt["month"]), int(dt["day"]), int(dt["hour"]), int(dt["minute"]), int(dt["second"]));
	}
	const String path = log_dir.path_join(vformat("concept_errors_%s.log", ts));
	file = FileAccess::open(path, FileAccess::WRITE);
	if (file.is_valid()) {
		file->detach_from_objectdb();
		file->store_string(vformat("=== Concept Engine Error Log (%s) ===\n", ts));
		file->flush();
	}
}

ConceptErrorLogger::ConceptErrorLogger(const String &p_log_dir, int p_max_files, int p_retention_days) :
		log_dir(p_log_dir.simplify_path()),
		max_files(MAX(1, p_max_files)),
		retention_days(MAX(1, p_retention_days)) {
	_prune_logs(false);
}

ConceptErrorLogger::~ConceptErrorLogger() {
	MutexLock lock(mutex);
	if (file.is_valid()) {
		file->flush();
		file.unref();
	} else if (error_count == 0) {
		// Clean run with 0 errors: auto-prune old resolved error logs.
		_prune_logs(true);
	}
}

void ConceptErrorLogger::logv(const char *p_format, va_list p_list, bool p_err) {
	// Only log_error() writes structured error diagnostics (keeps file clean & noise-free).
}

void ConceptErrorLogger::log_error(const char *p_function, const char *p_file, int p_line, const char *p_code, const char *p_rationale, bool p_editor_notify, ErrorType p_type, const Vector<Ref<ScriptBacktrace>> &p_script_backtraces) {
	// Skip benign warnings to avoid log spam; record errors, script errors, and shader errors.
	if (p_type == ERR_WARNING) {
		return;
	}

	MutexLock lock(mutex);
	_ensure_file_open();
	if (file.is_null()) {
		return;
	}

	error_count++;
	const char *type_str = "ERROR";
	switch (p_type) {
		case ERR_SCRIPT:
			type_str = "SCRIPT_ERROR";
			break;
		case ERR_SHADER:
			type_str = "SHADER_ERROR";
			break;
		default:
			type_str = "ERROR";
			break;
	}

	String time_str = "00:00:00";
	if (Time::get_singleton()) {
		const Dictionary dt = Time::get_singleton()->get_datetime_dict_from_system();
		time_str = vformat("%02d:%02d:%02d", int(dt["hour"]), int(dt["minute"]), int(dt["second"]));
	}

	const String msg = (p_rationale && *p_rationale) ? String::utf8(p_rationale) : (p_code ? String::utf8(p_code) : String());
	const String fn = p_function ? String::utf8(p_function) : String();
	const String src = p_file ? String::utf8(p_file) : String();

	file->store_string(vformat("[%s] [%s] %s\n   at: %s (%s:%d)\n", time_str, type_str, msg, fn, src, p_line));
	for (const Ref<ScriptBacktrace> &bt : p_script_backtraces) {
		if (bt.is_valid() && !bt->is_empty()) {
			file->store_string(bt->format(3) + "\n");
		}
	}
	file->flush();
}

CompositeLogger::CompositeLogger(const Vector<Logger *> &p_loggers) :
		loggers(p_loggers) {
}

void CompositeLogger::logv(const char *p_format, va_list p_list, bool p_err) {
	if (!should_log(p_err)) {
		return;
	}

	for (int i = 0; i < loggers.size(); ++i) {
		va_list list_copy;
		va_copy(list_copy, p_list);
		loggers[i]->logv(p_format, list_copy, p_err);
		va_end(list_copy);
	}
}

void CompositeLogger::log_error(const char *p_function, const char *p_file, int p_line, const char *p_code, const char *p_rationale, bool p_editor_notify, ErrorType p_type, const Vector<Ref<ScriptBacktrace>> &p_script_backtraces) {
	if (!should_log(true)) {
		return;
	}

	for (int i = 0; i < loggers.size(); ++i) {
		loggers[i]->log_error(p_function, p_file, p_line, p_code, p_rationale, p_editor_notify, p_type, p_script_backtraces);
	}
}

void CompositeLogger::add_logger(Logger *p_logger) {
	loggers.push_back(p_logger);
}

CompositeLogger::~CompositeLogger() {
	for (int i = 0; i < loggers.size(); ++i) {
		memdelete(loggers[i]);
	}
}
