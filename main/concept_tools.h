/**************************************************************************/
/*  concept_tools.h                                                       */
/**************************************************************************/
/* Concept Engine: command-line tools for working on a project, in debug   */
/* and editor builds only (none of it is compiled into a release template). */
/* Every one is off unless its flag is given:                              */
/*   --check-scripts[-warnings]  parse and type-check every .gd, then quit  */
/*   --log-json <file>           every error and warning as a JSON line     */
/*   --profile-gdscript <file>   per-function GDScript time, written on exit */
/*   --inspect <port>            a JSON view of the running game on         */
/*                               127.0.0.1:<port>; changes nothing, writes  */
/*                               only screenshots, into --inspect-dir <dir> */
/*                               (default user://inspect)                   */
/**************************************************************************/

#pragma once

#include "core/string/ustring.h"

class ConceptTools {
public:
	// From Main::setup's arguments.
	static void set_log_json(const String &p_path);
	static void set_profile_path(const String &p_path);
	static void set_inspect_port(int p_port);
	static void set_inspect_dir(const String &p_dir);
	// After the standard loggers: the JSON logger (and the inspector's error list), when either flag is set.
	static void install_logger();

	// Main::start, Main::iteration, Main::cleanup.
	static void on_start();
	static void iteration();
	static void on_cleanup();

	// --check-scripts: every .gd under res:// parsed and analyzed; errors (and warnings) printed as
	// "res://path:line:column: error: message". Returns the exit code: 0 with no errors, 1 otherwise.
	static int check_scripts(bool p_warnings);
};
