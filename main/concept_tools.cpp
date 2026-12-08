/**************************************************************************/
/*  concept_tools.cpp                                                     */
/**************************************************************************/
/* Concept Engine: see concept_tools.h.                                    */
/**************************************************************************/

#include "concept_tools.h"

#ifdef DEBUG_ENABLED

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/image.h"
#include "core/io/json.h"
#include "core/io/logger.h"
#include "core/io/stream_peer_tcp.h"
#include "core/io/tcp_server.h"
#include "core/object/script_backtrace.h"
#include "core/object/script_language.h"
#include "core/os/mutex.h"
#include "core/os/os.h"
#include "core/templates/local_vector.h"
#include "main/performance.h"
#include "scene/main/scene_tree.h"
#include "scene/main/viewport.h"
#include "scene/main/window.h"
#include "servers/rendering/rendering_server.h"

#ifdef MODULE_GDSCRIPT_ENABLED
#include "modules/gdscript/gdscript_analyzer.h"
#include "modules/gdscript/gdscript_parser.h"
#include "modules/gdscript/gdscript_warning.h"
#endif

namespace {

String log_json_path;
String profile_path;
int inspect_port = 0;
String inspect_dir; // --inspect-dir: the only folder /screenshot writes to (default user://inspect).

// The last errors and warnings, for the inspector's /errors.
const int ERROR_RING = 200;
Mutex error_mutex;
LocalVector<String> error_ring;
uint64_t error_total = 0;

class ConceptJsonLogger : public Logger {
	Ref<FileAccess> file;
	Mutex mutex;
	static thread_local bool busy;

public:
	explicit ConceptJsonLogger(const String &p_path) {
		if (!p_path.is_empty()) {
			file = FileAccess::open(p_path, FileAccess::WRITE);
		}
	}

	virtual void logv(const char *p_format, va_list p_list, bool p_err) override {}

	// Main::cleanup: the file is a RefCounted, and loggers outlive the ObjectDB.
	void close() {
		MutexLock lock(mutex);
		file.unref();
	}

	virtual void log_error(const char *p_function, const char *p_file, int p_line, const char *p_code, const char *p_rationale, bool p_editor_notify, ErrorType p_type, const Vector<Ref<ScriptBacktrace>> &p_script_backtraces) override {
		if (busy) {
			return; // An error while writing an error: drop it, don't recurse.
		}
		busy = true;
		static const char *TYPES[] = { "error", "warning", "script_error", "shader_error" };
		Dictionary d;
		d["time_ms"] = OS::get_singleton()->get_ticks_msec();
		d["frame"] = Engine::get_singleton()->get_process_frames();
		d["type"] = TYPES[CLAMP(int(p_type), 0, 3)];
		const String rationale = String::utf8(p_rationale ? p_rationale : "");
		const String code = String::utf8(p_code ? p_code : "");
		d["message"] = rationale.is_empty() ? code : rationale;
		d["code"] = code;
		d["function"] = String::utf8(p_function ? p_function : "");
		d["file"] = String::utf8(p_file ? p_file : "");
		d["line"] = p_line;
		Array stack;
		for (const Ref<ScriptBacktrace> &bt : p_script_backtraces) {
			if (bt.is_null()) {
				continue;
			}
			for (int i = 0; i < bt->get_frame_count(); i++) {
				Dictionary f;
				f["file"] = bt->get_frame_file(i);
				f["line"] = bt->get_frame_line(i);
				f["function"] = bt->get_frame_function(i);
				stack.push_back(f);
			}
		}
		d["stack"] = stack;
		const String line = JSON::stringify(d, "", false);
		{
			MutexLock lock(mutex);
			if (file.is_valid()) {
				file->store_line(line);
				file->flush();
			}
		}
		{
			MutexLock lock(error_mutex);
			if (error_ring.size() >= (uint32_t)ERROR_RING) {
				error_ring.remove_at(0);
			}
			error_ring.push_back(line);
			error_total++;
		}
		busy = false;
	}
};

thread_local bool ConceptJsonLogger::busy = false;
ConceptJsonLogger *json_logger = nullptr;

/* The inspector: plain HTTP/1.0 GET on 127.0.0.1, one JSON answer per request. It changes nothing in the game;
   the only thing it writes is /screenshot's PNG, and only into the inspect folder. Requests must name the
   inspector itself as Host and carry no Origin, so a web page in a browser can't reach it (no DNS rebinding). */

struct InspectClient {
	Ref<StreamPeerTCP> peer;
	String request;
	CharString reply; // Sent without blocking the main thread, a piece per frame.
	int sent = 0;
	bool replying = false;
	uint64_t since = 0;
};

Ref<TCPServer> inspect_server;
LocalVector<InspectClient> inspect_clients;
HashSet<RID> measured_viewports;

SceneTree *_tree() {
	return Object::cast_to<SceneTree>(OS::get_singleton()->get_main_loop());
}

Dictionary _node_dict(Node *p_node, int p_depth, int &r_budget) {
	Dictionary d;
	d["name"] = p_node->get_name();
	d["type"] = p_node->get_class();
	Ref<Script> s = p_node->get_script();
	if (s.is_valid()) {
		d["script"] = s->get_path();
	}
	const int count = p_node->get_child_count();
	d["child_count"] = count;
	r_budget--;
	if (p_depth > 0 && count > 0) {
		Array children;
		for (int i = 0; i < count && r_budget > 0; i++) {
			children.push_back(_node_dict(p_node->get_child(i), p_depth - 1, r_budget));
		}
		d["children"] = children;
	}
	return d;
}

Variant _perf() {
	Dictionary d;
	Performance *perf = Performance::get_singleton();
	if (perf) {
		for (int i = 0; i < Performance::MONITOR_MAX; i++) {
			d[perf->get_monitor_name(Performance::Monitor(i))] = perf->get_monitor(Performance::Monitor(i));
		}
		TypedArray<StringName> custom = perf->get_custom_monitor_names();
		for (int i = 0; i < custom.size(); i++) {
			d[String(custom[i])] = perf->get_custom_monitor(custom[i]);
		}
	}
	d["frames_drawn"] = Engine::get_singleton()->get_frames_drawn();
	return d;
}

Variant _gpu() {
	Array out;
	SceneTree *tree = _tree();
	if (!tree || !tree->get_root()) {
		return out;
	}
	LocalVector<Viewport *> vps;
	vps.push_back(tree->get_root());
	TypedArray<Node> subs = tree->get_root()->find_children("*", "SubViewport", true, false);
	for (int i = 0; i < subs.size(); i++) {
		vps.push_back(Object::cast_to<Viewport>(subs[i]));
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	for (Viewport *vp : vps) {
		if (!vp) {
			continue;
		}
		const RID rid = vp->get_viewport_rid();
		if (!measured_viewports.has(rid)) {
			rs->viewport_set_measure_render_time(rid, true);
			measured_viewports.insert(rid);
		}
		Dictionary d;
		d["path"] = String(vp->get_path());
		d["size"] = vp->get_visible_rect().size;
		d["cpu_ms"] = rs->viewport_get_measured_render_time_cpu(rid);
		d["gpu_ms"] = rs->viewport_get_measured_render_time_gpu(rid);
		d["objects"] = rs->viewport_get_render_info(rid, RSE::VIEWPORT_RENDER_INFO_TYPE_VISIBLE, RSE::VIEWPORT_RENDER_INFO_OBJECTS_IN_FRAME);
		d["primitives"] = rs->viewport_get_render_info(rid, RSE::VIEWPORT_RENDER_INFO_TYPE_VISIBLE, RSE::VIEWPORT_RENDER_INFO_PRIMITIVES_IN_FRAME);
		d["draw_calls"] = rs->viewport_get_render_info(rid, RSE::VIEWPORT_RENDER_INFO_TYPE_VISIBLE, RSE::VIEWPORT_RENDER_INFO_DRAW_CALLS_IN_FRAME);
		out.push_back(d);
	}
	return out;
}

Variant _node(const String &p_path) {
	SceneTree *tree = _tree();
	Dictionary d;
	Node *n = tree && tree->get_root() ? tree->get_root()->get_node_or_null(NodePath(p_path)) : nullptr;
	if (!n) {
		d["error"] = "no node at " + p_path;
		return d;
	}
	d["path"] = String(n->get_path());
	d["type"] = n->get_class();
	Dictionary props;
	List<PropertyInfo> plist;
	n->get_property_list(&plist);
	for (const PropertyInfo &pi : plist) {
		if (!(pi.usage & (PROPERTY_USAGE_STORAGE | PROPERTY_USAGE_EDITOR | PROPERTY_USAGE_SCRIPT_VARIABLE)) || pi.type == Variant::NIL) {
			continue;
		}
		Variant value = n->get(pi.name);
		String v;
		if (value.is_array() && value.call("size").operator int64_t() > 64) {
			// Mesh data, images, big arrays: don't build megabytes of text on the main thread.
			v = vformat("<%s, %d elements>", Variant::get_type_name(value.get_type()), value.call("size").operator int64_t());
		} else {
			v = String(value);
			if (v.length() > 300) {
				v = v.substr(0, 300) + "...";
			}
		}
		props[pi.name] = v;
	}
	d["properties"] = props;
	return d;
}

String _inspect_dir_abs() {
	const String dir = inspect_dir.is_empty() ? String("user://inspect") : inspect_dir;
	return ProjectSettings::get_singleton()->globalize_path(dir).simplify_path();
}

// /screenshot?name=shot.png saves into the inspect folder; /screenshot?path=<absolute> only when inside it.
Variant _screenshot(const String &p_name, const String &p_path) {
	Dictionary d;
	SceneTree *tree = _tree();
	const String dir = _inspect_dir_abs();
	String path;
	if (!p_name.is_empty()) {
		if (p_name.contains_char('/') || p_name.contains_char('\\') || p_name.contains("..") || p_name.contains_char(':') || p_name.get_extension().to_lower() != "png") {
			d["error"] = "name must be a plain file name ending in .png";
			return d;
		}
		path = dir.path_join(p_name);
	} else if (!p_path.is_empty() && p_path.is_absolute_path()) {
		path = p_path.replace_char('\\', '/').simplify_path();
		if (!path.to_lower().begins_with(dir.to_lower() + "/") || path.get_extension().to_lower() != "png") {
			d["error"] = "path must be a .png inside the inspect folder " + dir + " (set it with --inspect-dir)";
			return d;
		}
	} else {
		d["error"] = "give /screenshot?name=shot.png (saved in " + dir + ")";
		return d;
	}
	if (!tree || !tree->get_root()) {
		d["error"] = "no scene tree";
		return d;
	}
	DirAccess::make_dir_recursive_absolute(path.get_base_dir());
	const String p_path_out = path;
	Ref<Image> img = tree->get_root()->get_texture()->get_image();
	if (img.is_null()) {
		d["error"] = "no frame yet";
		return d;
	}
	d["ok"] = img->save_png(p_path_out) == OK;
	d["path"] = p_path_out;
	d["size"] = img->get_size();
	return d;
}

Variant _errors() {
	Dictionary d;
	Array list;
	MutexLock lock(error_mutex);
	for (const String &s : error_ring) {
		list.push_back(JSON::parse_string(s));
	}
	d["total"] = error_total;
	d["last"] = list;
	return d;
}

// Only requests that name the inspector itself as Host and carry no Origin (a browser page always sends one
// for cross-site requests, and a DNS-rebound page's Host isn't 127.0.0.1/localhost).
bool _request_allowed(const String &p_request) {
	const Vector<String> lines = p_request.split("\n", false);
	String host;
	for (int i = 1; i < lines.size(); i++) {
		const String line = lines[i].strip_edges();
		const String key = line.get_slicec(':', 0).strip_edges().to_lower();
		if (key == "origin") {
			return false;
		}
		if (key == "host") {
			host = line.substr(line.find_char(':') + 1).strip_edges().to_lower();
		}
	}
	const String port = itos(inspect_port);
	return host == "127.0.0.1:" + port || host == "localhost:" + port;
}

String _answer(const String &p_request) {
	if (!_request_allowed(p_request)) {
		return "HTTP/1.0 403 Forbidden\r\nContent-Type: text/plain\r\nContent-Length: 9\r\nConnection: close\r\n\r\nForbidden";
	}
	// "GET /path?query HTTP/1.x"
	const String target = p_request.get_slicec('\n', 0).strip_edges().get_slicec(' ', 1);
	const String path = target.get_slicec('?', 0);
	Dictionary query;
	if (target.contains_char('?')) {
		const Vector<String> pairs = target.get_slicec('?', 1).split("&", false);
		for (const String &kv : pairs) {
			query[kv.get_slicec('=', 0).uri_decode()] = kv.get_slicec('=', 1).uri_decode();
		}
	}
	Variant body;
	if (path == "/" || path == "/help") {
		Dictionary d;
		d["endpoints"] = String("/perf, /tree?root=/root&depth=3, /node?path=/root/..., /gpu, /errors, /screenshot?name=<file.png>");
		d["inspect_dir"] = _inspect_dir_abs();
		body = d;
	} else if (path == "/perf") {
		body = _perf();
	} else if (path == "/tree") {
		SceneTree *tree = _tree();
		Node *root = tree && tree->get_root() ? tree->get_root()->get_node_or_null(NodePath(String(query.get("root", "/root")))) : nullptr;
		int budget = 5000;
		body = root ? Variant(_node_dict(root, CLAMP(int(String(query.get("depth", "3")).to_int()), 0, 64), budget)) : Variant("no such root");
	} else if (path == "/node") {
		body = _node(String(query.get("path", "")));
	} else if (path == "/gpu") {
		body = _gpu();
	} else if (path == "/errors") {
		body = _errors();
	} else if (path == "/screenshot") {
		body = _screenshot(String(query.get("name", "")), String(query.get("path", "")));
	} else {
		Dictionary d;
		d["error"] = "unknown endpoint " + path + " (see /help)";
		body = d;
	}
	const CharString json = JSON::stringify(body, " ", false).utf8();
	return "HTTP/1.0 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + itos(json.length()) + "\r\nConnection: close\r\n\r\n" + String::utf8(json.get_data());
}

#ifdef MODULE_GDSCRIPT_ENABLED
void _collect_scripts(const String &p_dir, Vector<String> &r_out) {
	Ref<DirAccess> da = DirAccess::open(p_dir);
	if (da.is_null() || da->file_exists(".gdignore")) {
		return;
	}
	da->list_dir_begin();
	for (String f = da->get_next(); !f.is_empty(); f = da->get_next()) {
		if (f.begins_with(".")) {
			continue;
		}
		const String full = p_dir.path_join(f);
		if (da->current_is_dir()) {
			_collect_scripts(full, r_out);
		} else if (f.get_extension() == "gd") {
			r_out.push_back(full);
		}
	}
	da->list_dir_end();
}
#endif

} // namespace

void ConceptTools::set_log_json(const String &p_path) {
	log_json_path = p_path;
}

void ConceptTools::set_profile_path(const String &p_path) {
	profile_path = p_path;
}

void ConceptTools::set_inspect_port(int p_port) {
	inspect_port = p_port;
}

void ConceptTools::set_inspect_dir(const String &p_dir) {
	inspect_dir = p_dir;
}

void ConceptTools::install_logger() {
	if (log_json_path.is_empty() && inspect_port == 0) {
		return;
	}
	json_logger = memnew(ConceptJsonLogger(log_json_path));
	OS::get_singleton()->add_logger(json_logger);
}

void ConceptTools::on_start() {
	if (!profile_path.is_empty()) {
		for (int i = 0; i < ScriptServer::get_language_count(); i++) {
			ScriptServer::get_language(i)->profiling_set_save_native_calls(true);
			ScriptServer::get_language(i)->profiling_start();
		}
		print_line("Concept: GDScript profiling on; written to " + profile_path + " on exit.");
	}
	if (inspect_port > 0) {
		inspect_server.instantiate();
		if (inspect_server->listen(inspect_port, IPAddress("127.0.0.1")) == OK) {
			print_line(vformat("Concept: inspector on http://127.0.0.1:%d/ (read-only).", inspect_port));
		} else {
			ERR_PRINT(vformat("Concept: the inspector couldn't listen on 127.0.0.1:%d (in use?).", inspect_port));
			inspect_server.unref();
		}
	}
}

void ConceptTools::iteration() {
	if (inspect_server.is_null()) {
		return;
	}
	while (inspect_server->is_connection_available()) {
		InspectClient c;
		c.peer = inspect_server->take_connection();
		c.since = OS::get_singleton()->get_ticks_msec();
		if (c.peer.is_valid()) {
			inspect_clients.push_back(c);
		}
	}
	const uint64_t now = OS::get_singleton()->get_ticks_msec();
	for (int64_t i = int64_t(inspect_clients.size()) - 1; i >= 0; i--) {
		InspectClient &c = inspect_clients[i];
		c.peer->poll();
		bool done = c.peer->get_status() != StreamPeerSocket::STATUS_CONNECTED || now - c.since > 3000;
		if (!done && !c.replying) {
			const int avail = c.peer->get_available_bytes();
			if (avail > 0) {
				Vector<uint8_t> buf;
				buf.resize(avail);
				int got = 0;
				c.peer->get_partial_data(buf.ptrw(), avail, got);
				c.request += String::utf8((const char *)buf.ptr(), got);
			}
			if (c.request.contains("\r\n\r\n") || c.request.contains("\n\n")) {
				c.reply = _answer(c.request).utf8();
				c.sent = 0;
				c.replying = true;
			} else if (c.request.length() > 8192) {
				done = true;
			}
		}
		if (!done && c.replying) {
			// Never block the game on a slow reader: send what the socket takes now, the rest next frame.
			int put = 0;
			if (c.peer->put_partial_data((const uint8_t *)c.reply.get_data() + c.sent, c.reply.length() - c.sent, put) != OK) {
				done = true;
			} else {
				c.sent += put;
				done = c.sent >= c.reply.length();
			}
		}
		if (done) {
			c.peer->disconnect_from_host();
			inspect_clients.remove_at(i);
		}
	}
}

void ConceptTools::on_cleanup() {
	if (json_logger) {
		json_logger->close();
	}
	if (inspect_server.is_valid()) {
		for (InspectClient &c : inspect_clients) {
			c.peer->disconnect_from_host();
		}
		inspect_clients.clear();
		inspect_server->stop();
		inspect_server.unref();
	}
	if (!profile_path.is_empty()) {
		// Per function: self time (in it, not in what it calls), total time, calls; sorted by self time.
		const int max = 1 << 16;
		LocalVector<ScriptLanguage::ProfilingInfo> info;
		info.resize(max);
		Ref<FileAccess> f = FileAccess::open(profile_path, FileAccess::WRITE);
		if (f.is_valid()) {
			f->store_line("self_ms,total_ms,calls,self_us_per_call,function");
			for (int l = 0; l < ScriptServer::get_language_count(); l++) {
				ScriptLanguage *lang = ScriptServer::get_language(l);
				const int n = lang->profiling_get_accumulated_data(info.ptr(), max);
				lang->profiling_stop();
				LocalVector<ScriptLanguage::ProfilingInfo> rows;
				for (int i = 0; i < n; i++) {
					if (info[i].call_count > 0) { // Every compiled function is listed; only the ones that ran matter.
						rows.push_back(info[i]);
					}
				}
				struct BySelf {
					bool operator()(const ScriptLanguage::ProfilingInfo &a, const ScriptLanguage::ProfilingInfo &b) const { return a.self_time > b.self_time; }
				};
				rows.sort_custom<BySelf>();
				for (const ScriptLanguage::ProfilingInfo &p : rows) {
					String sig = String(p.signature).replace("\"", "'");
					f->store_line(vformat("%.3f,%.3f,%d,%.2f,\"%s\"", p.self_time / 1000.0, p.total_time / 1000.0, p.call_count,
							p.call_count ? double(p.self_time) / double(p.call_count) : 0.0, sig));
				}
			}
		}
	}
}

int ConceptTools::check_scripts(bool p_warnings) {
#ifdef MODULE_GDSCRIPT_ENABLED
	if (!FileAccess::exists(ProjectSettings::get_singleton()->get_global_class_list_path())) {
		// class_name lookups come from this cache: without it every script that names a global class "fails".
		print_line("CHECK_SCRIPTS warning: no global class cache (" + ProjectSettings::get_singleton()->get_global_class_list_path() +
				"); import the project first (--headless --import), or class_name lookups report false errors.");
	}
	Vector<String> files;
	_collect_scripts("res://", files);
	int errors = 0;
	int warnings = 0;
	int bad_files = 0;
	const uint64_t t0 = OS::get_singleton()->get_ticks_msec();
	for (const String &path : files) {
		const String src = FileAccess::get_file_as_string(path);
		GDScriptParser parser;
		const Error err = parser.parse(src, path, false);
		if (err == OK) {
			GDScriptAnalyzer analyzer(&parser);
			analyzer.analyze();
		}
		const int before = errors;
		for (const GDScriptParser::ParserError &e : parser.get_errors()) {
			print_line(vformat("%s:%d:%d: error: %s", path, e.start_line, e.start_column, e.message));
			errors++;
		}
		if (errors > before) {
			bad_files++;
		}
		for (const GDScriptWarning &w : parser.get_warnings()) {
			warnings++;
			if (p_warnings) {
				print_line(vformat("%s:%d: warning: %s (%s)", path, w.start_line, w.get_message(), w.get_name()));
			}
		}
	}
	print_line(vformat("CHECK_SCRIPTS %d files, %d errors in %d files, %d warnings, %d ms", files.size(), errors, bad_files, warnings,
			OS::get_singleton()->get_ticks_msec() - t0));
	return errors > 0 ? EXIT_FAILURE : EXIT_SUCCESS;
#else
	print_line("CHECK_SCRIPTS: this build has no GDScript module.");
	return EXIT_FAILURE;
#endif
}

#else // !DEBUG_ENABLED: release templates have none of it.

void ConceptTools::set_log_json(const String &p_path) {}
void ConceptTools::set_profile_path(const String &p_path) {}
void ConceptTools::set_inspect_port(int p_port) {}
void ConceptTools::set_inspect_dir(const String &p_dir) {}
void ConceptTools::install_logger() {}
void ConceptTools::on_start() {}
void ConceptTools::iteration() {}
void ConceptTools::on_cleanup() {}
int ConceptTools::check_scripts(bool p_warnings) {
	return 1;
}

#endif // DEBUG_ENABLED
