import threading

import sihd

core = sihd.core.Core("core")
pulsation = sihd.core.DevPulsation("pulsation", core)
assert pulsation.set_conf(frequency=1000.0)
assert core.init()
assert core.start()

called = threading.Event()


def raising(channel):
    called.set()
    raise ValueError("observer failure")


pulsation.get_channel("heartbeat").set_observer(raising)
assert pulsation.get_channel("activate").write(0, True)
assert called.wait(5)

assert core.stop()
