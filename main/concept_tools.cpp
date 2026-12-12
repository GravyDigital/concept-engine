/**************************************************************************/
/*  concept_tools.cpp                                                     */
/**************************************************************************/
/* Concept Engine: see concept_tools.h.                                    */
/**************************************************************************/

#include "concept_tools.h"

#ifdef DEBUG_ENABLED

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/core_string_names.h"
#include "core/input/input.h"
#include "core/input/input_event.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/image.h"
#include "core/io/json.h"
#include "core/io/logger.h"
#include "core/io/resource_loader.h"
#include "core/io/resource_uid.h"
#include "core/io/stream_peer_tcp.h"
#include "core/object/class_db.h"
#include "core/io/tcp_server.h"
#include "core/object/script_backtrace.h"
#include "core/object/script_language.h"
#include "core/os/mutex.h"
#include "core/os/os.h"
#include "core/templates/local_vector.h"
#include "core/variant/variant_parser.h"
#include "main/performance.h"
#include "scene/main/scene_tree.h"
#include "scene/main/viewport.h"
#include "scene/main/window.h"
#include "scene/resources/packed_scene.h"
#include "servers/rendering/renderer_rd/concept_pipeline_stats.h"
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
bool inspect_write = false; // --inspect-write: /set, /call and /input.
// With --inspect-write: a random token every /set, /call and /input must carry (?token= or an X-Inspect-Token
// header). Host/Origin checks only stop browsers; the token stops any other local process from driving the game.
String inspect_token;
bool log_json_prints = false; // --log-json-prints: print() and printerr() lines in the --log-json file too.
String profile_frames_path; // --profile-gdscript-frames: the top functions of every frame.
Ref<FileAccess> profile_frames_file;
bool offscreen = false; // --offscreen.

// Pipeline compilations (all sources), for "has the game stopped compiling shaders yet?".
const uint64_t SETTLE_FRAMES = 60;
const uint64_t SETTLE_MSEC = 1000;
uint64_t pipelines_compiled = 0;
uint64_t pipelines_change_frame = 0;
uint64_t pipelines_change_msec = 0;
bool pipelines_settled = false;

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

	// --log-json-prints: print() and printerr() (errors and warnings come through log_error, not here).
	virtual void logv(const char *p_format, va_list p_list, bool p_err) override {
		if (!log_json_prints || busy) {
			return;
		}
		{
			MutexLock lock(mutex);
			if (file.is_null()) {
				return;
			}
		}
		busy = true;
		char small[1024];
		va_list copy;
		va_copy(copy, p_list);
		const int len = vsnprintf(small, sizeof(small), p_format, copy);
		va_end(copy);
		String msg;
		if (len >= int(sizeof(small))) {
			LocalVector<char> big;
			big.resize(len + 1);
			vsnprintf(big.ptr(), len + 1, p_format, p_list);
			msg = String::utf8(big.ptr(), len);
		} else if (len > 0) {
			msg = String::utf8(small, len);
		}
		if (msg.ends_with("\n")) {
			msg = msg.substr(0, msg.length() - 1);
		}
		Dictionary d;
		d["time_ms"] = OS::get_singleton()->get_ticks_msec();
		d["frame"] = Engine::get_singleton()->get_process_frames();
		d["type"] = p_err ? "printerr" : "print";
		d["message"] = msg;
		const String line = JSON::stringify(d, "", false);
		{
			MutexLock lock(mutex);
			if (file.is_valid()) {
				file->store_line(line); // Not flushed per line (errors are): prints can come thousands a second.
			}
		}
		busy = false;
	}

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

/* The inspector: plain HTTP/1.0 GET on 127.0.0.1, one JSON answer per request. Without --inspect-write it changes
   nothing in the game; the only thing it writes is /screenshot's PNG, and only into the inspect folder. With
   --inspect-write, /set, /call and /input change the game (a local tool driving a test run). Requests must name
   the inspector itself as Host and carry no Origin, so a web page in a browser can't reach it (no DNS
   rebinding). The write endpoints also need the token printed at start and saved as inspect_token.txt in the
   inspect folder, and refuse values that would create objects or load resources (VariantParser's Object(...) and
   Resource(...)), and methods that free nodes, change scripts or call other methods by name.
   /wait answers only after the given number of frames, or once pipelines have settled. */

struct InspectClient {
	Ref<StreamPeerTCP> peer;
	// The raw bytes until the header ends, then decoded once: a multibyte UTF-8 character can be split between
	// two TCP reads, so decoding each read on its own would garble it.
	LocalVector<uint8_t> raw;
	String request;
	bool header_complete = false;
	CharString reply; // Sent without blocking the main thread, a piece per frame.
	int sent = 0;
	bool replying = false;
	uint64_t since = 0;
	// /wait: answer once this frame is reached (and pipelines have settled, if asked), or at the deadline.
	bool waiting = false;
	bool wait_settled = false;
	uint64_t wait_start = 0;
	uint64_t wait_frame = 0;
	uint64_t wait_deadline = 0;
};

Ref<TCPServer> inspect_server;
LocalVector<InspectClient> inspect_clients;
// /gpu turns on render-time measurement (it costs GPU timestamps and CPU time every frame) for each viewport it
// reports, keyed by the Viewport's ObjectID so a freed viewport's RID is never touched again. Turned off once
// /gpu hasn't been asked for GPU_MEASURE_IDLE_MSEC.
HashMap<ObjectID, RID> measured_viewports;
const uint64_t GPU_MEASURE_IDLE_MSEC = 5000;
uint64_t gpu_last_poll_msec = 0;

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
	d["process_frames"] = Engine::get_singleton()->get_process_frames();
	d["pipelines_compiled"] = pipelines_compiled;
	d["pipelines_settled"] = pipelines_settled;
	d["frames_since_pipeline_compile"] = Engine::get_singleton()->get_process_frames() - pipelines_change_frame;
	// Draws that had to wait for a pipeline to compile: the hitches.
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs) {
		Dictionary by_source;
		by_source["canvas"] = rs->get_rendering_info(RSE::RENDERING_INFO_PIPELINE_COMPILATIONS_CANVAS);
		by_source["mesh"] = rs->get_rendering_info(RSE::RENDERING_INFO_PIPELINE_COMPILATIONS_MESH);
		by_source["surface"] = rs->get_rendering_info(RSE::RENDERING_INFO_PIPELINE_COMPILATIONS_SURFACE);
		by_source["draw"] = rs->get_rendering_info(RSE::RENDERING_INFO_PIPELINE_COMPILATIONS_DRAW);
		by_source["specialization"] = rs->get_rendering_info(RSE::RENDERING_INFO_PIPELINE_COMPILATIONS_SPECIALIZATION);
		d["pipelines_by_source"] = by_source;
	}
	d["pipeline_stalls"] = ConceptPipelineStats::stalls.load();
	d["pipeline_stall_ms"] = ConceptPipelineStats::stall_usec.load() / 1000.0;
	d["pipeline_worst_stall_ms"] = ConceptPipelineStats::worst_usec.load() / 1000.0;
	{
		// [[process frame, ms], ...] for each stall (the first 2048 of the run).
		Array stall_log;
		for (const ConceptPipelineStats::Entry &e : ConceptPipelineStats::copy_log()) {
			Array row;
			row.push_back((int64_t)e.frame);
			row.push_back(e.usec / 1000.0);
			stall_log.push_back(row);
		}
		d["pipeline_stall_log"] = stall_log;
	}
	d["offscreen"] = offscreen;
	return d;
}

// Counts every pipeline compiled so far; "settled" once none has been for SETTLE_FRAMES frames and SETTLE_MSEC.
// Printed each time it settles, so a run can drop the frames before the last "CONCEPT_PIPELINES_SETTLED".
void _track_pipelines() {
	RenderingServer *rs = RenderingServer::get_singleton();
	if (!rs) {
		return;
	}
	uint64_t total = 0;
	for (RSE::RenderingInfo i : { RSE::RENDERING_INFO_PIPELINE_COMPILATIONS_CANVAS, RSE::RENDERING_INFO_PIPELINE_COMPILATIONS_MESH,
				 RSE::RENDERING_INFO_PIPELINE_COMPILATIONS_SURFACE, RSE::RENDERING_INFO_PIPELINE_COMPILATIONS_DRAW,
				 RSE::RENDERING_INFO_PIPELINE_COMPILATIONS_SPECIALIZATION }) {
		total += rs->get_rendering_info(i);
	}
	const uint64_t frame = Engine::get_singleton()->get_process_frames();
	const uint64_t now = OS::get_singleton()->get_ticks_msec();
	if (total != pipelines_compiled || frame == 0) {
		pipelines_compiled = total;
		pipelines_change_frame = frame;
		pipelines_change_msec = now;
		pipelines_settled = false;
	} else if (!pipelines_settled && frame - pipelines_change_frame >= SETTLE_FRAMES && now - pipelines_change_msec >= SETTLE_MSEC) {
		pipelines_settled = true;
		print_line(vformat("CONCEPT_PIPELINES_SETTLED frame %d, %d ms, %d pipelines compiled (none in the last %d frames); %d draw stalls, %.1f ms in all, worst %.1f ms.",
				frame, now, total, frame - pipelines_change_frame, ConceptPipelineStats::stalls.load(), ConceptPipelineStats::stall_usec.load() / 1000.0,
				ConceptPipelineStats::worst_usec.load() / 1000.0));
	}
}

// --profile-gdscript-frames: the 5 functions with the most self time in the last frame, when any script ran.
void _profile_frame() {
	if (profile_frames_file.is_null()) {
		return;
	}
	static LocalVector<ScriptLanguage::ProfilingInfo> info;
	const int max = 1 << 16;
	if (info.size() < uint32_t(max)) {
		info.resize(max);
	}
	const uint64_t frame = Engine::get_singleton()->get_process_frames();
	Performance *perf = Performance::get_singleton();
	const double process_ms = perf ? double(perf->get_monitor(Performance::TIME_PROCESS)) * 1000.0 : 0.0;
	struct BySelf {
		bool operator()(const ScriptLanguage::ProfilingInfo &a, const ScriptLanguage::ProfilingInfo &b) const { return a.self_time > b.self_time; }
	};
	LocalVector<ScriptLanguage::ProfilingInfo> rows;
	uint64_t script_us = 0;
	for (int l = 0; l < ScriptServer::get_language_count(); l++) {
		const int n = ScriptServer::get_language(l)->profiling_get_frame_data(info.ptr(), max);
		for (int i = 0; i < n; i++) {
			if (info[i].call_count > 0) {
				rows.push_back(info[i]);
				// A native call's row (self == total == internal time) is part of the calling function's self time already.
				const bool native = info[i].internal_time == info[i].self_time && info[i].total_time == info[i].self_time && info[i].self_time > 0;
				if (!native) {
					script_us += info[i].self_time;
				}
			}
		}
	}
	if (rows.is_empty()) {
		return;
	}
	rows.sort_custom<BySelf>();
	for (uint32_t r = 0; r < rows.size() && r < 5; r++) {
		const ScriptLanguage::ProfilingInfo &p = rows[r];
		profile_frames_file->store_line(vformat("%d,%.3f,%.3f,%d,%.3f,%.3f,%d,\"%s\"", frame, process_ms, script_us / 1000.0, r + 1,
				p.self_time / 1000.0, p.total_time / 1000.0, p.call_count, String(p.signature).replace("\"", "'")));
	}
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
	gpu_last_poll_msec = OS::get_singleton()->get_ticks_msec();
	// Forget viewports freed since the last poll (their RIDs are gone with them).
	LocalVector<ObjectID> gone;
	for (const KeyValue<ObjectID, RID> &kv : measured_viewports) {
		if (!ObjectDB::get_instance(kv.key)) {
			gone.push_back(kv.key);
		}
	}
	for (const ObjectID &id : gone) {
		measured_viewports.erase(id);
	}
	for (Viewport *vp : vps) {
		if (!vp) {
			continue;
		}
		const RID rid = vp->get_viewport_rid();
		if (!measured_viewports.has(vp->get_instance_id())) {
			rs->viewport_set_measure_render_time(rid, true);
			measured_viewports.insert(vp->get_instance_id(), rid);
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

Node *_find(const String &p_path) {
	SceneTree *tree = _tree();
	return tree && tree->get_root() ? tree->get_root()->get_node_or_null(NodePath(p_path)) : nullptr;
}

// VariantParser builds an object from Object(Type, ...) and loads a file from Resource("path") (running any script
// it is or holds), so text naming those is refused before parsing. Checked as whole words anywhere, strings
// included: a false refusal is harmless, a missed one isn't.
bool _text_can_make_objects(const String &p_text) {
	static const char *const WORDS[] = { "Object", "Resource", "SubResource", "ExtResource" };
	for (const char *w : WORDS) {
		const String word = w;
		for (int at = p_text.find(word); at >= 0; at = p_text.find(word, at + 1)) {
			const int end = at + word.length();
			if ((at == 0 || !is_ascii_identifier_char(p_text[at - 1])) && (end >= p_text.length() || !is_ascii_identifier_char(p_text[end]))) {
				return true;
			}
		}
	}
	return false;
}

// Whether a parsed value holds an object anywhere (a second line of defence behind _text_can_make_objects).
bool _holds_object(const Variant &p_value, int p_depth = 0) {
	if (p_depth > 64) {
		return true;
	}
	switch (p_value.get_type()) {
		case Variant::OBJECT:
			return true;
		case Variant::ARRAY: {
			const Array a = p_value;
			// By the builtin type: get_typed_script() of an untyped array is a null Object, which C++ != calls
			// different from Variant() (that refused every /call argument list).
			if (a.get_typed_builtin() == Variant::OBJECT) {
				return true;
			}
			for (int i = 0; i < a.size(); i++) {
				if (_holds_object(a[i], p_depth + 1)) {
					return true;
				}
			}
			return false;
		}
		case Variant::DICTIONARY: {
			const Dictionary d = p_value;
			if (d.get_typed_key_builtin() == Variant::OBJECT || d.get_typed_value_builtin() == Variant::OBJECT) {
				return true;
			}
			for (const KeyValue<Variant, Variant> &kv : d) {
				if (_holds_object(kv.key, p_depth + 1) || _holds_object(kv.value, p_depth + 1)) {
					return true;
				}
			}
			return false;
		}
		default:
			return false;
	}
}

// A value in Godot's text format (5, 1.5, true, "text", Vector3(1, 2, 3), [1, 2]); anything that doesn't parse is
// taken as a plain string. Returns false (with r_error set) for text or values that would create objects.
bool _parse_value(const String &p_text, Variant &r_value, String &r_error) {
	if (_text_can_make_objects(p_text)) {
		r_error = "values may not contain Object, Resource, SubResource or ExtResource (they create objects or load files)";
		return false;
	}
	VariantParser::StreamString ss;
	ss.s = p_text;
	String err;
	int line = 0;
	Variant v;
	if (VariantParser::parse(&ss, v, err, line) != OK) {
		r_value = p_text;
		return true;
	}
	if (_holds_object(v)) {
		r_error = "values may not hold objects";
		return false;
	}
	r_value = v;
	return true;
}

// True when a property name or property path (set_indexed's "a:b:c", or "node/path:prop") names the script anywhere.
bool _names_script(const String &p_property) {
	const Vector<String> parts = p_property.replace_char('/', ':').split(":");
	for (const String &part : parts) {
		if (part.strip_edges() == "script") {
			return true;
		}
	}
	return false;
}

// Methods /call refuses: they free nodes (the root too, which crashes the game), swap scripts (which runs any code),
// or call another method or property by name, which would get around this list.
bool _method_refused(const String &p_method, const Array &p_args) {
	// Any notification by number: NOTIFICATION_PREDELETE through notify_thread_safe() deletes a node's children, and
	// EXIT_TREE or READY sent by hand corrupt its state. Covers notification, notify_thread_safe,
	// notify_deferred_thread_group and propagate_notification; propagate_call calls methods by name.
	if (p_method.begins_with("notif") || p_method.begins_with("propagate_")) {
		return true;
	}
	static const char *const REFUSED[] = {
		"free", "queue_free", "set_script", "notification", "propagate_notification",
		"call", "callv", "call_deferred", "call_deferredv", "call_thread_safe", "call_deferred_thread_group", "propagate_call",
		"rpc", "rpc_id", "emit_signal", "connect", "add_user_signal"
	};
	for (const char *m : REFUSED) {
		if (p_method == m) {
			return true;
		}
	}
	// The set family is allowed, except on the script (/set refuses it the same way).
	if (p_method == "set" || p_method == "set_deferred" || p_method == "set_thread_safe" || p_method == "set_deferred_thread_group" || p_method == "set_indexed") {
		return p_args.is_empty() || _names_script(String(p_args[0]));
	}
	return false;
}

String _short(const Variant &p_value) {
	String v = String(p_value);
	return v.length() > 300 ? v.substr(0, 300) + "..." : v;
}

Variant _set(const Dictionary &p_query) {
	Dictionary d;
	Node *n = _find(String(p_query.get("path", "")));
	const String prop = p_query.get("prop", "");
	if (!n || prop.is_empty()) {
		d["error"] = "give /set?path=/root/...&prop=name&value=<Godot text value>";
		return d;
	}
	if (_names_script(prop)) {
		d["error"] = "the script can't be set through the inspector";
		return d;
	}
	Variant value;
	String err;
	if (!_parse_value(String(p_query.get("value", "")), value, err)) {
		d["error"] = err;
		return d;
	}
	bool valid = false;
	n->set(prop, value, &valid);
	d["ok"] = valid;
	d["value"] = _short(n->get(prop));
	return d;
}

Variant _call(const Dictionary &p_query) {
	Dictionary d;
	Node *n = _find(String(p_query.get("path", "")));
	const String method = p_query.get("method", "");
	if (!n || method.is_empty()) {
		d["error"] = "give /call?path=/root/...&method=name&args=[1, \"a\"]";
		return d;
	}
	if (!n->has_method(method)) {
		d["error"] = vformat("%s has no method %s", String(n->get_path()), method);
		return d;
	}
	Variant args;
	String err;
	if (!_parse_value(String(p_query.get("args", "[]")), args, err)) {
		d["error"] = err;
		return d;
	}
	if (args.get_type() != Variant::ARRAY) {
		d["error"] = "args must be an array, e.g. [1, \"a\"]";
		return d;
	}
	if (_method_refused(method, args)) {
		d["error"] = "the inspector doesn't call " + method + " (it frees nodes, changes scripts or calls other methods by name)";
		return d;
	}
	d["result"] = _short(n->callv(method, args));
	return d;
}

// /input?action=jump&pressed=1[&strength=1], /input?key=W&pressed=1, /input?mouse_motion=dx,dy,
// /input?mouse_button=1&pressed=1. Goes through Input.parse_input_event, as real input does; needs no focus.
Variant _input(const Dictionary &p_query) {
	Dictionary d;
	const bool pressed = String(p_query.get("pressed", "1")).to_int() != 0;
	Vector2 center;
	SceneTree *tree = _tree();
	if (tree && tree->get_root()) {
		center = tree->get_root()->get_visible_rect().size / 2.0;
	}
	Ref<InputEvent> ev;
	if (p_query.has("action")) {
		Ref<InputEventAction> a;
		a.instantiate();
		a->set_action(String(p_query["action"]));
		a->set_pressed(pressed);
		a->set_strength(p_query.has("strength") ? String(p_query["strength"]).to_float() : (pressed ? 1.0 : 0.0));
		ev = a;
	} else if (p_query.has("key")) {
		const Key k = find_keycode(String(p_query["key"]));
		if (k == Key::NONE) {
			d["error"] = "unknown key " + String(p_query["key"]) + " (names as in OS.find_keycode_from_string: W, Space, Shift, Escape...)";
			return d;
		}
		Ref<InputEventKey> e;
		e.instantiate();
		e->set_keycode(k);
		e->set_physical_keycode(k);
		e->set_pressed(pressed);
		ev = e;
	} else if (p_query.has("mouse_motion")) {
		const Vector<String> xy = String(p_query["mouse_motion"]).split(",");
		Ref<InputEventMouseMotion> m;
		m.instantiate();
		const Vector2 rel(xy.size() > 0 ? xy[0].to_float() : 0.0, xy.size() > 1 ? xy[1].to_float() : 0.0);
		m->set_relative(rel);
		m->set_relative_screen_position(rel);
		m->set_velocity(rel * 60.0);
		m->set_screen_velocity(rel * 60.0);
		m->set_position(center);
		m->set_global_position(center);
		ev = m;
	} else if (p_query.has("mouse_button")) {
		Ref<InputEventMouseButton> b;
		b.instantiate();
		b->set_button_index(MouseButton(CLAMP(int(String(p_query["mouse_button"]).to_int()), 1, 9)));
		b->set_pressed(pressed);
		b->set_position(center);
		b->set_global_position(center);
		ev = b;
	} else {
		d["error"] = "give action=, key=, mouse_motion=dx,dy or mouse_button=N (and pressed=0/1)";
		return d;
	}
	Input::get_singleton()->parse_input_event(ev);
	d["ok"] = true;
	d["event"] = ev->as_text();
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

// A request header's value ("" when absent).
String _header(const String &p_request, const String &p_key) {
	const Vector<String> lines = p_request.split("\n", false);
	for (int i = 1; i < lines.size(); i++) {
		const String line = lines[i].strip_edges();
		if (line.get_slicec(':', 0).strip_edges().to_lower() == p_key) {
			return line.substr(line.find_char(':') + 1).strip_edges();
		}
	}
	return String();
}

// Compared in constant time, so the answer's timing says nothing about how much of a guess was right.
bool _token_ok(const String &p_given) {
	if (inspect_token.is_empty() || p_given.length() != inspect_token.length()) {
		return false;
	}
	char32_t diff = 0;
	for (int i = 0; i < p_given.length(); i++) {
		diff |= p_given[i] ^ inspect_token[i];
	}
	return diff == 0;
}

const char *FORBIDDEN = "HTTP/1.0 403 Forbidden\r\nContent-Type: text/plain\r\nContent-Length: 9\r\nConnection: close\r\n\r\nForbidden";

// "GET /path?query HTTP/1.x"
void _parse_request(const String &p_request, String &r_path, Dictionary &r_query) {
	const String target = p_request.get_slicec('\n', 0).strip_edges().get_slicec(' ', 1);
	r_path = target.get_slicec('?', 0);
	if (target.contains_char('?')) {
		const Vector<String> pairs = target.get_slicec('?', 1).split("&", false);
		for (const String &kv : pairs) {
			// Everything after the first '=' is the value (it may hold more); uri_decode also turns '+' into a space.
			const int eq = kv.find_char('=');
			r_query[(eq < 0 ? kv : kv.substr(0, eq)).uri_decode()] = eq < 0 ? String() : kv.substr(eq + 1).uri_decode();
		}
	}
}

String _reply(const Variant &p_body) {
	const CharString json = JSON::stringify(p_body, " ", false).utf8();
	return "HTTP/1.0 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + itos(json.length()) + "\r\nConnection: close\r\n\r\n" + String::utf8(json.get_data());
}

String _answer(const String &p_request) {
	if (!_request_allowed(p_request)) {
		return FORBIDDEN;
	}
	String path;
	Dictionary query;
	_parse_request(p_request, path, query);
	Variant body;
	if (path == "/" || path == "/help") {
		Dictionary d;
		d["endpoints"] = String("/perf, /tree?root=/root&depth=3, /node?path=/root/..., /gpu, /errors, /screenshot?name=<file.png>, "
								"/wait?frames=N or /wait?settled=1[&timeout_frames=N]");
		d["costs"] = String("/gpu turns on render-time measurement for every viewport (GPU timestamps and CPU time each frame) "
							"until it hasn't been polled for 5 s; /screenshot reads the frame back from the GPU synchronously, a hitch. "
							"Leave both out of timed runs.");
		d["write_endpoints"] = inspect_write ? String("/set?path=&prop=&value=, /call?path=&method=&args=[...], "
													  "/input?action=|key=|mouse_motion=dx,dy|mouse_button=N [&pressed=0/1]. "
													  "Each needs &token=<token> (or an X-Inspect-Token header): the token printed at start "
													  "and saved as inspect_token.txt in inspect_dir. Values may not create objects or load "
													  "resources (Object(...), Resource(...)); /set refuses prop=script; /call refuses free, "
													  "queue_free, set_script, every notif*/propagate_* method, call/callv/call_deferred and the "
													  "like, emit_signal, connect, rpc, and the set family on any path that names script.")
											 : String("off (start with --inspect-write)");
		d["inspect_dir"] = _inspect_dir_abs();
		d["offscreen"] = offscreen;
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
	} else if (path == "/set" || path == "/call" || path == "/input") {
		if (!inspect_write) {
			Dictionary d;
			d["error"] = path + " changes the game: start it with --inspect-write as well";
			body = d;
		} else if (!_token_ok(query.has("token") ? String(query["token"]) : _header(p_request, "x-inspect-token"))) {
			Dictionary d;
			d["error"] = path + " needs the inspector's token (&token=..., or an X-Inspect-Token header): see inspect_token.txt in " + _inspect_dir_abs();
			body = d;
		} else if (path == "/set") {
			body = _set(query);
		} else if (path == "/call") {
			body = _call(query);
		} else {
			body = _input(query);
		}
	} else {
		Dictionary d;
		d["error"] = "unknown endpoint " + path + " (see /help)";
		body = d;
	}
	return _reply(body);
}

// Every file under p_dir with one of the extensions, skipping dot folders and folders with a .gdignore.
void _collect_files(const String &p_dir, const Vector<String> &p_extensions, Vector<String> &r_out) {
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
			_collect_files(full, p_extensions, r_out);
		} else if (p_extensions.has(f.get_extension().to_lower())) {
			r_out.push_back(full);
		}
	}
	da->list_dir_end();
}

// --check-scripts / --check-scenes on a project that was never opened (no .godot): run this editor's --import on
// it first, in a child process, then load the class list and UID cache it wrote. Editor builds only.
void _ensure_imported(const char *p_tag) {
	const String class_cache = ProjectSettings::get_singleton()->get_global_class_list_path();
	const String uid_cache = ResourceUID::get_cache_file();
	if (FileAccess::exists(class_cache) && FileAccess::exists(uid_cache)) {
		return;
	}
#ifdef TOOLS_ENABLED
	const String project = ProjectSettings::get_singleton()->get_resource_path();
	print_line(vformat("%s: no import cache yet (.godot); importing the project first (--headless --import)...", p_tag));
	List<String> args;
	args.push_back("--headless");
	args.push_back("--path");
	args.push_back(project);
	args.push_back("--import");
	int code = -1;
	const uint64_t t0 = OS::get_singleton()->get_ticks_msec();
	const Error err = OS::get_singleton()->execute(OS::get_singleton()->get_executable_path(), args, nullptr, &code);
	print_line(vformat("%s: import finished (exit code %d, %d ms).", p_tag, code, OS::get_singleton()->get_ticks_msec() - t0));
	if (err != OK) {
		print_line(vformat("%s warning: couldn't run the import (%s).", p_tag, error_names[err]));
	}
	if (FileAccess::exists(class_cache)) {
		ProjectSettings::get_singleton()->refresh_global_class_list();
	}
	if (FileAccess::exists(uid_cache)) {
		ResourceUID::get_singleton()->load_from_cache(false);
	}
#endif
	if (!FileAccess::exists(class_cache)) {
		// class_name lookups come from this cache: without it every script that names a global class "fails".
		print_line(vformat("%s warning: no global class cache (%s); import the project first (open it in the editor, "
						   "or --headless --import), or class_name lookups report false errors.",
				p_tag, class_cache));
	}
}

// Errors and warnings printed while --check-scenes loads a file, kept to report against that file.
class CaptureLogger : public Logger {
public:
	Mutex mutex;
	bool active = false;
	LocalVector<String> messages;

	virtual void logv(const char *p_format, va_list p_list, bool p_err) override {}
	virtual void log_error(const char *p_function, const char *p_file, int p_line, const char *p_code, const char *p_rationale, bool p_editor_notify, ErrorType p_type, const Vector<Ref<ScriptBacktrace>> &p_script_backtraces) override {
		MutexLock lock(mutex);
		if (!active) {
			return;
		}
		const String rationale = String::utf8(p_rationale ? p_rationale : "");
		String msg = rationale.is_empty() ? String::utf8(p_code ? p_code : "") : rationale;
		msg = (p_type == ERR_WARNING ? "warning: " : "error: ") + msg.strip_edges().replace("\n", " ");
		if (!messages.has(msg)) {
			messages.push_back(msg);
		}
	}
};

bool _script_has_method(const Ref<Script> &p_script, const StringName &p_method) {
	for (Ref<Script> s = p_script; s.is_valid(); s = s->get_base_script()) {
		if (s->has_method(p_method)) {
			return true;
		}
	}
	return ClassDB::has_method(p_script->get_instance_base_type(), p_method);
}

// What the loader can't see on its own: node types this build doesn't have, and signal connections to methods the
// target doesn't have (only for targets whose type or script is in this scene's own file).
void _check_scene_state(const Ref<SceneState> &p_state, LocalVector<String> &r_errors) {
	HashMap<String, int> by_path;
	LocalVector<Ref<Script>> scripts;
	scripts.resize(p_state->get_node_count());
	for (int i = 0; i < p_state->get_node_count(); i++) {
		by_path[String(p_state->get_node_path(i))] = i;
		const StringName type = p_state->get_node_type(i);
		if (type != StringName() && !ClassDB::class_exists(type)) {
			r_errors.push_back(vformat("error: node %s has type %s, which this engine doesn't have", String(p_state->get_node_path(i)), type));
		}
		for (int j = 0; j < p_state->get_node_property_count(i); j++) {
			if (p_state->get_node_property_name(i, j) == CoreStringName(script)) {
				scripts[i] = p_state->get_node_property_value(i, j);
			}
		}
	}
	for (int c = 0; c < p_state->get_connection_count(); c++) {
		const String target = String(p_state->get_connection_target(c));
		const StringName method = p_state->get_connection_method(c);
		if (!by_path.has(target)) {
			continue;
		}
		const int i = by_path[target];
		bool known = true;
		bool has = false;
		if (scripts[i].is_valid()) {
			has = _script_has_method(scripts[i], method);
		} else if (p_state->get_node_type(i) != StringName() && p_state->get_node_instance(i).is_null()) {
			has = ClassDB::has_method(p_state->get_node_type(i), method);
		} else {
			known = false; // An instanced or inherited node: its script lives in another file.
		}
		if (known && !has) {
			r_errors.push_back(vformat("error: signal %s of %s is connected to %s.%s(), which doesn't exist",
					p_state->get_connection_signal(c), String(p_state->get_connection_source(c)), target, method));
		}
	}
}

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

void ConceptTools::set_inspect_write(bool p_enabled) {
	inspect_write = p_enabled;
}

void ConceptTools::set_log_json_prints(bool p_enabled) {
	log_json_prints = p_enabled;
}

void ConceptTools::set_profile_frames_path(const String &p_path) {
	profile_frames_path = p_path;
}

void ConceptTools::set_offscreen(bool p_enabled) {
	offscreen = p_enabled;
}

bool ConceptTools::is_offscreen() {
	return offscreen;
}

void ConceptTools::install_logger() {
	if (log_json_path.is_empty() && inspect_port == 0) {
		return;
	}
	json_logger = memnew(ConceptJsonLogger(log_json_path));
	OS::get_singleton()->add_logger(json_logger);
}

void ConceptTools::on_start() {
	if (!profile_path.is_empty() || !profile_frames_path.is_empty()) {
		for (int i = 0; i < ScriptServer::get_language_count(); i++) {
			ScriptServer::get_language(i)->profiling_set_save_native_calls(true);
			ScriptServer::get_language(i)->profiling_start();
		}
		if (!profile_path.is_empty()) {
			print_line("Concept: GDScript profiling on; written to " + profile_path + " on exit.");
		}
	}
	if (!profile_frames_path.is_empty()) {
		profile_frames_file = FileAccess::open(profile_frames_path, FileAccess::WRITE);
		if (profile_frames_file.is_valid()) {
			profile_frames_file->store_line("frame,process_ms,script_ms,rank,self_ms,total_ms,calls,function");
			print_line("Concept: per-frame GDScript profile (top 5 a frame) written to " + profile_frames_path + ".");
		} else {
			ERR_PRINT("Concept: couldn't open " + profile_frames_path + " for --profile-gdscript-frames.");
		}
	}
	if (offscreen) {
		print_line("Concept: offscreen: the window is never shown and never takes focus or the mouse; frames are drawn but not presented.");
	}
	if (inspect_write && inspect_port <= 0) {
		WARN_PRINT("Concept: --inspect-write does nothing without --inspect <port>.");
	}
	if (inspect_port > 0) {
		inspect_server.instantiate();
		if (inspect_server->listen(inspect_port, IPAddress("127.0.0.1")) == OK) {
			print_line(vformat("Concept: inspector on http://127.0.0.1:%d/ (%s).", inspect_port, inspect_write ? "with /set /call /input" : "read-only"));
			if (inspect_write) {
				uint8_t bytes[16];
				if (OS::get_singleton()->get_entropy(bytes, sizeof(bytes)) == OK) {
					inspect_token = String::hex_encode_buffer(bytes, sizeof(bytes));
				}
				if (inspect_token.is_empty()) {
					ERR_PRINT("Concept: no random bytes for the inspector's token; /set /call /input stay off.");
				} else {
					const String dir = _inspect_dir_abs();
					DirAccess::make_dir_recursive_absolute(dir);
					const String token_path = dir.path_join("inspect_token.txt");
					Ref<FileAccess> f = FileAccess::open(token_path, FileAccess::WRITE);
					if (f.is_valid()) {
						f->store_string(inspect_token);
					}
					print_line(vformat("Concept: inspector write token %s (also in %s); give it as &token= on /set /call /input.", inspect_token, token_path));
				}
			}
		} else {
			ERR_PRINT(vformat("Concept: the inspector couldn't listen on 127.0.0.1:%d (in use?).", inspect_port));
			inspect_server.unref();
		}
	}
}

void ConceptTools::iteration() {
	// For pipeline stalls counted on other threads (concept_pipeline_stats.h).
	ConceptPipelineStats::set_frame(Engine::get_singleton()->get_process_frames());
	if (inspect_port > 0 || offscreen || !log_json_path.is_empty() || !profile_path.is_empty() || profile_frames_file.is_valid()) {
		_track_pipelines();
	}
	_profile_frame();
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
	if (!measured_viewports.is_empty() && now - gpu_last_poll_msec > GPU_MEASURE_IDLE_MSEC) {
		// /gpu has stopped asking: measuring costs frame time, so it goes back off (only on viewports still alive).
		RenderingServer *rs = RenderingServer::get_singleton();
		for (const KeyValue<ObjectID, RID> &kv : measured_viewports) {
			if (rs && ObjectDB::get_instance(kv.key)) {
				rs->viewport_set_measure_render_time(kv.value, false);
			}
		}
		measured_viewports.clear();
	}
	for (int64_t i = int64_t(inspect_clients.size()) - 1; i >= 0; i--) {
		InspectClient &c = inspect_clients[i];
		c.peer->poll();
		bool done = c.peer->get_status() != StreamPeerSocket::STATUS_CONNECTED || now - c.since > 3000;
		if (!done && !c.replying) {
			const int avail = c.peer->get_available_bytes();
			// Never more than one byte past the 8 KB header limit, however much a client sends at once.
			const int take = MIN(avail, 8193 - int(c.raw.size()));
			if (take > 0 && !c.header_complete) {
				const uint32_t old_size = c.raw.size();
				c.raw.resize(old_size + take);
				int got = 0;
				c.peer->get_partial_data(c.raw.ptr() + old_size, take, got);
				c.raw.resize(old_size + MAX(got, 0));
				// The header ends at the first empty line; only then is the request decoded, once.
				for (uint32_t k = 1; k < c.raw.size(); k++) {
					if (c.raw[k] == '\n' && (c.raw[k - 1] == '\n' || (k >= 3 && c.raw[k - 1] == '\r' && c.raw[k - 2] == '\n' && c.raw[k - 3] == '\r'))) {
						c.request = String::utf8((const char *)c.raw.ptr(), k + 1);
						c.header_complete = true;
						break;
					}
				}
			}
			if (!c.waiting && c.header_complete) {
				String path;
				Dictionary query;
				_parse_request(c.request, path, query);
				if (path == "/wait" && _request_allowed(c.request)) {
					const uint64_t frame = Engine::get_singleton()->get_process_frames();
					c.waiting = true;
					c.wait_start = frame;
					c.wait_settled = String(query.get("settled", "0")).to_int() != 0;
					c.wait_frame = frame + CLAMP(String(query.get("frames", "0")).to_int(), 0, 100000);
					c.wait_deadline = frame + CLAMP(String(query.get("timeout_frames", "3600")).to_int(), 1, 1000000);
				} else {
					c.reply = _answer(c.request).utf8();
					c.sent = 0;
					c.replying = true;
				}
			} else if (!c.header_complete && c.raw.size() > 8192) {
				done = true;
			}
			if (c.waiting) {
				const uint64_t frame = Engine::get_singleton()->get_process_frames();
				const bool reached = frame >= c.wait_frame && (!c.wait_settled || pipelines_settled);
				if (reached || frame >= c.wait_deadline) {
					Dictionary d;
					d["frame"] = frame;
					d["waited_frames"] = frame - c.wait_start;
					d["pipelines_settled"] = pipelines_settled;
					d["pipelines_compiled"] = pipelines_compiled;
					d["timed_out"] = !reached;
					c.reply = _reply(d).utf8();
					c.sent = 0;
					c.replying = true;
					c.waiting = false;
				} else {
					c.since = OS::get_singleton()->get_ticks_msec(); // A wait isn't a stalled client.
				}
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
	if (profile_frames_file.is_valid()) {
		profile_frames_file->flush();
		profile_frames_file.unref();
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
	_ensure_imported("CHECK_SCRIPTS");
	Vector<String> files;
	_collect_files("res://", { "gd" }, files);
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

int ConceptTools::check_scenes() {
	_ensure_imported("CHECK_SCENES");
	Vector<String> files;
	_collect_files("res://", { "tscn", "scn", "tres", "res" }, files);
	// Scripts compile as their scenes load, and autoload names are globals they use. The game registers those when it
	// creates the autoload nodes, which a check never does: register the names as the editor does (no node).
	for (const KeyValue<StringName, ProjectSettings::AutoloadInfo> &E : ProjectSettings::get_singleton()->get_autoload_list()) {
		if (E.value.is_singleton) {
			for (int i = 0; i < ScriptServer::get_language_count(); i++) {
				ScriptServer::get_language(i)->add_named_global_constant(E.key, Variant());
			}
		}
	}
	CaptureLogger *capture = memnew(CaptureLogger);
	OS::get_singleton()->add_logger(capture); // The OS owns it from here (it stays inactive after this).
	int errors = 0;
	int warnings = 0;
	int bad_files = 0;
	const uint64_t t0 = OS::get_singleton()->get_ticks_msec();
	for (const String &path : files) {
		LocalVector<String> found;
		// Dependencies: "uid://...::<type>::<path>" or a plain path. A UID that no longer resolves but whose path
		// still exists loads (with a warning); one whose path is gone too doesn't.
		List<String> deps;
		ResourceLoader::get_dependencies(path, &deps);
		for (const String &dep : deps) {
			const Vector<String> parts = dep.split("::");
			const String first = parts[0];
			const String fallback = parts.size() >= 3 ? parts[parts.size() - 1] : String();
			if (first.begins_with("uid://")) {
				const ResourceUID::ID id = ResourceUID::get_singleton()->text_to_id(first);
				if (id != ResourceUID::INVALID_ID && ResourceUID::get_singleton()->has_id(id) && ResourceLoader::exists(ResourceUID::get_singleton()->get_id_path(id))) {
					continue;
				}
				if (!fallback.is_empty() && ResourceLoader::exists(fallback)) {
					found.push_back(vformat("warning: %s no longer resolves; loads from its old path %s (re-save the file to fix)", first, fallback));
				} else {
					found.push_back(vformat("error: missing dependency %s%s", first, fallback.is_empty() ? String() : " (" + fallback + ")"));
				}
			} else if (!ResourceLoader::exists(first)) {
				found.push_back("error: missing dependency " + first);
			}
		}
		{
			MutexLock lock(capture->mutex);
			capture->messages.clear();
			capture->active = true;
		}
		Error err = OK;
		Ref<Resource> res = ResourceLoader::load(path, "", ResourceFormatLoader::CACHE_MODE_REUSE, &err);
		{
			MutexLock lock(capture->mutex);
			capture->active = false;
			for (const String &m : capture->messages) {
				found.push_back(m);
			}
		}
		if (res.is_null()) {
			found.push_back(vformat("error: failed to load (%s)", error_names[err]));
		} else {
			Ref<PackedScene> scene = res;
			if (scene.is_valid() && scene->get_state().is_valid()) {
				_check_scene_state(scene->get_state(), found);
			}
		}
		const int before = errors;
		for (const String &m : found) {
			print_line(path + ": " + m);
			if (m.begins_with("error:")) {
				errors++;
			} else {
				warnings++;
			}
		}
		if (errors > before) {
			bad_files++;
		}
	}
	print_line(vformat("CHECK_SCENES %d files, %d errors in %d files, %d warnings, %d ms", files.size(), errors, bad_files, warnings,
			OS::get_singleton()->get_ticks_msec() - t0));
	return errors > 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

#else // !DEBUG_ENABLED: release templates have none of it.

void ConceptTools::set_log_json(const String &p_path) {}
void ConceptTools::set_profile_path(const String &p_path) {}
void ConceptTools::set_inspect_port(int p_port) {}
void ConceptTools::set_inspect_dir(const String &p_dir) {}
void ConceptTools::set_inspect_write(bool p_enabled) {}
void ConceptTools::set_log_json_prints(bool p_enabled) {}
void ConceptTools::set_profile_frames_path(const String &p_path) {}
void ConceptTools::set_offscreen(bool p_enabled) {}
bool ConceptTools::is_offscreen() {
	return false;
}
void ConceptTools::install_logger() {}
void ConceptTools::on_start() {}
void ConceptTools::iteration() {}
void ConceptTools::on_cleanup() {}
int ConceptTools::check_scripts(bool p_warnings) {
	return 1;
}
int ConceptTools::check_scenes() {
	return 1;
}

#endif // DEBUG_ENABLED
