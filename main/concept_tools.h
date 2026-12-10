/**************************************************************************/
/*  concept_tools.h                                                       */
/**************************************************************************/
/* Concept Engine: command-line tools for working on a project, in debug   */
/* and editor builds only (none of it is compiled into a release template). */
/* Every one is off unless its flag is given:                              */
/*   --check-scripts[-warnings]  parse and type-check every .gd, then quit  */
/*   --check-scenes              load every scene/resource, report missing  */
/*                               files, unknown types, broken connections   */
/*   --log-json <file>           every error and warning as a JSON line     */
/*   --log-json-prints           ... and print()/printerr() lines too       */
/*   --profile-gdscript <file>   per-function GDScript time, written on exit */
/*   --profile-gdscript-frames <file>  the top 5 functions of every frame   */
/*   --inspect <port>            a JSON view of the running game on         */
/*                               127.0.0.1:<port>; changes nothing, writes  */
/*                               only screenshots, into --inspect-dir <dir> */
/*                               (default user://inspect)                   */
/*   --inspect-write             adds /set /call /input to --inspect; they  */
/*                               need the token it prints (inspect_token.txt) */
/*   --offscreen                 real rendering, but the window is never    */
/*                               shown, never takes focus or the mouse, and */
/*                               frames are drawn without being presented   */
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
	static void set_inspect_write(bool p_enabled);
	static void set_log_json_prints(bool p_enabled);
	static void set_profile_frames_path(const String &p_path);
	static void set_offscreen(bool p_enabled);
	// --offscreen: read by Main::iteration (draw without present) and DisplayServerWindows (never show, focus or
	// capture). Always false in release templates.
	static bool is_offscreen();
	// After the standard loggers: the JSON logger (and the inspector's error list), when either flag is set.
	static void install_logger();

	// Main::start, Main::iteration, Main::cleanup.
	static void on_start();
	static void iteration();
	static void on_cleanup();

	// --check-scripts: every .gd under res:// parsed and analyzed; errors (and warnings) printed as
	// "res://path:line:column: error: message". Returns the exit code: 0 with no errors, 1 otherwise.
	static int check_scripts(bool p_warnings);

	// --check-scenes: every .tscn/.scn/.tres/.res under res:// loaded; missing dependencies, load errors, unknown node
	// types and signal connections to methods that don't exist printed as "res://path: error: message".
	// Returns the exit code.
	static int check_scenes();
};
