#pragma once

#include "core/io/logger.h"
#include "core/io/stream_peer_tcp.h"
#include "core/io/tcp_server.h"
#include "core/object/object.h"
#include "core/templates/vector.h"
#include "core/variant/dictionary.h"

#ifdef TOOLS_ENABLED
#include "editor/plugins/editor_plugin.h"
#endif

// Emits single-line JSONL objects for engine/script/shader errors when --structured-logs is passed.
class StructuredJSONLogger : public Logger {
public:
	virtual void logv(const char *p_format, va_list p_list, bool p_err) override;
	virtual void log_error(const char *p_function, const char *p_file, int p_line, const char *p_code, const char *p_rationale, bool p_editor_notify = false, ErrorType p_type = ERR_ERROR, const Vector<Ref<ScriptBacktrace>> &p_script_backtraces = {}) override;
};

// Fast headless project validator (--validate-only) checking .gd, .tscn/.tres, and .gdshader files.
class AgentBridgeValidator {
public:
	static int run_validate_only();
};

// Opt-in local 127.0.0.1 TCP JSON-RPC bridge for live AI agent editor tooling (disabled by default).
class AgentBridgeServer : public Object {
	GDCLASS(AgentBridgeServer, Object);

	struct PendingAdvance {
		Ref<StreamPeerTCP> peer;
		Variant id;
		int frames_remaining = 0;
	};

	static AgentBridgeServer *singleton;

	Ref<TCPServer> server;
	Vector<Ref<StreamPeerTCP>> clients;
	Vector<String> client_buffers;
	Vector<PendingAdvance> pending_advances;
	bool running = false;
	int listen_port = 9001;

	Dictionary _handle_request(const Dictionary &p_req, Ref<StreamPeerTCP> p_peer, bool &r_deferred);
	Dictionary _make_result(const Variant &p_id, const Variant &p_result);
	Dictionary _make_error(const Variant &p_id, int p_code, const String &p_message);
	void _send_json(Ref<StreamPeerTCP> p_peer, const Dictionary &p_obj);

#ifdef TOOLS_ENABLED
	Dictionary _serialize_node_tree(Node *p_node, Node *p_root, int p_depth = 0);
	Node *_resolve_scene_node(const String &p_path);
#endif

protected:
	static void _bind_methods();

public:
	static AgentBridgeServer *get_singleton();
	static void destroy_singleton();
	static void set_cli_enabled(bool p_enabled);
	static void set_cli_port(int p_port);
	static bool is_cli_enabled();
	static int get_cli_port();

	Error start(int p_port = 9001);
	void stop();
	void poll();
	bool is_running() const { return running; }
	int get_port() const { return listen_port; }

	AgentBridgeServer();
	~AgentBridgeServer();
};

#ifdef TOOLS_ENABLED
class AgentBridgeEditorPlugin : public EditorPlugin {
	GDCLASS(AgentBridgeEditorPlugin, EditorPlugin);

protected:
	void _notification(int p_what);

public:
	virtual String get_plugin_name() const override { return "AgentBridge"; }
	AgentBridgeEditorPlugin();
};
#endif
