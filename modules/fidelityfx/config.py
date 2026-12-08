def can_build(env, platform):
    return platform == "windows" and env["arch"] == "x86_64" and env.get("vulkan", False)


def configure(env):
    env.Append(CPPDEFINES=["FIDELITYFX_ENABLED"])


def get_doc_classes():
    return [
        "FidelityFXManager",
    ]


def get_doc_path():
    return "doc_classes"
