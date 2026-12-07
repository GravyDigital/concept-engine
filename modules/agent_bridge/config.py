def can_build(env, platform):
    return True


def configure(env):
    env.Append(CPPDEFINES=["AGENT_BRIDGE_ENABLED"])
